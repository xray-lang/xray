#!/usr/bin/env python3
"""Check that an unpacked package compiles programs that speak TLS by themselves.

    python3 scripts/check_package_tls.py dist/bin/xray [HOST]

The program runs in an empty folder and trusts what the system trusts. It must
verify a public server, refuse the same server under another name, and need no
OpenSSL of the machine.
"""

from __future__ import annotations

import os
import subprocess
import sys
import tempfile
from pathlib import Path

PROGRAM = """import net

fn verified(name: string) throws(net.NetError) -> bool {
    const connection = net.dial("HOST", 443)
    defer { net.close(connection) }
    try {
        net.upgradeTLS(connection, name)
        return true
    } catch (error: net.NetError) {
        return false
    }
}

print(net.hasTLS())
print(try! verified("HOST"))
print(try! verified("other.example"))
"""
LISTING = {"darwin": ("otool", "-L"), "linux": ("ldd",), "win32": ("dumpbin", "/nologo", "/dependents")}


def main() -> None:
    xray = Path(sys.argv[1]).resolve()
    host = sys.argv[2] if len(sys.argv) > 2 else "github.com"
    hidden = ("XRAY_INCLUDE", "XRAY_LIB", "XRAY_STDLIB_PATH", "SSL_CERT_FILE", "SSL_CERT_DIR")
    environment = {name: value for name, value in os.environ.items() if name not in hidden}
    with tempfile.TemporaryDirectory(prefix="xray-package-") as folder:
        Path(folder, "tls.xr").write_text(PROGRAM.replace("HOST", host), encoding="utf-8")
        product = Path(folder, "tls.exe" if os.name == "nt" else "tls")

        def run(*command) -> str:
            result = subprocess.run([str(part) for part in command], cwd=folder, env=environment, timeout=300,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            output = result.stdout.decode("utf-8", "backslashreplace")
            if result.returncode:
                raise SystemExit(f"{command} ended with {result.returncode}\n{output}")
            return output

        run(xray, "build", "tls.xr", "-o", product)
        for name, output in (("native", run(product)), ("vm", run(xray, "run", "tls.xr"))):
            if output.split() != ["true", "true", "false"]:
                raise SystemExit(f"{name}: hasTLS, {host}, {host} under another name: {output.split()}")
        for file in (xray, product):
            libraries = run(*LISTING[sys.platform], file)
            if "libssl" in libraries or "libcrypto" in libraries:
                raise SystemExit(f"{file.name} needs the OpenSSL of the machine:\n{libraries}")
    print("the package has its own TLS")


if __name__ == "__main__":
    main()
