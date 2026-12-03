"""Check the instrumented continuations on a normal and a panic exit."""
import os
import subprocess
import sys


def check(executable, status, stdout, stderr):
    child = subprocess.run([executable], env=dict(os.environ, XRAY_BACKTRACE="0", NO_COLOR="1"),
                           capture_output=True, encoding="utf-8", timeout=10)
    actual = child.returncode, child.stdout, child.stderr
    if actual != (status, stdout, stderr):
        raise AssertionError((executable, actual))


if __name__ == "__main__":
    check(sys.argv[1], 0, "already printed\n11\n温州猫\n12\n温州猫\n12\n", "")
    check(sys.argv[2], 1, "7\n", "[Uncaught Panic] E0420: division by zero\n")
