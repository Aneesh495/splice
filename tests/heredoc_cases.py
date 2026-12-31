#!/usr/bin/env python3
"""External commands must consume heredocs larger than pipe capacity."""
import pathlib
import subprocess
import sys

executable = pathlib.Path(sys.argv[1]).resolve()
# Under Linux's individual argument limit but larger than a conventional
# 64 KiB pipe. Lines vary to detect loss, duplication, and truncation.
body = "".join(f"{n:05d}:" + "x" * 91 + "\n" for n in range(1024))
for command in ("/bin/cat", "/bin/cat | /bin/cat"):
    script = command + " <<'EOT'\n" + body + "EOT\n"
    # For the pipeline case attach the document to the first command.
    if "|" in command:
        script = "/bin/cat <<'EOT' | /bin/cat\n" + body + "EOT\n"
    try:
        run = subprocess.run([str(executable), "-c", script], text=True,
                             capture_output=True, timeout=8, check=False)
    except subprocess.TimeoutExpired as error:
        raise AssertionError(f"large heredoc blocked: {command}") from error
    assert run.returncode == 0, (command, run.returncode, run.stderr)
    assert run.stdout == body, (command, len(run.stdout), len(body))
    assert not run.stderr, run.stderr
print("Verified both external-command and pipeline heredocs, 100352 bytes each.")
