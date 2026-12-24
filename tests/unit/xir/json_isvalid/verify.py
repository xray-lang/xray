"""Check the public JSON validator through ordinary calls and function values."""
import os
from pathlib import Path
import sys
import tempfile

binary, root = (Path(arg).resolve() for arg in sys.argv[1:])
fixtures = Path(__file__).resolve().parent
sys.path.insert(0, str(root / "tests/lib"))
from xraytest import proc


def main():
    documents = b"false\ntrue\nfalse\ntrue\nfalse\ntrue\ntrue\ntrue\nfalse\ntrue\nfalse\nfalse\nfalse\ntrue\n"
    with tempfile.TemporaryDirectory(prefix="xray-public-json-") as directory:
        work = Path(directory)
        empty = work / "empty"
        empty.mkdir()
        for name, expected, stdlib in (
            ("documents", documents, root / "stdlib"),
            ("documents", documents, empty),
            ("shadow", b"true\nfalse\n", empty),
            ("both_owners", b"true\n", empty),
        ):
            source = fixtures / f"{name}.xr"
            image = work / f"{name}-{stdlib.name}.exe"
            env = {**os.environ, "XRAY_STDLIB_PATH": str(stdlib)}
            vm = proc.run([binary, "run", source], cwd=work, env=env, timeout=30)
            proc.run([binary, "build", "--native", source, "-o", image], cwd=work, env=env, timeout=30, check=True)
            native = proc.run([image], cwd=work, env=env, timeout=30)
            for result in (vm, native):
                if not result.ok or result.stdout != expected or result.stderr:
                    raise RuntimeError(f"{name} expected {expected!r}, got {result!r}")
        for name, diagnostic in (
            ("extra", b"E0327: unknown named argument"),
            ("extra_positional", b"E0355: too many call arguments"),
            ("no_argument", b"E0355: missing required call argument"),
            ("unqualified", b"E0351: there is no value with this name here"),
            ("type_argument", b"E0357: give all type arguments of the call or none"),
            ("wrong_type", b"E0352: this value has another type than this place needs"),
        ):
            source = fixtures / f"{name}.xr"
            image = work / f"{name}.exe"
            vm = proc.run([binary, "run", source], cwd=work, timeout=30)
            build = proc.run([binary, "build", "--native", source, "-o", image], cwd=work, timeout=30)
            if (vm.timed_out or build.timed_out or vm.returncode != 1 or build.returncode != 1 or
                    vm.stdout or build.stdout or diagnostic not in vm.stderr or vm.stderr != build.stderr or image.exists()):
                raise RuntimeError(f"{name} expected {diagnostic!r}, got {vm!r} and {build!r}")


if __name__ == "__main__":
    main()
