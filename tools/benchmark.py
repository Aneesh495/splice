#!/usr/bin/env python3
"""Measure the frozen external-dispatch corpus without claiming target success."""

from __future__ import annotations

import argparse
import json
import math
import os
import pathlib
import shutil
import statistics
import subprocess
import time


ROOT = pathlib.Path(__file__).resolve().parents[1]


def sample(command: list[str], repetitions: int, warmup: int) -> list[float]:
    for _ in range(warmup):
        result = subprocess.run(command, env={**os.environ, "LC_ALL": "C"}, stdin=subprocess.DEVNULL,
                                capture_output=True, text=True, check=False)
        if result.returncode != 0 or not result.stdout.endswith("PROBE"):
            raise RuntimeError(f"warmup failed: {command} status={result.returncode} stdout={result.stdout!r}")
    pool = []
    for _ in range(repetitions):
        start = time.monotonic_ns()
        result = subprocess.run(command, env={**os.environ, "LC_ALL": "C"}, stdin=subprocess.DEVNULL,
                                capture_output=True, text=True, check=False)
        elapsed = (time.monotonic_ns() - start) / 1_000_000
        if result.returncode != 0 or not result.stdout.endswith("PROBE"):
            raise RuntimeError(f"late or missing launch marker: {command} status={result.returncode} stdout={result.stdout!r}")
        pool.append(elapsed)
    return pool


DEFAULT_REPETITIONS = 200
TAIL_MIN_SAMPLES = {95: 40, 99: 200}


def percentile(values: list[float], percent: int) -> float | None:
    """Nearest-rank empirical quantile, withheld below two upper-tail observations."""
    if len(values) < TAIL_MIN_SAMPLES[percent]:
        return None
    ordered = sorted(values)
    position = (len(ordered) * percent + 99) // 100 - 1
    return ordered[position]


def summarize(shell: str, values: list[float]) -> dict:
    return {"shell": shell, "median_ms": statistics.median(values), "p95_ms": percentile(values, 95),
            "p99_ms": percentile(values, 99), "mean_ms": statistics.mean(values), "sample_count": len(values)}


def sample_matches_thresholds(data: dict) -> bool:
    """Derive bounded-sample statistics from raw observations, not reported percentiles."""
    if data.get("schema") != 2:
        return False
    repetitions = data.get("repetitions")
    rows = data.get("workloads")
    if type(repetitions) is not int or repetitions < DEFAULT_REPETITIONS:
        return False
    if not isinstance(rows, list) or not rows or data.get("workload_count") != len(rows):
        return False
    ids = set()
    splice, bash, tails = [], [], []
    for row in rows:
        if not isinstance(row, dict) or not isinstance(row.get("id"), str) or row["id"] in ids:
            return False
        ids.add(row["id"])
        first, second = row.get("raw_splice_ms"), row.get("raw_bash_ms")
        for values in (first, second):
            if not isinstance(values, list) or len(values) != repetitions:
                return False
            if any(type(value) not in (int, float) or not math.isfinite(value) or value < 0
                   for value in values):
                return False
        splice.append(statistics.median(first))
        bash.append(statistics.median(second))
        tails.append(percentile(first, 95))
    baseline = statistics.median(bash)
    if baseline <= 0 or any(tail is None for tail in tails):
        return False
    reduction = 100 * (baseline - statistics.median(splice)) / baseline
    return reduction >= 60.0 and max(tails) < 5.0


def loaded_performance_actual(data: dict) -> int:
    # The serial subprocess driver does not establish the required loaded
    # Linux reference profile, even when its numerical sample meets targets.
    # A future loaded campaign needs its own verified measurement contract.
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--executable", default=str(ROOT / "build/splice"))
    parser.add_argument("--repetitions", type=int, default=DEFAULT_REPETITIONS)
    parser.add_argument("--warmup", type=int, default=2)
    args = parser.parse_args()
    if args.repetitions < 1:
        parser.error("--repetitions must be positive")
    if args.warmup < 0:
        parser.error("--warmup must be non-negative")
    protocol = json.loads((ROOT / "benchmarks" / "protocol.json").read_text())
    workloads = []
    for workload in protocol["corpus"]:
        script = workload["script"] + " && /usr/bin/printf PROBE"
        splice_values = sample([args.executable, "-c", script], args.repetitions, args.warmup)
        row = {"id": workload["id"], "script": workload["script"], "splice": summarize("splice", splice_values),
               "raw_splice_ms": splice_values}
        if shutil.which("bash"):
            bash_values = sample(["bash", "--noprofile", "--norc", "-c", script], args.repetitions, args.warmup)
            row["bash"] = summarize("bash", bash_values)
            row["raw_bash_ms"] = bash_values
        workloads.append(row)
    splice_medians = [row["splice"]["median_ms"] for row in workloads]
    bash_medians = [row["bash"]["median_ms"] for row in workloads if "bash" in row]
    reduction = None
    if bash_medians:
        baseline = statistics.median(bash_medians)
        measured = statistics.median(splice_medians)
        reduction = 100 * (baseline - measured) / baseline if baseline else None
    evidence = {"schema": 2, "profile": "serial-subprocess",
                "quantile_method": "nearest-rank", "tail_min_samples": {"p95": 40, "p99": 200}, "protocol": str(ROOT / "benchmarks/protocol.json"), "repetitions": args.repetitions,
                "warmup": args.warmup, "endpoint": "subprocess start to final PROBE stdout marker",
                "workload_count": len(workloads), "workloads": workloads,
                "dispatch_reduction_percent": reduction, "target_status": "computed-not-accepted"}
    evidence["sample_thresholds_met"] = sample_matches_thresholds(evidence)
    target = ROOT / "artifacts" / "benchmark.json"
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(json.dumps(evidence, indent=2) + "\n")
    print(json.dumps({"workload_count": len(workloads), "repetitions": args.repetitions,
                      "dispatch_reduction_percent": reduction, "target_status": "computed-not-accepted"}))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
