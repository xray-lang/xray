from pathlib import Path
import os
import subprocess
import sys
import tempfile


binary, stdlib = map(Path, sys.argv[1:3])
with tempfile.TemporaryDirectory(prefix="xray-lsp-named-") as temporary:
    root = Path(temporary)
    (root / "xray.toml").write_text(
        '[project]\nname="lsp-named"\nmain="root.xr"\n', encoding="utf-8")
    source = root / "root.xr"
    result = subprocess.run(
        [str(binary.resolve()), source.as_uri()], capture_output=True, timeout=30,
        env={**os.environ, "XRAY_STDLIB_PATH": str(stdlib.resolve())})
    assert result.returncode == 0, (result.returncode, result.stdout, result.stderr)
    assert b"AddressSanitizer" not in result.stderr and b"runtime error:" not in result.stderr
    assert result.stdout.endswith(b"PASS physical0/0\r\n") or result.stdout.endswith(b"PASS physical0/0\n")
    assert not source.exists()
    print(result.stdout.decode("utf-8"), end="")


with tempfile.TemporaryDirectory(prefix="xray-lsp-path-") as temporary:
    parent = Path(temporary).resolve(strict=True)
    target, link = parent / "target", parent / "alias"
    project, alias = target / "project", link / "project"
    project.mkdir(parents=True)
    (project / "xray.toml").write_text(
        '[project]\nname="lsp-paths"\nmain="root.xr"\n', encoding="utf-8")
    (project / "disk.xr").write_bytes("/* bad */\r\n/* 😀 */ var *** = ;\r\n".encode())
    if os.name == "nt":
        subprocess.run(["cmd.exe", "/d", "/c", "mklink", "/J", "alias", "target"],
                       cwd=parent, capture_output=True, check=True, timeout=10)
        # Windows authority uses GetFullPathNameW, preserving junction names.
        duplicate = alias.as_uri() + "/%6Cib.xr"
        disk = alias / "disk.xr"
    else:
        link.symlink_to(target, target_is_directory=True)
        duplicate = (project / "lib.xr").as_uri()
        disk = project / "disk.xr"
    assert alias.samefile(project)
    source, library = alias / "root.xr", alias / "lib.xr"
    result = subprocess.run(
        [str(binary.resolve()), "--paths", source.as_uri(), library.as_uri(), duplicate,
         disk.as_uri(), alias.as_uri() + "/bad%2Froot.xr"], capture_output=True, timeout=30,
        env={**os.environ, "XRAY_STDLIB_PATH": str(stdlib.resolve())})
    assert result.returncode == 0, (result.returncode, result.stdout, result.stderr)
    assert not result.stderr and result.stdout.rstrip().endswith(b"PASS physical0/0")
    assert not source.exists() and not library.exists()
    print(result.stdout.decode("utf-8"), end="")
