"""Exercise nullable field omission in nominal struct literals on VM and native."""
from pathlib import Path
import sys
import tempfile

cli, root = (Path(arg).resolve() for arg in sys.argv[1:])
fixtures = Path(__file__).resolve().parent
sys.path.insert(0, str(root / "tests/lib"))
from xraytest import proc


def main():
    expected = b"true\nlin@example.com\ntrue\ntrue\ndeclared\ntrue\n"
    with tempfile.TemporaryDirectory(prefix="xray-nullable-field-") as directory:
        work = Path(directory)
        for name in ("positive", "required", "private"):
            source = fixtures / (name + ".xr")
            image = work / (name + (".exe" if sys.platform == "win32" else ""))
            vm = proc.run([cli, "run", source], cwd=work, timeout=30)
            build = proc.run([cli, "build", "--native", source, "-o", image], cwd=work, timeout=30)
            if name == "positive":
                if not build.ok or not image.is_file():
                    raise RuntimeError((name, build))
                native = proc.run([image], cwd=work, timeout=30)
                if not (vm.ok and native.ok and vm.stdout == native.stdout == expected and vm.stderr == native.stderr == b""):
                    raise RuntimeError((name, vm, native))
            elif (vm.timed_out or build.timed_out or vm.returncode != 1 or build.returncode != 1 or
                  vm.stdout or build.stdout or vm.stderr != build.stderr or
                  b"E0381: this literal must also give the fields that have no default value" not in vm.stderr or image.exists()):
                raise RuntimeError((name, vm, build))


if __name__ == "__main__":
    main()
