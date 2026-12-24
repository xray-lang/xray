"""Keep one import graph live on disk and check the products after each edit."""

import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import proc


def main():
    cli, root = (Path(arg).resolve() for arg in sys.argv[1:3])
    fixtures = root / "tests/lir/programs/h6-module-interface"
    with TemporaryDirectory(prefix="xray-dep-edits-") as directory:
        temporary = Path(directory).resolve()
        work, cache, products = (temporary / name for name in ("project", "cache", "products"))
        for folder in (work, cache, products):
            folder.mkdir()
        env = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1",
                   HOME=str(temporary), USERPROFILE=str(temporary),
                   LOCALAPPDATA=str(cache), XDG_CACHE_HOME=str(cache))
        env.pop("XRAY_WORKERS", None)
        entry, adapter, preferred = (work / name for name in ("main.xr", "adapter.xr", "leaf.xr"))
        for path in (entry, adapter):
            path.write_bytes((fixtures / path.name).read_bytes())
        fallback = work / "leaf/index.xr"
        fallback.parent.mkdir()
        original = (fixtures / "leaf.xr").read_bytes()
        fallback.write_bytes(original)

        def invoke(argv, expected=b"", *, code=0, errors=b""):
            result = proc.run(argv, cwd=work, env=env, timeout=30)
            if (result.timed_out or result.returncode != code or result.stderr != errors or
                    (expected is not None and result.stdout != expected)):
                raise AssertionError((result.argv, result.returncode, result.timed_out,
                                      result.stdout, result.stderr, code, expected, errors))
            return result.stdout

        def exercise(stage, selected, expected):
            native = products / (stage + (".exe" if os.name == "nt" else ""))
            report = json.loads(invoke([cli, "deps", "--json", entry], None))
            wanted = {"entry": str(entry), "stdlib": [], "packages": [],
                      "local_modules": [str(selected), str(adapter)]}
            if report != wanted:
                raise AssertionError((stage, report, wanted))
            invoke([cli, "check", entry])
            invoke([cli, "run", entry], expected)
            invoke([cli, "build", "--native", entry, "-o", native], f"Built: {native}\n".encode())
            invoke([native], expected)

        exercise("original", fallback, b"42\n")
        # Same signature, size and modification time, different leaf implementation.
        stamp = fallback.stat()
        fallback.write_bytes(original.replace(b"left + right", b"left+right+1"))
        os.utime(fallback, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
        edited = fallback.stat()
        if (edited.st_size, edited.st_mtime_ns) != (stamp.st_size, stamp.st_mtime_ns):
            raise AssertionError("the body-only edit must preserve size and mtime")
        exercise("edited", fallback, b"43\n")

        # A previously missing sibling outranks the directory entry. A bad
        # signature in that sibling must not fall back to the working index.
        preferred.write_bytes(original.replace(b"left + right", b"left+right+2"))
        exercise("shadowed", preferred, b"44\n")
        preferred.write_bytes(b"export fn combine(left:i64)->i64 {return left}\n")
        diagnostic = f"{adapter}:4:12: error: E0355: too many call arguments"
        error = f"{diagnostic}\n".encode()
        deps_error = (f"xray deps: {diagnostic}\n\nxray deps: dependency analysis failed "
                      f"for '{entry}'\n").replace("\n", os.linesep).encode()
        invoke([cli, "deps", "--json", entry], code=1, errors=deps_error)
        invoke([cli, "check", entry], code=1, errors=error)
        invoke([cli, "run", entry], code=1, errors=error)
        rejected = products / ("rejected.exe" if os.name == "nt" else "rejected")
        invoke([cli, "build", "--native", entry, "-o", rejected], code=1, errors=error)
        if rejected.exists():
            raise AssertionError(f"failed build published {rejected}")
        preferred.unlink()
        exercise("restored", fallback, b"43\n")


if __name__ == "__main__":
    main()
