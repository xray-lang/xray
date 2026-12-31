"""A program may use a package only as its project's lock file states it.

The package lies in the cache of the home folder. The lock entry holds the
checksum of its archive; without a matching entry the import is refused.
"""

from __future__ import annotations

import argparse
import hashlib
import io
import os
import subprocess
import tarfile
import tempfile
from pathlib import Path

PACKAGE = 'export fn answer() -> i64 { return 42 }\n'
CONSUMER = 'import { answer } from "acme/dep"\nprint(answer())\n'
REFUSED = "main.xr:1:1: error: package 'acme/dep' has no valid entry in the lock file, or its files differ from that entry"


def write(path: Path, text: str) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8", newline="\n")
    return path


def install(home: Path) -> str:
    """Put the package into the cache and return the checksum of its archive."""
    archive = home / ".xray/cache/acme-dep-1.2.3.tar.gz"
    archive.parent.mkdir(parents=True)
    with tarfile.open(archive, "w:gz") as package:
        member = tarfile.TarInfo("src/main.xr")
        member.size = len(PACKAGE)
        package.addfile(member, io.BytesIO(PACKAGE.encode()))
    write(home / ".xray/packages/acme/dep/1.2.3/src/main.xr", PACKAGE)
    return hashlib.sha256(archive.read_bytes()).hexdigest()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--xray", type=Path, required=True)
    xray = str(parser.parse_args().xray.resolve(strict=True))
    with tempfile.TemporaryDirectory(prefix="xray-package-lock-") as folder:
        work = Path(folder)
        home = work / "home"
        environment = dict(os.environ, HOME=str(home), USERPROFILE=str(home), NO_COLOR="1")

        def expect(name: str, manifest: str, checksum: str | None, text: str, output: str, error: str) -> None:
            write(work / name / "xray.toml", manifest)
            if checksum:
                write(work / name / "xray.lock", f'[package.acme/dep]\nversion = "1.2.3"\n'
                                                 f'checksum = "sha256:{checksum}"\ndependencies = []\n')
            source = write(work / name / "main.xr", text)
            for command in ("check", "run"):
                result = subprocess.run([xray, command, str(source)], cwd=source.parent, env=environment,
                                        capture_output=True, timeout=60)
                stated = output if command == "run" else ""
                assert result.stdout.decode("utf-8") == stated, (name, command, result)
                assert result.returncode == bool(error), (name, command, result)
                errors = result.stderr.decode("utf-8")
                assert error in errors if error else not errors, (name, command, result)

        checksum = install(home)
        project = '[project]\nname = "consumer"\nmain = "main.xr"\n'
        expect("locked", project, checksum, CONSUMER, "42\n", "")
        expect("locked-package", '[package]\nname = "acme/app"\nversion = "1.0.0"\nmain = "main.xr"\n', checksum,
               CONSUMER, "42\n", "")
        expect("without-lock", project, None, CONSUMER, "", REFUSED)
        expect("other-checksum", project, "0" * 64, CONSUMER, "", REFUSED)
        expect("name-of-two-parts", '[project]\nname = "acme/app"\nmain = "main.xr"\n', None, "print(1)\n", "",
               "manifest name is not an exact project or owner/package coordinate\n")


if __name__ == "__main__":
    main()
