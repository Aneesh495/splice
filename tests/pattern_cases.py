#!/usr/bin/env python3
"""Compare exact native extended-pattern matching against Bash's independent matcher."""
import itertools
import os
import subprocess
import sys

patterns = [
    "@([a|b]|x)", "@([)]|x)", "@([(]|x)", r"@(\)|x)", r"@(a\|b|x)",
    "@(a|ab)b", "@(ab|a)b", "+(a|ab)b", "*(a|ab)b", "?(a|ab)b",
    "!(a|ab)b", "!(|a)", "+(|a)", "*(|a)", "?(|a)",
    "@(@(a|b)|c)x", "@([[:digit:]|]|x)", "*(ab|a)b", "+(ab|a)b",
]
values = ["", "a", "b", "x", ")", "(", "|", "a|b", "7", "ab", "abb", "aab",
          "abab", "aaab", "ax", "bx", "cx", "abc", "xx", "z"]
cases = list(itertools.product(patterns, values))
args = [value for case in cases for value in case]
env = dict(os.environ, LC_ALL="C")
native = subprocess.run([sys.argv[1], *args], text=True, capture_output=True, timeout=20, check=True, env=env)
oracle = subprocess.run(["bash", "-c", 'while (( $# )); do p=$1; s=$2; shift 2; if [[ "$s" == $p ]]; then echo 1; else echo 0; fi; done', "bash", *args],
                        text=True, capture_output=True, timeout=20, check=True, env=env)
actual, expected = native.stdout.splitlines(), oracle.stdout.splitlines()
assert len(actual) == len(expected) == len(cases)
failures = [(p,s,a,e) for (p,s),a,e in zip(cases,actual,expected) if a!=e]
print(f"Extended pattern mismatches: {len(failures)}/{len(cases)}")
assert not failures, failures[:20]
