"""Run JSON module fixtures against the register VM and a native executable."""

from pathlib import Path
import shutil
import sys
import tempfile


BINARY, SOURCE_ROOT, FIXTURES = (Path(arg).resolve() for arg in sys.argv[1:])
sys.path.insert(0, str(SOURCE_ROOT / "tests/lib"))
from xraytest import proc


def run(args, cwd):
    command = list(map(str, args))
    result = proc.run(command, cwd=cwd, timeout=30)
    if not result.ok or result.stderr:
        raise RuntimeError(
            f"{command!r}: exit {result.returncode}, timeout {result.timed_out}, "
            f"stdout {result.stdout!r}, stderr {result.stderr!r}"
        )
    return result.stdout


def main():
    with tempfile.TemporaryDirectory(prefix="xray-json-module-") as temporary:
        work = Path(temporary)
        shutil.copytree(SOURCE_ROOT / "stdlib/json", work / "json")
        for case in ("valid", "invalid"):
            source = Path(shutil.copyfile(FIXTURES / f"{case}.xr", work / f"{case}.xr"))
            expected = (FIXTURES / f"{case}.out").read_text(encoding="utf-8").encode("utf-8")
            vm = run([BINARY, "run", source], work)
            image = work / (f"{case}.exe" if sys.platform == "win32" else case)
            run([BINARY, "build", "--native", source, "-o", image], work)
            native = run([image], work)
            if vm != expected or native != expected:
                raise RuntimeError(
                    f"{case}: expected {expected!r}, VM produced {vm!r}, native produced {native!r}"
                )
            print(f"{case}: VM and native matched {len(expected)} bytes")


if __name__ == "__main__":
    main()
