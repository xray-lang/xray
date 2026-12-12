"""Exercise the shipped TCP half-close with an independent loopback peer."""
import os
from pathlib import Path
import shutil
import socket
import sys
from tempfile import TemporaryDirectory
from threading import Thread

from test_lir_cli_net_connect import run_product
from test_lir_cli_net_tcp_read import confirm_binary, refuse
from test_lir_cli_net_tcp_write import shipped_write


MODULE = """import time

export final class NetConn {
    private const _storage: __NetConnStorage
    init(storage: __NetConnStorage) { this._storage = storage }
}

export fn exchange(port: i64) {
    const deadline = time.monotonic() + 5000
    const conn = NetConn(__connectFd("127.0.0.1", port, deadline))
    const alias = conn
    print(writeBytes(conn, Array<u8>([110, 97, 116, 105, 118, 101])))
    print(__shutdownDirection(conn, 17))
    print(shutdownWrite(alias))
    print(__connIoCode(conn))
    print(writeBytes(conn, Array<u8>([32])))
    var bytes = Array<u8>()
    var chunk = __streamReadOwned(conn, 4, deadline)
    while (chunk != null) {
        for (byte in chunk!) { bytes.push(byte) }
        chunk = __streamReadOwned(conn, 4, deadline)
    }
    print(len(bytes))
    for (byte in bytes) { print(byte) }
    print(__connIoCode(conn))
    __closeConn(conn)
    print(shutdownWrite(alias))
    print(__connIoCode(alias))
}
"""


def shipped_shutdown(root):
    source = (root / "stdlib/net/net.xr").read_text(encoding="utf-8")
    constants = "\n".join(line for line in source.splitlines() if line.startswith("const _DIRECTION_"))
    start, end = source.index("export fn shutdownRead("), source.index("export fn close(")
    return constants + "\n\n" + source[start:end]


def drive(xray, workspace, env, native):
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(8)
        source = workspace / "main.xr"
        source.write_text(f"import net\nnet.exchange({listener.getsockname()[1]})\n", encoding="utf-8", newline="\n")
        output = workspace / ("shutdown.exe" if os.name == "nt" else "shutdown")
        if native:
            run_product([xray, "build", source, "-o", output], workspace, env)
            confirm_binary(output)
        observations = []

        def serve():
            try:
                peer, _ = listener.accept()
                with peer:
                    peer.settimeout(6)
                    received = bytearray()
                    while chunk := peer.recv(4096):
                        received.extend(chunk)
                    observations.append(bytes(received))
                    peer.sendall(bytes([255, 128, 0, 65, 66, 0]))
            except OSError as error:
                observations.append(error)

        thread = Thread(target=serve)
        thread.start()
        try:
            result = run_product([output] if native else [xray, "run", source], workspace, env)
        finally:
            thread.join(timeout=9)
    assert not thread.is_alive() and observations == [b"native"], observations
    assert result.stderr == b"" and result.stdout == b"6\nfalse\ntrue\n0\n-1\n6\n255\n128\n0\n65\n66\n0\n0\nfalse\n2\n", result
    return result.stdout


def main():
    xray, root = (Path(arg).resolve() for arg in sys.argv[1:])
    with TemporaryDirectory(prefix="xray-net-tcp-shutdown-") as temp:
        workspace = Path(temp).resolve()
        stdlib = workspace / "stdlib"
        shutil.copytree(root / "stdlib", stdlib)
        (stdlib / "net/net.xr").write_text(MODULE + shipped_shutdown(root) + shipped_write(root),
                                          encoding="utf-8", newline="\n")
        env = dict(os.environ, XRAY_STDLIB_PATH=str(stdlib), NO_COLOR="1", XRAY_WORKERS="1")
        register = drive(xray, workspace, env, native=False)
        native = drive(xray, workspace, env, native=True)
        assert register == native
        print(f"TCP EOF then same-connection reply register/native: {register!r}", flush=True)
        source = workspace / "main.xr"
        source.write_text("import net\nnet.__shutdownDirection(null, 1)\n", encoding="utf-8", newline="\n")
        refuse(xray, source, workspace, env, b"import requires an exported declaration")


if __name__ == "__main__":
    main()
