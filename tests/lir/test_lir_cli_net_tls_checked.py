"""Verify Checked TLS provenance and the qualified provider on both product paths."""
import os
from pathlib import Path
import shutil
import socket
import ssl
import sys
from tempfile import TemporaryDirectory
from threading import Thread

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


PRODUCT = """import time
import runtime

fn wireOffer() -> Array<u8> {
    var wire = Array<u8>()
    wire.push(2 as u8)
    wire.push(104 as u8)
    wire.push(50 as u8)
    return wire
}

export fn exercise(port: i64, hostname: string, timeout: i64) -> i64 {
    const storage = __connectFd("127.0.0.1", port, time.monotonic() + 5000)
    const deadline = time.monotonic() + timeout
    print(__connLastCode(storage))
    const conn = NetConn(storage)
    const wire = wireOffer()
    const code = __tlsHandshake(conn, hostname, deadline, wire)
    print(len(hostname))
    print(len(wire))
    print(runtime.finalizerCount())
    __closeConn(conn)
    print(runtime.finalizerCount())
    return code
}

fn waitHandshake(port: i64, ready: Atomic<i64>) -> i64 {
    const storage = __connectFd("127.0.0.1", port, time.monotonic() + 5000)
    print(__connLastCode(storage))
    const conn = NetConn(storage)
    ready.store(1)
    const outcome = __tlsHandshake(conn, "tls.xray.test", time.monotonic() + 5000, wireOffer())
    print(99)
    return outcome
}

export fn cancel(port: i64, controlPort: i64) {
    const ready = Atomic<i64>(0)
    var task = go waitHandshake(port, ready)
    const deadline = time.monotonic() + 4000
    while (ready.load() == 0 && time.monotonic() < deadline) { time.sleep(1) }
    assert(ready.load() == 1)
    var signalled = false
    while (!signalled && time.monotonic() < deadline) {
        const socket = __connectFd("127.0.0.1", controlPort, time.monotonic() + 500)
        signalled = __connLastCode(socket) == 0
        __closeConn(NetConn(socket))
        if (!signalled) { time.sleep(1) }
    }
    assert(signalled)
    task.cancel()
    print(task.awaitResult().ordinal)
    print(runtime.finalizerCount())
}
"""


def run_tls_peer(xray, source, output, workspace, env, context, mode, native):
    observations = []
    with socket.socket() as listener, socket.socket() as control:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(8)
        port = listener.getsockname()[1]
        hostname = "bad.xray.test" if mode == "name" else "tls.xray.test"
        if mode == "cancel":
            control.bind(("127.0.0.1", 0))
            exercise = f"net.cancel({port}, {control.getsockname()[1]})"
        else:
            exercise = f'print(net.exercise({port}, "{hostname}", {500 if mode == "deadline" else 5000}))'
        source.write_text(f"import net\n{exercise}\n", encoding="utf-8", newline="\n")
        if native:
            run_product([xray, "build", source, "-o", output], workspace, env)
            with output.open("rb") as binary:
                assert binary.read(4) == b"\xcf\xfa\xed\xfe"

        def serve():
            try:
                peer, _ = listener.accept()
                with peer:
                    peer.settimeout(6)
                    if mode in ("deadline", "cancel"):
                        # No server bytes are sent. The client owns the absolute deadline or cancellation.
                        received = peer.recv(8192)
                        hello = received[:1] == b"\x16"
                        observations.append(hello)
                        if hello and mode == "cancel":
                            # The program can connect here only after the peer sees ClientHello.
                            control.listen()
                        while peer.recv(8192):
                            pass
                        observations.append("eof")
                    else:
                        with context.wrap_socket(peer, server_side=True) as encrypted:
                            observations.append(encrypted.selected_alpn_protocol())
            except ssl.SSLError as error:
                observations.append(error.reason)
            except OSError as error:
                observations.append(error)

        peer = Thread(target=serve)
        peer.start()
        command = [output] if native else [xray, "run", source]
        try:
            result = run_product(command, workspace, env)
        finally:
            peer.join(timeout=9)
        expected_peer = {
            "verified": ["h2"],
            "name": ["SSLV3_ALERT_BAD_CERTIFICATE"],
            "trust": ["TLSV1_ALERT_UNKNOWN_CA"],
            "deadline": [True, "eof"],
            "cancel": [True, "eof"],
        }
        expected_output = {
            "verified": b"0\n13\n3\n1\n0\n0\n",
            "name": b"0\n13\n3\n0\n0\n6\n",
            "trust": b"0\n13\n3\n0\n0\n6\n",
            "deadline": b"0\n13\n3\n0\n0\n1\n",
            "cancel": b"0\n3\n0\n",
        }
        assert not peer.is_alive() and observations == expected_peer[mode], (mode, observations, result)
        assert not result.stderr and result.stdout == expected_output[mode], (mode, result)
        return result.stdout


def verify_tls_products(xray, identity, module, source, workspace, env):
    run_product([identity, "--make-identity"], workspace, env)
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.load_cert_chain(workspace / "server.pem", workspace / "key.pem")
    context.set_alpn_protocols(["h2"])
    module.write_text(PRODUCT + MODULE, encoding="utf-8", newline="\n")
    cases = [(mode, "1") for mode in ("verified", "name", "trust", "deadline", "cancel")]
    cases.extend([("verified", "4"), ("cancel", "4")])
    for mode, workers in cases:
        ca = "other.pem" if mode == "trust" else "ca.pem"
        provider = dict(env, SSL_CERT_FILE=str(workspace / ca), XRAY_WORKERS=workers)
        output = workspace / "tls-peer"
        register = run_tls_peer(xray, source, output, workspace, provider, context, mode, native=False)
        native = run_tls_peer(xray, source, output, workspace, provider, context, mode, native=True)
        assert register == native, mode


def require_refusal(command, workspace, env, message):
    result = proc.run(command, cwd=workspace, env=env, timeout=30)
    assert not result.timed_out and result.returncode != 0 and not result.stdout, result
    assert message in result.stderr, result
    return result.stderr


def main():
    checked, xray, root = (Path(arg).resolve() for arg in sys.argv[1:4])
    identity = Path(sys.argv[4]).resolve() if len(sys.argv) == 5 else None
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
        if identity is None:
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
        if identity is not None:
            verify_tls_products(xray, identity, module, source, workspace, env)


if __name__ == "__main__":
    main()
