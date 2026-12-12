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
        root = Path(directory)

        def run(directory, argv, expected=0):
            result = subprocess.run(
                argv, cwd=root, env=dict(os.environ, XRAY_STDLIB_PATH=str(directory), NO_COLOR="1"),
                stdin=subprocess.DEVNULL, capture_output=True, timeout=30,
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
        # Resolve the implicit JSON owners as well as their relative imports.
        for name in ("public_nullable_parse_merge", "public_path_edit", "public_require_path"):
            fixture = fixtures.parent / "json_scalar" / (name + ".xr")
            verify(name, empty, fixture, fixture.with_suffix(".out").read_bytes())
        # Embedding a dependency must not grant direct import authority.
        for name, message in (("missing", b"module not found"), ("private_types", b"module graph build failed")):
            source = fixtures / (name + ".xr")
            rejected = root / (name + suffix)
            vm = run(empty, [binary, "run", source], 1)
            assert run(empty, [binary, "build", source, "-o", rejected], 1) == vm
            assert vm == (b"", b"error: " + message + b"\n") and not rejected.exists()


if __name__ == "__main__":
    main()
