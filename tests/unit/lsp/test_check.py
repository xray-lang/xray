"""Check the texts of an editor in a project whose own files are not written yet."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

program, stdlib = map(Path, sys.argv[1:3])
with tempfile.TemporaryDirectory(prefix="xray-lsp-check-") as folder:
    root = Path(folder).resolve()
    (root / "xray.toml").write_text('[project]\nname = "check"\nversion = "1.0.0"\nmain = "root.xr"\n', encoding="utf-8")
    (root / "disk.xr").write_text('// only on the disk\nexport fn value() -> i64 { return true }\nfn hidden() {}\n', encoding="utf-8")
    uris = [(root / name).as_uri() for name in ("root.xr", "lib.xr", "disk.xr")]
    environment = dict(os.environ, XRAY_STDLIB_PATH=str(stdlib.resolve()))
    raise SystemExit(subprocess.run([program, *uris], env=environment, timeout=580).returncode)
