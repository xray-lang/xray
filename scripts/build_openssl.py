#!/usr/bin/env python3
"""Build the static OpenSSL that the published packages for macOS and Linux contain.

    python3 scripts/build_openssl.py FOLDER

FOLDER then serves as OPENSSL_ROOT_DIR. The archives of most distributions need
further libraries; these need nothing beyond the C library. The package for
Windows takes the same version from vcpkg. Every package must be published again
when a version of OpenSSL repairs a defect that reaches its TLS.
"""

from __future__ import annotations

import argparse
import hashlib
import io
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
from pathlib import Path

VERSION = "3.5.10"
SHA256 = "809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03"
SOURCE = f"https://github.com/openssl/openssl/releases/download/openssl-{VERSION}/openssl-{VERSION}.tar.gz"
# A product is one file, so nothing may be loaded at run time. Xray never uses
# the jobs of OpenSSL, which switch stacks by themselves.
OPTIONS = ("no-shared", "no-module", "no-async", "no-apps", "no-tests", "no-docs")
# The archives contain these paths, and so does every product. They must not name
# a folder of the machine that builds, which somebody else may own elsewhere.
PLACES = ("--prefix=/usr/local", "--libdir=lib", "--openssldir=/etc/ssl")


def source() -> bytes:
    with urllib.request.urlopen(SOURCE, timeout=300) as response:
        archive = response.read()
    found = hashlib.sha256(archive).hexdigest()
    if found != SHA256:
        raise SystemExit(f"{SOURCE} has the digest {found}, not {SHA256}")
    return archive


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    parser.add_argument("folder", type=Path)
    folder = parser.parse_args().folder.resolve()
    with tempfile.TemporaryDirectory(prefix="xray-openssl-") as scratch:
        with tarfile.open(fileobj=io.BytesIO(source())) as archive:
            archive.extractall(scratch, filter="data")
        tree, stage = Path(scratch) / f"openssl-{VERSION}", Path(scratch) / "stage"
        for command in (["./Configure", *OPTIONS, *PLACES], ["make", f"-j{os.cpu_count() or 1}", "build_libs"],
                        ["make", "install_dev", f"DESTDIR={stage}"]):
            result = subprocess.run(command, cwd=tree, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            if result.returncode:
                sys.stdout.buffer.write(result.stdout[-20000:])
                raise SystemExit(f"{command} ended with {result.returncode}")
        shutil.copytree(stage / "usr/local/include", folder / "include", dirs_exist_ok=True)
        (folder / "lib").mkdir(exist_ok=True)
        for name in ("libssl.a", "libcrypto.a"):
            shutil.copy(stage / "usr/local/lib" / name, folder / "lib" / name)
        shutil.copy(tree / "LICENSE.txt", folder / "LICENSE.txt")
    print(f"OpenSSL {VERSION} in {folder}")


if __name__ == "__main__":
    main()
