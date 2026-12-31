#!/usr/bin/env python3
"""Regression for the corpus evaluator's status/output comparison."""
import contextlib
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import corpus_generator as corpus


class CorpusOracleTest(unittest.TestCase):
    def evaluate(self, observed, expected, declared=0):
        cases = [{"group": "F01", "name": "fixture", "script": "ignored", "expected_status": declared}]
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "result.json"
            target = str(Path(directory) / "fixture-shell")
            def fake_run(executable, script, cwd):
                return observed if executable == target else expected
            with patch.object(corpus, "CORPUS_CASES", cases), \
                 patch.object(corpus, "run_shell", fake_run), \
                 patch.object(corpus.shutil, "which", return_value="/reference/bash"), \
                 patch.object(sys, "argv", ["corpus", "--executable", target, "--output", str(output)]), \
                 contextlib.redirect_stdout(io.StringIO()):
                status = corpus.main()
            return status, json.loads(output.read_text())["cases"][0]

    def test_zero_exit_wrong_stdout_fails(self):
        status, case = self.evaluate((0, "wrong\n", ""), (0, "right\n", ""))
        self.assertNotEqual(status, 0)
        self.assertFalse(case["passed"])

    def test_zero_exit_wrong_stderr_fails(self):
        status, case = self.evaluate((0, "right\n", "unexpected\n"), (0, "right\n", ""))
        self.assertNotEqual(status, 0)
        self.assertFalse(case["passed"])

    def test_explicit_nonzero_requires_declared_status(self):
        status, case = self.evaluate((1, "", "err"), (1, "", "err"), 1)
        self.assertEqual(status, 0)
        self.assertTrue(case["passed"])
        status, case = self.evaluate((1, "", "err"), (1, "", "err"))
        self.assertNotEqual(status, 0)
        self.assertFalse(case["passed"])

    def test_matching_output_passes(self):
        status, case = self.evaluate((0, "right\n", ""), (0, "right\n", ""))
        self.assertEqual(status, 0)
        self.assertTrue(case["passed"])


if __name__ == "__main__":
    unittest.main()
