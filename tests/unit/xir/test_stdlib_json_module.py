"""Run JSON module fixtures against the register VM and a native executable."""

from pathlib import Path
import shutil
import sys
import tempfile


BINARY, SOURCE_ROOT, *SUITES = (Path(arg).resolve() for arg in sys.argv[1:])
if not SUITES:
    raise SystemExit("expected at least one JSON fixture directory")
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


def check_fixtures(fixtures):
    with tempfile.TemporaryDirectory(prefix="xray-json-module-") as temporary:
        work = Path(temporary)
        shutil.copytree(SOURCE_ROOT / "stdlib/json", work / "json")
        cases = ["valid", "invalid"]
        if fixtures.name == "json_numbers":
            cases.append("offsets")
        for case in cases:
            source = Path(shutil.copyfile(fixtures / f"{case}.xr", work / f"{case}.xr"))
            expected = (fixtures / f"{case}.out").read_text(encoding="utf-8").encode("utf-8")
            vm = run([BINARY, "run", source], work)
            image = work / (f"{case}.exe" if sys.platform == "win32" else case)
            run([BINARY, "build", "--native", source, "-o", image], work)
            native = run([image], work)
            if vm != expected or native != expected:
                raise RuntimeError(
                    f"{case}: expected {expected!r}, VM produced {vm!r}, native produced {native!r}"
                )
            print(f"{case}: VM and native matched {len(expected)} bytes")
        wrong_type = fixtures / "wrong_type.xr"
        if wrong_type.is_file():
            source = Path(shutil.copyfile(wrong_type, work / wrong_type.name))
            image = work / "wrong_type.exe"
            vm = proc.run([BINARY, "run", source], cwd=work, timeout=30)
            build = proc.run([BINARY, "build", "--native", source, "-o", image], cwd=work, timeout=30)
            if (vm.timed_out or build.timed_out or vm.returncode != 1 or build.returncode != 1 or
                    vm.stdout or build.stdout or b"E0352: this value has another type than this place needs" not in vm.stderr or
                    vm.stderr != build.stderr or image.exists()):
                raise RuntimeError(f"{source.name}: unexpected rejection: {vm!r}, {build!r}")


if __name__ == "__main__":
    for fixtures in SUITES:
        check_fixtures(fixtures)
