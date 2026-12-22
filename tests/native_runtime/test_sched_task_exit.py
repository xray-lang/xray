"""Check task diagnostics across the standalone process boundary."""
import subprocess
import sys


def main():
    result = subprocess.run([sys.argv[1], "warn"], capture_output=True, text=True, timeout=10, encoding="utf-8", errors="strict")
    if (result.returncode != 0 or result.stdout or
            result.stderr.count("[Unobserved Error]") != 1 or "at task.xr:4:2" not in result.stderr):
        raise AssertionError(("warn", result))

    # A panic terminates even if another reference still owns the task.
    for mode in ("boundary", "dropped", "retained", "array"):
        result = subprocess.run([sys.argv[1], mode], capture_output=True, text=True, timeout=10, encoding="utf-8", errors="strict")
        expected = "[Uncaught Panic] E0420: division by zero\n"
        if (result.returncode, result.stdout, result.stderr) != (1, "", expected):
            raise AssertionError((mode, result))

    result = subprocess.run([sys.argv[1], "--blocking-exhaustion"], capture_output=True, text=True, timeout=10, encoding="utf-8", errors="strict")
    expected = (
        "[Fatal] E0704: blocking call thread limit exhausted (2 blocked, 1 tasks waiting, limit 1)\n"
        "  2 stopped in probe_wait at task.xr:4:2\n"
    )
    assert (result.returncode, result.stdout, result.stderr) == (1, "", expected), result

    result = subprocess.run([sys.argv[1], "--main-callback-wrong-thread"], capture_output=True, text=True, timeout=10, encoding="utf-8", errors="strict")
    assert (result.returncode, result.stdout, result.stderr) == (
        1, "", "[Fatal] main callback onChange called outside its main thread\n",
    ), result


if __name__ == "__main__":
    main()
