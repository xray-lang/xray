#!/usr/bin/env python3
"""Programs that talk to this process over sockets, on both backends.

    run_peers.py --binary build/xray --output build/peers [--identity DRIVER] [CHECK...]

The programs are in `programs`. Those with the name of a library module are a part
of that module, so that they reach the operations that it keeps to itself. Each check
starts one program and plays the other end of its connections. A product with TLS
also needs the driver that writes the certificates (`--identity`). CHECK selects
the checks whose names contain it.
"""

from __future__ import annotations

import argparse
import os
import shutil
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from peer import ROOT, Checks, Run, partial, proc, same  # noqa: E402

import cluster_node  # noqa: E402
import http1  # noqa: E402
import http2  # noqa: E402
import sockets  # noqa: E402
import tls  # noqa: E402
import websocket  # noqa: E402
from xraytest.artifacts import attempt_folder, run_attempt  # noqa: E402
from xraytest.products import BACKENDS, build_products, run_checks  # noqa: E402

LIBRARY = ("net", "http", "http2")
PLAIN = Checks([*sockets.CHECKS, *http1.CHECKS, *http2.CHECKS, *websocket.CHECKS, *cluster_node.CHECKS])
SECURE = Checks([*tls.CHECKS, *http2.TLS_CHECKS])


def capability(run: Run, secure: bool) -> None:
    """A product verifies its peers or has no TLS, and refuses what it cannot do."""
    same(run("capability"), "true\nInvalid\n" if secure else "false\n6 0 false\nTls\nTls\n")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--identity", type=Path, help="the driver that writes the certificates")
    parser.add_argument("checks", nargs="*", metavar="CHECK")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    folder = attempt_folder("peers-", args.output).resolve()
    checks = list(PLAIN)
    if args.identity:
        made = proc.run([args.identity.resolve(), "--make-identity"], cwd=folder, timeout=30)
        assert made.ok, made
        checks += SECURE

    # One copy of the library holds every program that is a part of a module.
    library = folder / "stdlib"
    shutil.copytree(ROOT / "stdlib", library)
    programs = {}
    for name in sorted({check.program for check in checks}):
        source = HERE / "programs" / f"{name}.xr"
        if name in LIBRARY:
            module = library / name / f"{name}.xr"
            module.write_bytes(module.read_bytes() + b"\n" + source.read_bytes())
            source = folder / f"{name}.xr"
            source.write_bytes(f"import {{ probe }} from {name}\nprobe()\n".encode())
        programs[name] = source
    environment = dict(os.environ, XRAY_STDLIB_PATH=str(library), NO_COLOR="1", SSL_CERT_FILE=str(folder / "ca.pem"))
    products = build_products(args.binary.resolve(), programs, folder, environment)

    def on(program: str, backend: str) -> Run:
        product = products[program][backend]
        return Run(backend, product.command, product.environment, folder)

    work = [(f"{check.name} on {backend}", partial(check, on(check.program, backend)))
            for check in checks for backend in BACKENDS]
    work += [(f"net: capability on {backend}", partial(capability, on("net", backend), bool(args.identity)))
             for backend in BACKENDS]
    return run_checks(work, args.checks)


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
