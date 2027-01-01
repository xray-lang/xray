"""Ask for the programs that contain a file, in folders of scripts and in a project."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

program, stdlib = map(Path, sys.argv[1:3])
FILES = {
    # Scripts: a program reaches only files below its own directory.
    "scripts/start.xr": 'import "./lib/one" as one\n',
    "scripts/other.xr": 'print("not about these files")\n',
    "scripts/lib/one.xr": "export fn one() -> i64 { return 1 }\n",
    "scripts/lib/two.xr": 'import "./one" as one\n',
    "scripts/lib/alone.xr": "print(1)\n",
    # A cycle has no first file, so the file in question starts the program.
    "ring/a.xr": 'import "./b" as b\n',
    "ring/b.xr": 'import "./a" as a\n',
    # A project: a file can be used from any directory of it.
    "project/xray.toml": '[project]\nname = "scope"\nversion = "1.0.0"\nmain = "src/main.xr"\n',
    "project/src/main.xr": 'import "./middle" as middle\n',
    "project/src/middle.xr": 'import "./deep" as deep\n',
    "project/src/deep.xr": "export const DEEP = 1\n",
    "project/tests/deep_test.xr": 'import "../src/deep" as deep\n',
    "project/src/broken.xr": 'import "./deep" as deep\nvar *** = ;\n',
}


def check(root: Path, asked: str, programs: set[str], files: set[str], opened: tuple[str, str] | None = None) -> None:
    arguments = [root, (root / asked).as_uri()]
    if opened:
        arguments += [(root / opened[0]).as_uri(), opened[1]]
    result = subprocess.run([program, *arguments], env=dict(os.environ, XRAY_STDLIB_PATH=str(stdlib.resolve())),
                            capture_output=True, encoding="utf-8", errors="strict", timeout=100)
    assert result.returncode == 0, (asked, result.returncode, result.stdout, result.stderr)
    found: dict[str, set[str]] = {"file": set(), "open": set(), "program": set()}
    for line in result.stdout.splitlines():
        kind, uri = line.split(" ", 1)
        assert uri.startswith(root.as_uri() + "/"), uri
        found[kind].add(uri[len(root.as_uri()) + 1:])
    assert found["program"] == programs, (asked, found)
    assert found["file"] | found["open"] == files, (asked, found)
    assert found["open"] == ({opened[0]} & files if opened else set()), (asked, found)


with tempfile.TemporaryDirectory(prefix="xray-lsp-scope-") as temporary:
    root = Path(temporary).resolve()
    for name, text in FILES.items():
        (root / name).parent.mkdir(parents=True, exist_ok=True)
        (root / name).write_text(text, encoding="utf-8")
    one = {"scripts/start.xr", "scripts/lib/one.xr", "scripts/lib/two.xr"}
    check(root, "scripts/lib/one.xr", {"scripts/start.xr", "scripts/lib/two.xr"}, one)
    check(root, "scripts/lib/alone.xr", {"scripts/lib/alone.xr"}, {"scripts/lib/alone.xr"})
    check(root, "ring/a.xr", {"ring/a.xr"}, {"ring/a.xr", "ring/b.xr"})
    check(root, "project/src/deep.xr",
          {"project/src/main.xr", "project/tests/deep_test.xr", "project/src/broken.xr"},
          {name for name in FILES if name.startswith("project/") and name.endswith(".xr")})
    # The text of the editor counts, not the file: one imports nothing any more, one is new.
    check(root, "scripts/lib/one.xr", {"scripts/start.xr"}, {"scripts/start.xr", "scripts/lib/one.xr"},
          ("scripts/lib/two.xr", "print(2)\n"))
    check(root, "scripts/lib/one.xr", {"scripts/new.xr", "scripts/start.xr", "scripts/lib/two.xr"}, one | {"scripts/new.xr"},
          ("scripts/new.xr", 'import { one } from "./lib/one"\n'))
    check(root, "scripts/lib/alone.xr", {"scripts/lib/alone.xr"}, {"scripts/lib/alone.xr"}, ("scripts/new.xr", "print(3)\n"))
