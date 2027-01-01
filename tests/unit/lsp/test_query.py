"""Ask about texts of an editor in a project whose own files are not written yet."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

program, stdlib = map(Path, sys.argv[1:3])
with tempfile.TemporaryDirectory(prefix="xray-lsp-query-") as folder:
    root = Path(folder).resolve()
    (root / "xray.toml").write_text('[project]\nname = "query"\nversion = "1.0.0"\nmain = "root.xr"\n', encoding="utf-8")
    command = [program, (root / "root.xr").as_uri(), (root / "lib.xr").as_uri(), root]
    environment = dict(os.environ, XRAY_STDLIB_PATH=str(stdlib.resolve()))
    raise SystemExit(subprocess.run(command, env=environment, timeout=580).returncode)
