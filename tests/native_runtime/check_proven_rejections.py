"""Require the specified paranoid assertion for every forged input."""
import subprocess
import sys


def check(executable, count):
    for number in range(1, count + 1):
        result = subprocess.run([executable, str(number)], capture_output=True, timeout=20)
        lines = result.stderr.splitlines()
        if (result.returncode == 0 or len(lines) != 2 or
                not lines[0].startswith(b"Expected proof: ") or
                not lines[1].startswith(b"[FATAL] ") or
                not lines[1].endswith(b"Check failed: " + lines[0][16:])):
            raise SystemExit(f"{executable} probe {number}: {result!r}")


if __name__ == "__main__":
    check(sys.argv[1], int(sys.argv[2]))
