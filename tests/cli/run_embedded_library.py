"""Check the standard library that is built into the compiler.

An empty folder in XRAY_STDLIB_PATH leaves only the embedded copy; a folder with
some files replaces just these. The catalogues use the library of the source tree,
so only this test sees the embedded one.
"""

from __future__ import annotations

import argparse
import json
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PROGRAMS = ("basics/all_stdlib_imports", "library_submodules/path", "library_submodules/logical",
            "library_submodules/separator", "json_scalar/public_nullable_parse_merge", "json_scalar/public_path_edit")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--xray", type=Path, required=True)
    xray = str(parser.parse_args().xray.resolve(strict=True))
    fixtures = ROOT / "tests/fixtures/lir_cli"

    with tempfile.TemporaryDirectory(prefix="xray-embedded-library-") as folder:
        work = Path(folder).resolve()
        empty, disk = work / "empty", work / "disk"
        empty.mkdir()
        (disk / "path").mkdir(parents=True)

        def run(library: Path, *command: str) -> str:
            result = subprocess.run(command, cwd=work, env=dict(os.environ, XRAY_STDLIB_PATH=str(library)),
                                    capture_output=True, timeout=300)
            assert (result.returncode, result.stderr) == (0, b""), (command, result)
            return result.stdout.decode("utf-8")

        for program in PROGRAMS:
            source = fixtures / f"{program}.xr"
            stated = json.loads(source.with_name("cases.json").read_text(encoding="utf-8"))[source.stem]["stdout"]
            assert run(empty, xray, "run", str(source)) == stated, program
        product = str(work / "program.exe")
        source = fixtures / "library_submodules/path.xr"
        run(empty, xray, "build", str(source), "-o", product)
        assert run(empty, product) == "embedded.xr\n"

        header = "export fn basename(raw: string, windows: bool) -> string {"
        original = (ROOT / "stdlib/path/_lexical.xr").read_text(encoding="utf-8")
        assert original.count(header) == 1
        replaced = original.replace(header, header + '\n    if (raw == "dir/embedded.xr") { return "disk.xr" }')
        (disk / "path/_lexical.xr").write_text(replaced, encoding="utf-8")
        (disk / "path/posix.xr").write_text('export const sep: string = "override"\n', encoding="utf-8")
        assert run(disk, xray, "run", str(source)) == "disk.xr\n"
        assert run(disk, xray, "run", str(fixtures / "library_submodules/separator.xr")) == "override\n"


if __name__ == "__main__":
    main()
