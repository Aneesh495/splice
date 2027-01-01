"""Regression checks for the benchmark measurement protocol."""

import subprocess
import json
from pathlib import Path
import tempfile
import sys
import unittest
from unittest.mock import patch

import benchmark
import verify


class BenchmarkTests(unittest.TestCase):
    @unittest.skipUnless(Path("/bin/bash").is_file(), "Bash reference is required")
    def test_failed_workload_cannot_produce_successful_benchmark_report(self):
        for script, status in (("/usr/bin/false", 1), ("/nonexistent/benchmark-command", 127)):
            with self.subTest(script=script), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                (root / "benchmarks").mkdir()
                (root / "benchmarks/protocol.json").write_text(json.dumps({
                    "corpus": [{"id": "failure-fixture", "script": script}]
                }))
                with patch.object(benchmark, "ROOT", root), \
                        patch.object(sys, "argv", [
                            "benchmark.py", "--executable", "/bin/bash",
                            "--repetitions", "1", "--warmup", "0"
                        ]):
                    with self.assertRaisesRegex(RuntimeError, f"status={status}"):
                        benchmark.main()
                self.assertFalse((root / "artifacts/benchmark.json").exists())

    def test_failed_warmup_cannot_be_hidden_by_successful_sample(self):
        failure = subprocess.CompletedProcess([], 1, "", "warmup failed")
        success = subprocess.CompletedProcess([], 0, "PROBE", "")
        with patch.object(benchmark.subprocess, "run", side_effect=[failure, success]) as run:
            with self.assertRaisesRegex(RuntimeError, "warmup.*status=1"):
                benchmark.sample(["fixture-shell"], repetitions=1, warmup=1)
            self.assertEqual(run.call_count, 1)

    def test_requested_samples_keep_slow_measurements_and_original_order(self):
        durations = [4, 1, 9, 2]
        ticks = []
        for index, duration in enumerate(durations):
            start = index * 20_000_000
            ticks.extend([start, start + duration * 1_000_000])
        result = subprocess.CompletedProcess([], 0, "PROBE", "")
        with patch.object(benchmark.subprocess, "run", return_value=result) as run, \
                patch.object(benchmark.time, "monotonic_ns", side_effect=ticks):
            samples = benchmark.sample(["fixture-shell"], repetitions=4, warmup=2)
        self.assertEqual(run.call_count, 6)
        self.assertEqual(samples, durations)
        summary = benchmark.summarize("fixture-shell", samples)
        self.assertEqual(summary["sample_count"], 4)
        self.assertEqual(summary["median_ms"], 3)
        self.assertIsNone(summary["p95_ms"])
        self.assertEqual(max(samples), 9)

    def test_tail_quantiles_require_observed_tail_support(self):
        small = benchmark.summarize("fixture", list(range(1, 11)))
        self.assertIsNone(small["p95_ms"])
        self.assertIsNone(small["p99_ms"])
        forty = benchmark.summarize("fixture", list(range(1, 41)))
        self.assertEqual(forty["p95_ms"], 38)
        self.assertIsNone(forty["p99_ms"])
        two_hundred = benchmark.summarize("fixture", list(range(1, 201)))
        self.assertEqual(two_hundred["p95_ms"], 190)
        self.assertEqual(two_hundred["p99_ms"], 198)

    def test_legacy_tail_report_cannot_certify_loaded_performance(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            report = {
                "schema": 1, "repetitions": 10, "dispatch_reduction_percent": 99.0,
                "workloads": [{"splice": {"p95_ms": 1.0}}],
            }
            for relative in ("artifacts/benchmark.json", "acceptance/evidence/benchmark.json"):
                path = root / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(json.dumps(report))
            self.assertEqual(verify.measured_actual("performance-targets", root, {}), 0)

    def test_raw_sample_thresholds_cannot_be_forged_by_summary(self):
        row = {"id": "fixture", "raw_splice_ms": [1.0] * 200,
               "raw_bash_ms": [4.0] * 200, "splice": {"p95_ms": 99.0}}
        data = {"schema": 2, "repetitions": 200, "workload_count": 1, "workloads": [row]}
        self.assertTrue(benchmark.sample_matches_thresholds(data))
        self.assertEqual(benchmark.loaded_performance_actual(data), 0)
        row["raw_splice_ms"] = [1.0] * 180 + [20.0] * 20
        row["splice"]["p95_ms"] = 1.0
        self.assertFalse(benchmark.sample_matches_thresholds(data))
        row["raw_splice_ms"] = [1.0] * 199
        self.assertFalse(benchmark.sample_matches_thresholds(data))


if __name__ == "__main__":
    unittest.main()
