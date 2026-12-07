"""Verify Checked TLS provenance and refuse execution until the provider is linked."""
import os
from pathlib import Path
import shutil
import sys
from tempfile import TemporaryDirectory

from test_lir_cli_net_connect import proc, run_product


MODULE = """export final class NetConn {
    private const _storage: __NetConnStorage
    init(storage: __NetConnStorage) { this._storage = storage }
}
export fn handshake(conn: NetConn, hostname: string, wire: Array<u8>) -> i64 {
    return __tlsHandshake(conn, hostname, 0, wire)
}
export fn connect(port: i64) -> NetConn {
    return NetConn(__connectFd("127.0.0.1", port, 0))
}
"""
INPUT = """import net
const conn = net.connect(1)
print(net.handshake(conn, "localhost", Array<u8>()))
"""


def require_refusal(command, workspace, env, message):
    result = proc.run(command, cwd=workspace, env=env, timeout=30)
    assert not result.timed_out and result.returncode != 0 and not result.stdout, result
    assert message in result.stderr, result
    return result.stderr


def main():
    checked, xray, root = (Path(arg).resolve() for arg in sys.argv[1:])
    with TemporaryDirectory(prefix="xray-net-tls-checked-") as temp:
        workspace = Path(temp).resolve()
        stdlib = workspace / "stdlib"
        shutil.copytree(root / "stdlib", stdlib)
        module = stdlib / "net/net.xr"
        module.write_text(MODULE, encoding="utf-8", newline="\n")
        source = workspace / "main.xr"
        source.write_text(INPUT, encoding="utf-8", newline="\n")
        env = dict(os.environ, XRAY_STDLIB_PATH=str(stdlib), NO_COLOR="1")

        run_product([checked, workspace, source, stdlib], workspace, env)
        run_product([xray, "check", source], workspace, env)
        output = workspace / ("tls.exe" if os.name == "nt" else "tls")
        for command in ([xray, "run", source], [xray, "build", source, "-o", output]):
            require_refusal(command, workspace, env, b"TLS handshake provider linkage")
        assert not output.exists()

        cmd = [xray, "check", source]
        module.write_text(MODULE.replace("export fn handshake", "export nosuspend fn handshake"),
                          encoding="utf-8", newline="\n")
        message = require_refusal(cmd, workspace, env, b"declared no_suspend function may suspend")
        assert b"__tlsHandshake" in message, message

        module.write_text(MODULE.replace("wire: Array<u8>", "wire: Array<i64>"),
                          encoding="utf-8", newline="\n")
        source.write_text(INPUT.replace("Array<u8>()", "Array<i64>()"), encoding="utf-8", newline="\n")
        message = require_refusal(cmd, workspace, env, b"expression cannot satisfy its declared type")
        assert b"net.xr:6:" in message, message
        source.write_text(INPUT, encoding="utf-8", newline="\n")

        module.write_text(MODULE.replace("private const _storage", "private _storage"),
                          encoding="utf-8", newline="\n")
        require_refusal(cmd, workspace, env, b"net native declaration differs from its contract")

        module.write_text(MODULE, encoding="utf-8", newline="\n")
        source.write_text(INPUT.replace('net.handshake(conn, "localhost",',
                                   'net.__tlsHandshake(conn, "localhost", 0,'),
                          encoding="utf-8", newline="\n")
        require_refusal(cmd, workspace, env, b"import requires an exported declaration")


if __name__ == "__main__":
    main()
