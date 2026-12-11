"""Check task diagnostics across the standalone process boundary."""
import subprocess
import sys


def main():
    for mode in ("boundary", "warn"):
        result = subprocess.run([sys.argv[1], mode], capture_output=True, text=True, timeout=10)
        kind = "Error" if mode == "warn" else "Panic"
        marker = f"[Unobserved {kind}]"
        if result.stderr.count(marker) != 1 or "at task.xr:4:2" not in result.stderr:
            raise AssertionError((mode, result.stderr, result.returncode))
        expected = 0 if mode == "warn" else 1
        if result.returncode != expected or result.stdout:
            raise AssertionError((mode, result.stdout, result.stderr, result.returncode))

    # A task made outside every recovery boundary ends the program where it
    # panics, whether or not anything still holds it.
    for mode in ("dropped", "retained", "array"):
        result = subprocess.run([sys.argv[1], mode], capture_output=True, text=True, timeout=10)
        assert (result.returncode, result.stdout) == (1, ""), (mode, result)
        assert result.stderr.startswith("[Uncaught Panic] E0"), (mode, result.stderr)
        assert "[Unobserved" not in result.stderr, (mode, result.stderr)

    result = subprocess.run([sys.argv[1], "--blocking-exhaustion"], capture_output=True, text=True, timeout=10)
    expected = (
        "[Fatal] E0704: blocking call thread limit exhausted (2 blocked, 1 tasks waiting, limit 1)\n"
        "  2 stopped in probe_wait at task.xr:4:2\n"
    )
    assert (result.returncode, result.stdout, result.stderr) == (1, "", expected), result

    result = subprocess.run([sys.argv[1], "--main-callback-wrong-thread"], capture_output=True, text=True, timeout=10)
    assert (result.returncode, result.stdout, result.stderr) == (
        1, "", "[Fatal] main callback onChange called outside its main thread\n",
    ), result


if __name__ == "__main__":
    main()
