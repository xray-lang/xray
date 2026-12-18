"""Verify Checked TLS provenance and the qualified provider on both product paths."""
import os
from pathlib import Path
import shutil
import socket
import ssl
import sys
from tempfile import TemporaryDirectory
from threading import Event, Thread

from test_lir_cli_net_connect import proc, run_product
from test_lir_cli_net_tcp_read import confirm_binary
from test_lir_cli_net_tcp_shutdown import shipped_shutdown
from test_lir_cli_net_tcp_write import shipped_write
from xraytest.lir_refusal import require_refusal as require_lowering
from xraytest.tls import alert_reason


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
fn clientPolicy(conn: NetConn, wire: Array<u8>) -> i64 {
    const context = __newTlsClientContext("ca.pem", "", "", true, wire)
    return __tlsClientHandshakeWithContext(context!, conn, "localhost", 1000)
}
fn serverPolicy(conn: NetConn, wire: Array<u8>) -> i64 {
    const context = __newTlsServerContext("server.pem", "key.pem", "ca.pem", true, wire)
    return __tlsServerHandshakeWithContext(context!, conn, 1000)
}
export fn readOwned(conn: NetConn) -> Array<u8>? {
    return __tlsReadOwned(conn, 4, 1000)
}
export fn readStream(conn: NetConn) -> Array<u8>? {
    return __streamReadOwned(conn, 4, 1000)
}
export fn writeTcp(conn: NetConn, data: Array<u8>) -> i64 {
    return __tcpWrite(conn, data)
}
export fn writeStream(conn: NetConn, data: Array<u8>) -> i64 {
    return __writeBytes(conn, data)
}
export nosuspend fn stopWrite(conn: NetConn) -> bool {
    return __shutdownDirection(conn, 1)
}
export fn ioCode(conn: NetConn) -> i64 {
    return __connIoCode(conn)
}
export final class NetListener {
    private const _storage: __NetListenerStorage
    init(storage: __NetListenerStorage) { this._storage = storage }
}
export fn listenerCode() -> i64 {
    const listener = NetListener(__listenFd(0, 8, true)!)
    const code = __listenerLastCode(listener)
    __closeListener(listener)
    return code
}
"""
INPUT = """import net
const conn = net.connect(1)
print(net.handshake(conn, "localhost", Array<u8>()))
print(net.ioCode(conn))
print(net.listenerCode())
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
    assert(!isTLS(conn))
    const wire = wireOffer()
    const code = __tlsHandshake(conn, hostname, deadline, wire)
    assert(isTLS(conn) == (code == 0))
    print(len(hostname))
    print(len(wire))
    print(runtime.finalizerCount())
    __closeConn(conn)
    assert(isTLS(conn) == (code == 0))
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

export fn ownedReads(port: i64) {
    const deadline = time.monotonic() + 5000
    const storage = __connectFd("127.0.0.1", port, deadline)
    const conn = NetConn(storage)
    assert(__tlsHandshake(conn, "tls.xray.test", deadline, wireOffer()) == 0)
    assert(readBytes(conn, 0) == null)
    assert(__connLastCode(storage) == 8)
    assert(isTLS(conn))
    assert(__setDeadlineDirection(conn, time.monotonic(), 0))
    assert(__tlsReadOwned(conn, 4, deadline) == null)
    print(__connLastCode(storage))
    assert(__setDeadlineDirection(conn, 0, 0))
    const first = __tlsReadOwned(conn, 4, 0)!
    const second = __tlsReadOwned(conn, 4, 0)!
    var edited = first
    edited[0] = 19 as u8
    print(len(first))
    print(first[0])
    print(first[1])
    print(first[2])
    print(first[3])
    print(edited[0])
    print(len(second))
    print(second[0])
    print(second[1])
    print(__tlsReadOwned(conn, 4, 0) == null)
    print(__connLastCode(storage))
    __closeConn(conn)
    assert(__tlsReadOwned(conn, 4, 0) == null)
    print(__connLastCode(storage))
    print(runtime.finalizerCount())
}

fn readFailure(port: i64, encrypted: i64, timeout: i64) -> i64 {
    const deadline = time.monotonic() + 5000
    const storage = __connectFd("127.0.0.1", port, deadline)
    const conn = NetConn(storage)
    if (encrypted != 0) { assert(__tlsHandshake(conn, "tls.xray.test", deadline, wireOffer()) == 0) }
    assert(__setDeadlineDirection(conn, deadline, 0))
    const bytes = __tlsReadOwned(conn, 4, time.monotonic() + timeout)
    assert(bytes == null)
    print(__connLastCode(storage))
    assert(__tlsReadOwned(conn, 4, 0) == null)
    print(__connLastCode(storage))
    return 0
}

export fn failRead(port: i64, encrypted: i64, timeout: i64) {
    var task = go readFailure(port, encrypted, timeout)
    print(task.awaitResult().ordinal)
    print(runtime.finalizerCount())
}

fn waitRead(port: i64, ready: Atomic<i64>) -> i64 {
    const deadline = time.monotonic() + 5000
    const storage = __connectFd("127.0.0.1", port, deadline)
    const conn = NetConn(storage)
    assert(__tlsHandshake(conn, "tls.xray.test", deadline, wireOffer()) == 0)
    const first = __tlsReadOwned(conn, 1, deadline)!
    print(first[0])
    ready.store(1)
    const bytes = __tlsReadOwned(conn, 4, deadline)
    print(99)
    return bytes == null ? 0 : 1
}

export fn cancelRead(port: i64) {
    const ready = Atomic<i64>(0)
    var task = go waitRead(port, ready)
    const deadline = time.monotonic() + 4000
    while (ready.load() == 0 && time.monotonic() < deadline) { time.sleep(1) }
    assert(ready.load() == 1)
    time.sleep(20)
    task.cancel()
    print(task.awaitResult().ordinal)
    print(runtime.finalizerCount())
}
"""


PRODUCT_WRITE = """
export fn exerciseWrite(port: i64, timeout: i64) {
    const deadline = time.monotonic() + 5000
    const conn = NetConn(__connectFd("127.0.0.1", port, deadline))
    assert(__tlsHandshake(conn, "tls.xray.test", deadline, wireOffer()) == 0)
    assert(isTLS(conn))
    const bytes = Array<u8>(16 * 1024 * 1024, 165 as u8)
    assert(__setDeadlineDirection(conn, time.monotonic(), 0))
    if (timeout != 0) { assert(__setDeadlineDirection(conn, time.monotonic() + timeout, 1)) }
    print(writeBytes(conn, bytes))
    print(__connIoCode(conn))
    __closeConn(conn)
    assert(isTLS(conn))
    print(writeBytes(conn, bytes))
    print(__connIoCode(conn))
}

fn waitWrite(port: i64, started: Atomic<i64>) -> i64 {
    const deadline = time.monotonic() + 5000
    const conn = NetConn(__connectFd("127.0.0.1", port, deadline))
    assert(__tlsHandshake(conn, "tls.xray.test", deadline, wireOffer()) == 0)
    const bytes = Array<u8>(16 * 1024 * 1024, 165 as u8)
    assert(writeBytes(conn, Array<u8>([165])) == 1)
    started.store(1)
    return writeBytes(conn, bytes)
}

export fn cancelWrite(port: i64) {
    const started = Atomic<i64>(0)
    var task = go waitWrite(port, started)
    const deadline = time.monotonic() + 4000
    while (started.load() == 0 && time.monotonic() < deadline) { time.sleep(1) }
    assert(started.load() == 1)
    time.sleep(30)
    task.cancel()
    print(task.awaitResult().ordinal)
    print(runtime.finalizerCount())
}

export fn encryptedShutdown(port: i64) {
    const deadline = time.monotonic() + 5000
    const conn = NetConn(__connectFd("127.0.0.1", port, deadline))
    assert(__tlsHandshake(conn, "tls.xray.test", deadline, wireOffer()) == 0)
    print(shutdownWrite(conn))
    print(__connIoCode(conn))
    print(isTLS(conn))
    print(writeBytes(conn, Array<u8>([255, 128, 0, 65])))
    print(__connIoCode(conn))
    __closeConn(conn)
}
"""

PROTOCOL_PLAIN = """
export fn plainProtocol(port: i64) {
    const conn = NetConn(__connectFd("127.0.0.1", port, time.monotonic() + 5000))
    assert(__connIoCode(conn) == 0)
    print(negotiatedProtocol(conn) == null)
    assert(__connIoCode(conn) == 0)
    __closeConn(conn)
    print(negotiatedProtocol(conn) == null)
    assert(__connIoCode(conn) == 2)
}
"""

PROTOCOL_TLS = """
export fn secureProtocol(port: i64) {
    const deadline = time.monotonic() + 5000
    const conn = NetConn(__connectFd("127.0.0.1", port, deadline))
    assert(negotiatedProtocol(conn) == null)
    const wire = wireOffer()
    assert(__tlsHandshake(conn, "tls.xray.test", deadline, wire) == 0)
    const selected = negotiatedProtocol(conn)
    assert(__connIoCode(conn) == 0)
    assert(__writeBytes(conn, Array<u8>(1, 33 as u8)) == 1)
    assert(__streamReadOwned(conn, 1, deadline)![0] == 63 as u8)
    __closeConn(conn)
    if (selected != null) { print(selected!) } else { print("none") }
    print(negotiatedProtocol(conn) == null)
    assert(__connIoCode(conn) == 2)
}
"""


def shipped_protocol(root):
    shipped = (root / "stdlib/net/net.xr").read_text(encoding="utf-8")
    start = shipped.index("export fn negotiatedProtocol(")
    return shipped[start:shipped.index("\n}", start) + 2] + "\n"


def run_tls_peer(xray, source, output, workspace, env, context, mode, native):
    observations = []
    write = mode in ("write-complete", "write-timeout", "write-cancel")
    settled = Event()
    written = bytearray()
    with socket.socket() as listener, socket.socket() as control:
        if write:
            listener.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 65536)
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(8)
        port = listener.getsockname()[1]
        hostname = "bad.xray.test" if mode == "name" else "tls.xray.test"
        if mode == "cancel":
            control.bind(("127.0.0.1", 0))
            exercise = f"net.cancel({port}, {control.getsockname()[1]})"
        elif mode == "owned-read":
            exercise = f"net.ownedReads({port})"
        elif mode == "read-cancel":
            exercise = f"net.cancelRead({port})"
        elif mode in ("read-timeout", "read-truncated", "read-plain"):
            encrypted = 0 if mode == "read-plain" else 1
            timeout = 500 if mode == "read-timeout" else 5000
            exercise = f"net.failRead({port}, {encrypted}, {timeout})"
        elif mode == "write-cancel":
            exercise = f"net.cancelWrite({port})"
        elif mode == "shutdown-encrypted":
            exercise = f"net.encryptedShutdown({port})"
        elif mode in ("alpn-selected", "alpn-none"):
            exercise = f"net.secureProtocol({port})"
        elif mode == "alpn-plain":
            exercise = f"net.plainProtocol({port})"
        elif write:
            exercise = f"net.exerciseWrite({port}, {800 if mode == 'write-timeout' else 0})"
        else:
            exercise = f'print(net.exercise({port}, "{hostname}", {500 if mode == "deadline" else 5000}))'
        source.write_text(f"import net\n{exercise}\n", encoding="utf-8", newline="\n")
        if native:
            run_product([xray, "build", source, "-o", output], workspace, env)
            confirm_binary(output)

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
                    elif mode in ("read-plain", "alpn-plain"):
                        observations.append(peer.recv(1))
                    else:
                        with context.wrap_socket(peer, server_side=True, suppress_ragged_eofs=False) as encrypted:
                            observations.append(encrypted.selected_alpn_protocol())
                            if mode in ("alpn-selected", "alpn-none"):
                                assert encrypted.recv(1) == b"!"
                                encrypted.sendall(b"?")
                            elif mode == "owned-read":
                                encrypted.sendall(bytes([255, 128, 0, 65, 66, 0]))
                                try:
                                    with encrypted.unwrap():
                                        observations.append("close alerts exchanged")
                                except (ssl.SSLEOFError, ConnectionError):
                                    observations.append("transport retired")
                            elif mode == "read-truncated":
                                with socket.socket(fileno=encrypted.detach()) as raw:
                                    raw.settimeout(6)
                                    raw.shutdown(socket.SHUT_WR)
                                    while raw.recv(8192):
                                        pass
                                    observations.append("tcp eof")
                            elif mode in ("read-timeout", "read-cancel"):
                                if mode == "read-cancel":
                                    encrypted.sendall(b"\x5a")
                                try:
                                    encrypted.recv(1)
                                except (ssl.SSLEOFError, ConnectionError):
                                    observations.append("transport retired")
                            elif write:
                                if mode == "write-cancel":
                                    first = encrypted.recv(1)
                                    assert first == bytes([165])
                                    written.extend(first)
                                if mode in ("write-timeout", "write-cancel"):
                                    assert settled.wait(8)
                                try:
                                    while chunk := encrypted.recv(65536):
                                        written.extend(chunk)
                                except (ssl.SSLEOFError, ConnectionResetError):
                                    pass
                            elif mode == "shutdown-encrypted":
                                reply = bytearray()
                                while len(reply) < 4 and (chunk := encrypted.recv(4 - len(reply))):
                                    reply.extend(chunk)
                                observations.append(bytes(reply))
            except ssl.SSLError as error:
                observations.append(alert_reason(error))
            except OSError as error:
                observations.append(error)
            except AssertionError as error:
                observations.append(error)

        peer = Thread(target=serve)
        peer.start()
        command = [output] if native else [xray, "run", source]
        try:
            result = run_product(command, workspace, env)
        finally:
            settled.set()
            peer.join(timeout=9)
        if write:
            assert not peer.is_alive() and observations == ["h2"] and not result.stderr, (mode, observations, result)
            length = 16 * 1024 * 1024
            if mode == "write-cancel":
                assert result.stdout == b"3\n0\n", result
                assert 1 < len(written) < length and written.count(165) == len(written), len(written)
                print(f"public write-cancel {'native' if native else 'register'}: {len(written)} peer bytes", flush=True)
                return result.stdout
            count, code, closed_write, closed_code = map(int, result.stdout.splitlines())
            if mode == "write-timeout":
                assert 0 < count < length and code == 1, result
            else:
                assert count == length and code == 0, result
            assert closed_write == -1 and closed_code == 2, result
            assert count == len(written) and written.count(165) == count, (mode, count, len(written))
            print(f"public {mode} {'native' if native else 'register'}: {result.stdout!r}", flush=True)
            return result.stdout if mode == "write-complete" else (code, closed_write, closed_code)
        expected_peer = {
            "verified": ["h2"],
            "name": ["TLS_ALERT_BAD_CERTIFICATE"],
            "trust": ["TLS_ALERT_UNKNOWN_CA"],
            "deadline": [True, "eof"],
            "cancel": [True, "eof"],
            "owned-read": ["h2", "transport retired"],
            "read-timeout": ["h2", "transport retired"],
            "read-truncated": ["h2", "tcp eof"],
            "read-cancel": ["h2", "transport retired"],
            "read-plain": [b""],
            "shutdown-encrypted": ["h2", bytes([255, 128, 0, 65])],
            "alpn-selected": ["h2"],
            "alpn-none": [None],
            "alpn-plain": [b""],
        }
        expected_output = {
            "verified": b"0\n13\n3\n1\n0\n0\n",
            "name": b"0\n13\n3\n0\n0\n6\n",
            "trust": b"0\n13\n3\n0\n0\n6\n",
            "deadline": b"0\n13\n3\n0\n0\n1\n",
            "cancel": b"0\n3\n0\n",
            "owned-read": b"1\n4\n255\n128\n0\n65\n19\n2\n66\n0\ntrue\n0\n2\n0\n",
            "read-timeout": b"1\n2\n0\n0\n",
            "read-truncated": b"6\n2\n0\n0\n",
            "read-cancel": b"90\n3\n0\n",
            "read-plain": b"2\n0\n",
            "shutdown-encrypted": b"false\n6\ntrue\n4\n0\n",
            "alpn-selected": b"h2\ntrue\n",
            "alpn-none": b"none\ntrue\n",
            "alpn-plain": b"true\ntrue\n",
        }
        assert not peer.is_alive() and observations == expected_peer[mode], (mode, observations, result)
        assert not result.stderr and result.stdout == expected_output[mode], (mode, result)
        return result.stdout


def verify_tls_products(xray, identity, root, module, source, workspace, env):
    run_product([identity, "--make-identity"], workspace, env)
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    # These single-use peers do not resume sessions. Avoid a ticket write racing
    # the client closing immediately after its verified handshake.
    context.num_tickets = 0
    context.load_cert_chain(workspace / "server.pem", workspace / "key.pem")
    context.set_alpn_protocols(["h2"])
    shipped = (root / "stdlib/net/net.xr").read_text(encoding="utf-8")
    wrapper = next(line for line in shipped.splitlines() if line.startswith("export fn isTLS("))
    read = shipped[shipped.index("export fn readBytes("):shipped.index("// Drains the whole buffer")]
    module.write_text(PRODUCT + MODULE + wrapper + "\n" + read + shipped_protocol(root) + PROTOCOL_TLS,
                      encoding="utf-8", newline="\n")
    output = workspace / ("alpn.exe" if os.name == "nt" else "alpn")
    for mode, offer in (("alpn-selected", ["http/1.1", "h2"]), ("alpn-none", ["http/1.1"])):
        context.set_alpn_protocols(offer)
        provider = dict(env, SSL_CERT_FILE=str(workspace / "ca.pem"), XRAY_WORKERS="4")
        register = run_tls_peer(xray, source, output, workspace, provider, context, mode, native=False)
        native = run_tls_peer(xray, source, output, workspace, provider, context, mode, native=True)
        assert register == native, mode
    context.set_alpn_protocols(["h2"])
    module.write_text(PRODUCT + MODULE + wrapper + "\n" + read, encoding="utf-8", newline="\n")
    cases = [(mode, "1") for mode in ("verified", "name", "trust", "deadline", "cancel")]
    cases.extend((mode, "1") for mode in ("owned-read", "read-timeout", "read-truncated", "read-cancel", "read-plain"))
    cases.extend([("verified", "4"), ("cancel", "4"), ("owned-read", "4"), ("read-cancel", "4")])
    for mode, workers in cases:
        ca = "other.pem" if mode == "trust" else "ca.pem"
        provider = dict(env, SSL_CERT_FILE=str(workspace / ca), XRAY_WORKERS=workers)
        output = workspace / "tls-peer"
        register = run_tls_peer(xray, source, output, workspace, provider, context, mode, native=False)
        native = run_tls_peer(xray, source, output, workspace, provider, context, mode, native=True)
        assert register == native, mode
        print(f"{mode} workers={workers} register/native: {register!r}", flush=True)

    module.write_text(PRODUCT.replace("__tlsReadOwned", "__streamReadOwned") + MODULE + wrapper + "\n" + read,
                      encoding="utf-8", newline="\n")
    provider = dict(env, SSL_CERT_FILE=str(workspace / "ca.pem"), XRAY_WORKERS="1")
    for mode in ("owned-read", "read-truncated", "read-cancel"):
        register = run_tls_peer(xray, source, output, workspace, provider, context, mode, native=False)
        native = run_tls_peer(xray, source, output, workspace, provider, context, mode, native=True)
        assert register == native, mode
        print(f"stream {mode} register/native: {register!r}", flush=True)

    module.write_text(PRODUCT + PRODUCT_WRITE + MODULE + wrapper + "\n" + read + shipped_write(root) + shipped_shutdown(root),
                      encoding="utf-8", newline="\n")
    for mode in ("write-complete", "write-timeout", "write-cancel", "shutdown-encrypted"):
        register = run_tls_peer(xray, source, output, workspace, provider, context, mode, native=False)
        native = run_tls_peer(xray, source, output, workspace, provider, context, mode, native=True)
        assert register == native, mode
        if mode == "shutdown-encrypted":
            print(f"TLS shutdown rejection preserves stream register/native: {register!r}", flush=True)


def require_refusal(command, workspace, env, message):
    result = proc.run(command, cwd=workspace, env=env, timeout=30)
    assert not result.timed_out and result.returncode != 0 and not result.stdout, result
    assert message in result.stderr, result
    return result.stderr


def verify_tls_capability(xray, root, workspace, module, env, provider_linked):
    shipped = module.read_text(encoding="utf-8")
    wrapper = next(line for line in shipped.splitlines() if line.startswith("export fn hasTLS("))
    module.write_text(MODULE + wrapper + "\n", encoding="utf-8", newline="\n")
    source = workspace / "has_tls.xr"
    source.write_text("import net\nprint(net.hasTLS())\n", encoding="utf-8", newline="\n")
    executable = workspace / ("has_tls.exe" if os.name == "nt" else "has_tls")
    register = run_product([xray, "run", source], workspace, env)
    run_product([xray, "build", source, "-o", executable], workspace, env)
    native = run_product([executable], workspace, env)
    expected = b"true\n" if provider_linked else b"false\n"
    assert register.stderr == native.stderr == b"", (register.stderr, native.stderr)
    assert register.stdout == native.stdout == expected, (register.stdout, native.stdout, expected)

    if not provider_linked:
        module.write_text(shipped, encoding="utf-8", newline="\n")
        source.write_text(
            'import net\nimport { DialOptions, NetError } from net\n'
            'try { net.dial("127.0.0.1", 0, DialOptions(tls: true)) }\n'
            'catch (e: NetError) { print(e == NetError.Tls) }\n',
            encoding="utf-8", newline="\n")
        register = run_product([xray, "run", source], workspace, env)
        run_product([xray, "build", source, "-o", executable], workspace, env)
        native = run_product([executable], workspace, env)
        assert register.stdout == native.stdout == b"true\n"
        assert register.stderr == native.stderr == b""

    module.write_text(MODULE + """
fn emptyPolicy() -> __TlsContextStorage? { return null }
fn policyIsAbsent(policy: __TlsContextStorage?) -> bool { return policy == null }
export fn emptyPolicyIsAbsent() -> bool { return policyIsAbsent(emptyPolicy()) }
""", encoding="utf-8", newline="\n")
    source.write_text("import net\nprint(net.emptyPolicyIsAbsent())\n", encoding="utf-8", newline="\n")
    register = run_product([xray, "run", source], workspace, env)
    run_product([xray, "build", source, "-o", executable], workspace, env)
    native = run_product([executable], workspace, env)
    assert register.stdout == native.stdout == b"true\n" and register.stderr == native.stderr == b""

    module.write_text("import time\n" + MODULE + shipped_protocol(root) + PROTOCOL_PLAIN, encoding="utf-8", newline="\n")
    register = run_tls_peer(xray, source, executable, workspace, env, None, "alpn-plain", native=False)
    native = run_tls_peer(xray, source, executable, workspace, env, None, "alpn-plain", native=True)
    assert register == native

    private = workspace / "private_has_tls.xr"
    private.write_text("import { __hasTLS } from net\nprint(__hasTLS())\n", encoding="utf-8", newline="\n")
    rejected = workspace / ("private_has_tls.exe" if os.name == "nt" else "private_has_tls")
    for command in ([xray, "check", private], [xray, "run", private], [xray, "build", private, "-o", rejected]):
        require_refusal(command, workspace, env, b"import requires an exported declaration")
    assert not rejected.exists()


def main():
    checked, xray, root = (Path(arg).resolve() for arg in sys.argv[1:4])
    identity = Path(sys.argv[4]).resolve() if len(sys.argv) == 5 else None
    with TemporaryDirectory(prefix="xray-net-tls-checked-") as temp:
        workspace = Path(temp).resolve()
        stdlib = workspace / "stdlib"
        shutil.copytree(root / "stdlib", stdlib)
        module = stdlib / "net/net.xr"
        env = dict(os.environ, XRAY_STDLIB_PATH=str(stdlib), NO_COLOR="1")
        verify_tls_capability(xray, root, workspace, module, env, identity is not None)
        module.write_text(MODULE, encoding="utf-8", newline="\n")
        source = workspace / "main.xr"
        source.write_text(INPUT, encoding="utf-8", newline="\n")

        packet = workspace / "net.checked"
        run_product([checked, "write", workspace, source, stdlib, packet], workspace, env)
        module.unlink()
        run_product([checked, "read", packet], workspace, env)
        module.write_text(MODULE, encoding="utf-8", newline="\n")
        run_product([xray, "check", source], workspace, env)
        if identity is None:
            output = workspace / ("tls.exe" if os.name == "nt" else "tls")
            vm = proc.run([xray, "run", source], cwd=workspace, env=env, timeout=30)
            built = proc.run([xray, "build", source, "-o", output], cwd=workspace, env=env, timeout=30)
            require_lowering(xray, "test_lir_cli_net_tls_checked/handshake", source, b"TLS handshake provider linkage",
                             (vm, built), (output,), stdlib=stdlib)
            source.write_text("import net\nnet.readOwned(net.connect(1))\n", encoding="utf-8", newline="\n")
            vm = proc.run([xray, "run", source], cwd=workspace, env=env, timeout=30)
            built = proc.run([xray, "build", source, "-o", output], cwd=workspace, env=env, timeout=30)
            require_lowering(xray, "test_lir_cli_net_tls_checked/read", source, b"TLS read provider linkage",
                             (vm, built), (output,), stdlib=stdlib)
            source.write_text(INPUT, encoding="utf-8", newline="\n")

        cmd = [xray, "check", source]
        module.write_text(MODULE.replace("export fn handshake", "export nosuspend fn handshake"),
                          encoding="utf-8", newline="\n")
        message = require_refusal(cmd, workspace, env, b"declared no_suspend function may suspend")
        assert b"__tlsHandshake" in message, message

        for wrapper, callee in (("clientPolicy", "__tlsClientHandshakeWithContext"),
                                ("serverPolicy", "__tlsServerHandshakeWithContext")):
            module.write_text(MODULE.replace("fn " + wrapper, "nosuspend fn " + wrapper),
                              encoding="utf-8", newline="\n")
            message = require_refusal(cmd, workspace, env, b"declared no_suspend function may suspend")
            assert callee.encode() in message, message

        module.write_text(MODULE.replace("export fn readOwned", "export nosuspend fn readOwned"),
                          encoding="utf-8", newline="\n")
        message = require_refusal(cmd, workspace, env, b"declared no_suspend function may suspend")
        assert b"__tlsReadOwned" in message, message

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
        source.write_text("import net\nnet.__tlsReadOwned(net.connect(1), 4, 1000)\n",
                          encoding="utf-8", newline="\n")
        require_refusal(cmd, workspace, env, b"import requires an exported declaration")
        source.write_text("import net\nnet.__connIsTLS(net.connect(1))\n",
                          encoding="utf-8", newline="\n")
        require_refusal(cmd, workspace, env, b"import requires an exported declaration")
        if identity is not None:
            verify_tls_products(xray, identity, root, module, source, workspace, env)


if __name__ == "__main__":
    main()
