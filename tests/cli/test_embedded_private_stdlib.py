"""Exercise embedded dependencies through VM and actual native execution."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile


def main():
    binary, repository = (Path(arg).resolve(strict=True) for arg in sys.argv[1:3])
    assert sys.argv[3:] in ([], ["--all29"])
    fixtures = repository / "tests/fixtures/lir_cli/embedded_private_stdlib"
    with tempfile.TemporaryDirectory(prefix="xray-embedded-private-") as directory:
        root = Path(directory).resolve()

        def run(directory, argv, expected=0):
            result = subprocess.run(
                argv, cwd=root, env=dict(os.environ, XRAY_STDLIB_PATH=str(directory), NO_COLOR="1"),
                stdin=subprocess.DEVNULL, capture_output=True,
            )
            assert result.returncode == expected, (argv, result.stdout, result.stderr)
            return result.stdout, result.stderr

        empty = root / "empty"
        empty.mkdir()
        suffix = ".exe" if os.name == "nt" else ""

        def verify(label, stdlib, fixture, expected):
            native = root / ("program-" + label + suffix)
            vm = run(stdlib, [binary, "run", fixture])
            run(stdlib, [binary, "build", fixture, "-o", native])
            assert run(stdlib, [native]) == vm == (expected, b"")

        if sys.argv[3:]:
            verify("all29", empty, repository / "tests/smoke/all_stdlib_imports.xr", b"42\n")
            return

        disk = root / "disk"
        override = disk / "path/_lexical.xr"
        override.parent.mkdir(parents=True)
        original = (repository / "stdlib/path/_lexical.xr").read_bytes()
        header = b"export fn basename(raw: string, windows: bool) -> string {"
        assert original.count(header) == 1
        override.write_bytes(original.replace(header, header + b'\n    if (raw=="dir/embedded.xr") { return "disk.xr" }'))
        verify("embedded", empty, fixtures / "path.xr", b"embedded.xr\n")
        verify("disk", disk, fixtures / "path.xr", b"disk.xr\n")
        cases = repository / "tests/diff/cases/semantics/stdlib"
        verify("posix", empty, cases / "path_isabsolute.xr", b"true\nfalse\ntrue\nfalse\nabs\nrel\n")
        windows = cases / "path_windows_verbatim_join.xr"
        verify("windows", empty, windows, windows.with_suffix(".xr.expected").read_bytes())
        verify("logical", empty, fixtures / "logical.xr", "a/中/file\n".encode("utf-8"))

        # Only the quoted stdlib name may select the embedded module. A real
        # file in the selected stdlib root still wins over its embedded copy.
        probe = root / "separator.xr"
        probe.write_bytes(b'import "std/path/posix" as posix\nprint(posix.sep)\n')
        (disk / "path/posix.xr").write_bytes(b'export const sep: string = "override"\n')
        verify("posix-override", disk, probe, b"override\n")

        def reject(label, source, diagnostic):
            entry = root / (label + ".xr")
            entry.write_bytes(source)
            output = root / (label + suffix)
            vm = run(empty, [binary, "run", entry], 1)
            assert run(empty, [binary, "build", entry, "-o", output], 1) == vm
            assert vm == (b"", diagnostic) and not output.exists()

        reject("relative", b'import "./path/posix" as posix\nprint(posix.sep)\n',
               f"{root / 'relative.xr'}:1:1: error: E0501: module './path/posix' not found\n".encode())
        reject("traversal", b'import "std/path/../path/posix" as posix\nprint(posix.sep)\n',
               f"{root / 'traversal.xr'}:1:1: error: E0502: module 'std/path/../path/posix' cannot be imported from here\n".encode())
        reject("mismatch", b'import "std/path/posix" as foreign\nimport path\nprint(path.Path("a").join(foreign.PosixPath("/tmp/x")).toString())\n',
               f"{root / 'mismatch.xr'}:3:35: error: E0352: this value has another type than this place needs: `path.PosixPath` instead of `path.Path`\n".encode())
        reject("private", b'import { LogicalPath } from "std/path/logical"\nprint(LogicalPath("bad").toString())\n',
               f"{root / 'private.xr'}:2:7: error: E0377: this constructor is private to its class\n".encode())
        reject("logical-type", b'import path\nimport "std/path/logical" as logical\nprint(path.Path("a").join(logical.LogicalPath.from("x")!).toString())\n',
               f"{root / 'logical-type.xr'}:3:56: error: E0352: this value has another type than this place needs: `path.LogicalPath` instead of `path.Path`\n".encode())

        # Resolve the implicit JSON owners as well as their relative imports.
        for name in ("public_nullable_parse_merge", "public_path_edit", "public_require_path"):
            fixture = fixtures.parent / "json_scalar" / (name + ".xr")
            verify(name, empty, fixture, fixture.with_suffix(".out").read_bytes())
        # Embedding a dependency must not grant direct import authority.
        for name, message in (("missing", "E0501: module 'std/path/missing_embedded_test' not found"),
                              ("private_types", "E0502: module 'std/json/types' cannot be imported from here")):
            source = fixtures / (name + ".xr")
            rejected = root / (name + suffix)
            vm = run(empty, [binary, "run", source], 1)
            assert run(empty, [binary, "build", source, "-o", rejected], 1) == vm
            assert vm == (b"", f"{source}:1:1: error: {message}\n".encode()) and not rejected.exists()


if __name__ == "__main__":
    main()
