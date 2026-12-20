"""Exercise differential corpus CLI argument validation in an isolated tree."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().parents[1] / "tools/differential.py"


class DifferentialCLI(unittest.TestCase):
    def test_rejects_empty_corpus(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "tools").mkdir()
            runner = root / "tools/differential.py"
            shutil.copyfile(SCRIPT, runner)
            for count in ("0", "-3"):
                with self.subTest(count=count):
                    result = subprocess.run(
                        [sys.executable, runner, "--count", count],
                        capture_output=True, text=True, timeout=10,
                    )
                    self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
                    self.assertIn("positive", result.stderr)
                    self.assertFalse((root / "artifacts/differential.json").exists())

    @unittest.skipUnless(shutil.which("dash") or shutil.which("bash"), "reference shell required")
    def test_renamed_executable_receives_only_flag_and_script(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "tools").mkdir()
            runner = root / "tools/differential.py"
            shutil.copyfile(SCRIPT, runner)
            target = root / "candidate shell"
            reference = shutil.which("dash") or shutil.which("bash")
            target.write_text(
                '#!/bin/sh\n[ "$#" -eq 2 ] && [ "$1" = "-c" ] || exit 93\n'
                f'exec "{reference}" "$@"\n'
            )
            target.chmod(0o755)
            result = subprocess.run(
                [sys.executable, runner, "--executable", target, "--count", "10"],
                capture_output=True, text=True, timeout=10,
            )
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn('"matches": 10', result.stdout)


if __name__ == "__main__":
    unittest.main()
