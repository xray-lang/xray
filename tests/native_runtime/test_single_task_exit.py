"""A dropped task reports through the standalone process boundary."""
import subprocess
import sys


def main():
    for mode in ("dropped", "retained", "warn", "array"):
        result = subprocess.run([sys.argv[1], mode], capture_output=True, text=True, timeout=10)
        kind = "Error" if mode == "warn" else "Panic"
        marker = f"[Unobserved {kind}]"
        if result.stderr.count(marker) != 1 or "at task.xr:4:2" not in result.stderr:
            raise AssertionError((mode, result.stderr, result.returncode))
        expected = 0 if mode == "warn" else 1
        if result.returncode != expected or result.stdout:
            raise AssertionError((mode, result.stdout, result.stderr, result.returncode))


if __name__ == "__main__":
    main()
