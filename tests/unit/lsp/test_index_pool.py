"""Give the index workers a folder with files of every kind."""
from pathlib import Path
import subprocess
import sys
import tempfile

with tempfile.TemporaryDirectory(prefix="xray-lsp-index-") as folder:
    root = Path(folder).resolve() / "fixture-inputs #"
    (root / "nested").mkdir(parents=True)
    (root / ".ignored").mkdir()
    (root / "alpha.xr").write_text("/* 😀 */ export fn alpha()->i64 { return 1 }\n", encoding="utf-8")
    (root / "recovered.xr").write_text("export fn kept()->i64 { return 1 }\nvar *** = ;\n", encoding="utf-8")
    (root / "nested" / "emoji-😀.xr").write_text("fn third()->i64 { return 3 }\n", encoding="utf-8")
    (root / ".ignored" / "hidden.xr").write_text("fn hidden()->i64 { return 4 }\n", encoding="utf-8")
    (root / "readme.txt").write_text("not a source", encoding="utf-8")
    raise SystemExit(subprocess.run([sys.argv[1], str(root)], timeout=280).returncode)
