"""Exercise public JSON error identity, typed catches and lexical shadowing."""

from pathlib import Path
import sys
import tempfile

binary, root = (Path(arg).resolve() for arg in sys.argv[1:])
fixtures = Path(__file__).resolve().parent
sys.path.insert(0, str(root / "tests/lib"))
from xraytest import proc


def invoke(args, work):
    result = proc.run(args, cwd=work, timeout=30)
    if result.timed_out:
        raise RuntimeError(f"{args!r} timed out")
    return result


def main():
    expected = b"syntax\ntype\nrange\nmissing\nunknown\nduplicate\n1.25\n"
    with tempfile.TemporaryDirectory(prefix="xray-json-error-") as directory:
        work = Path(directory)
        cases = (("classify", expected), ("shadow", expected), ("callback_effect", b"42\n"),
                 ("pattern", b"error\ninteger\n"), ("policy", b"reject\nignore\nfalse\n"),
                 ("policy_shadow", b"local\n"), ("encode_error", b"42\nnon-finite\n42\n"))
        for name, output in cases:
            source = fixtures / f"{name}.xr"
            image = work / (name + (".exe" if sys.platform == "win32" else ""))
            vm = invoke([binary, "run", source], work)
            build = invoke([binary, "build", "--native", source, "-o", image], work)
            if build.returncode or build.stderr:
                raise RuntimeError(f"{name} native build failed: {build!r}")
            native = invoke([image], work)
            for result in (vm, native):
                if result.returncode or result.stdout != output or result.stderr:
                    raise RuntimeError(f"{name} expected {output!r}, got {result!r}")
        for name, diagnostic in (
            ("unqualified", b"E0351: there is no type with this name here"),
            ("unknown_member", b"E0380: the enum has no such variant"),
            ("encode_error_bad_variant", b"E0380: the enum has no such variant"),
            ("policy_bad_variant", b"E0380: the enum has no such variant"),
            ("policy_unqualified", b"E0351: there is no type with this name here"),
            ("unhandled", b"E0331"),
            ("foreign", b"E0331"),
        ):
            source = fixtures / f"{name}.xr"
            image = work / f"{name}.exe"
            vm = invoke([binary, "run", source], work)
            build = invoke([binary, "build", "--native", source, "-o", image], work)
            if (vm.returncode != 1 or build.returncode != 1 or vm.stdout or build.stdout
                    or diagnostic not in vm.stderr or vm.stderr != build.stderr or image.exists()):
                raise RuntimeError(f"{name} expected {diagnostic!r}, got {vm!r} and {build!r}")


if __name__ == "__main__":
    main()
