#!/usr/bin/env python3
"""Check that a published archive works away from the checkout that made it.

    python3 scripts/check_package.py xray-linux-x64.tar.gz

The archive is unpacked into an empty folder, without the settings and the
stored preferences of this machine. Its compiler must build programs there, and
neither what it reports nor what it builds may name the checkout.
"""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

CHECKOUT = Path(__file__).resolve().parents[1]
SAMPLES = CHECKOUT / "tests/diff/cases/native/values"
# The first program needs the scheduler, the second the clocks of the system.
PROGRAMS = {"runtime_time": "7", "system_time_queries": "true"}
SUFFIX = ".exe" if os.name == "nt" else ""


def names_checkout(content: bytes) -> bool:
    content = content.lower()
    return any(path.encode().lower() in content for path in (str(CHECKOUT), CHECKOUT.as_posix()))


def main() -> None:
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    archive = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory(prefix="xray-package-") as name:
        folder = Path(name).resolve()
        if folder.is_relative_to(CHECKOUT):
            raise SystemExit(f"{folder} is inside the checkout")
        filtered = {} if archive.suffix == ".zip" else {"filter": "data"}
        shutil.unpack_archive(archive, folder / "package", **filtered)
        xray = folder / "package/bin" / f"xray{SUFFIX}"
        environment = {key: value for key, value in os.environ.items() if not key.upper().startswith("XRAY_")}
        for variable in ("LOCALAPPDATA", "XDG_CONFIG_HOME", "XDG_CACHE_HOME"):
            environment[variable] = str(folder / variable)

        def run(*command) -> str:
            result = subprocess.run([str(part) for part in command], cwd=folder, env=environment, timeout=300,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            output = result.stdout.decode("utf-8", "backslashreplace")
            print(f"$ {' '.join(str(part) for part in command)}\n{output}", end="", flush=True)
            if result.returncode:
                raise SystemExit(f"ended with {result.returncode}")
            if names_checkout(result.stdout):
                raise SystemExit(f"the output names {CHECKOUT}")
            return output

        run(xray, "--version")
        run(xray, "toolchain", "probe")
        for program, expected in PROGRAMS.items():
            source, product = folder / f"{program}.xr", folder / f"{program}{SUFFIX}"
            shutil.copyfile(SAMPLES / source.name, source)
            run(xray, "build", "-v", source.name, "-o", product.name)
            for output in (run(product), run(xray, "run", source.name)):
                if output.split() != [expected]:
                    raise SystemExit(f"{program} printed {output!r}, not {expected}")
            if names_checkout(product.read_bytes()):
                raise SystemExit(f"{product.name} names {CHECKOUT}")
    print(f"{archive.name} works outside the checkout")


if __name__ == "__main__":
    main()
