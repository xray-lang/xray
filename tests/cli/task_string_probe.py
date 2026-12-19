"""Check continuation owners on resume, cancellation and fatal exit."""
import os
from pathlib import Path
import subprocess
import sys


def check(executable, status, stdout, stderr, *args):
    child = subprocess.run([executable, *args], env=dict(os.environ, XRAY_BACKTRACE="0", NO_COLOR="1"),
                           capture_output=True, timeout=10)
    actual = child.returncode, child.stdout, child.stderr
    if actual != (status, stdout.encode(), stderr.encode()):
        raise AssertionError((executable, actual))


if __name__ == "__main__":
    check(sys.argv[1], 0, "already printed\n11\n温州猫\n12\n温州猫\n12\n", "")
    check(sys.argv[2], 1, "7\n", "fatal owner parked" + os.linesep +
          "[Uncaught Panic] E0420: division by zero\n")
    fixture = Path(__file__).resolve().parents[1] / "fixtures" / "lir_cli" / "task_await" / "panic_string.xr"
    escaped = "".join(f"\\x{ord(c):02x}" if c == "\\" or ord(c) < 32 or ord(c) == 127 else c for c in str(fixture))
    check(sys.argv[2], 1, "7\n", "cancelled owner released" + os.linesep +
          f"[Uncaught Cancellation] at {escaped}:11:1-11:1\n", "--cancel")
