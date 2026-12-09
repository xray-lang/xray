"""Verify the admitted private TCP drain against a real loopback peer."""

import os
from pathlib import Path
import shutil
import socket
import sys
from tempfile import TemporaryDirectory
from threading import Event, Thread
from time import sleep

from test_lir_cli_net_connect import run_product
from test_lir_cli_net_tcp_read import confirm_binary, refuse


MODULE = """import time

export final class NetConn {
    private const _storage: __NetConnStorage
    init(storage: __NetConnStorage) { this._storage = storage }
}

export fn writeTcp(conn: NetConn, data: Array<u8>) -> i64 {
    return __tcpWrite(conn, data)
}

export fn send(port: i64) {
    const conn = NetConn(__connectFd("127.0.0.1", port, time.monotonic() + 5000))
    var data = Array<u8>([255, 128, 0, 65, 66, 0])
    const snapshot = data
    print(writeTcp(conn, data))
    data[0] = 19 as u8
    assert(snapshot[0] == 255 as u8)
    print(__tcpWrite(conn, Array<u8>()))
    print(__connIoCode(conn))
    __closeConn(conn)
    print(__tcpWrite(conn, snapshot))
    print(__connIoCode(conn))
}

export fn backpressure(port: i64) {
    const conn = NetConn(__connectFd("127.0.0.1", port, time.monotonic() + 5000))
    const data = Array<u8>(16 * 1024 * 1024, 165 as u8)
    assert(__setDeadlineDirection(conn, time.monotonic() + 800, 1))
    const sent = __tcpWrite(conn, data)
    assert(sent > 0 && sent < len(data))
    print(sent)
    print(__connIoCode(conn))
    __closeConn(conn)
}

export fn snapshot(port: i64) {
    const conn = NetConn(__connectFd("127.0.0.1", port, time.monotonic() + 5000))
    assert(__setDeadlineDirection(conn, time.monotonic() + 5000, 1))
    var bytes = Array<u8>(16 * 1024 * 1024, 165 as u8)
    const snapshot = bytes
    bytes[len(bytes) - 1] = 168 as u8
    print(writeTcp(conn, snapshot))
    assert(__connIoCode(conn) == 0)
    assert(bytes[len(bytes) - 1] == 168 as u8)
    assert(snapshot[len(snapshot) - 1] == 165 as u8)
    __closeConn(conn)
}

fn waitWrite(port: i64, started: Atomic<i64>) -> i64 {
    const conn = NetConn(__connectFd("127.0.0.1", port, time.monotonic() + 5000))
    const data = Array<u8>(16 * 1024 * 1024, 165 as u8)
    started.store(1)
    const sent = __tcpWrite(conn, data)
    __closeConn(conn)
    return sent
}

export fn cancel(port: i64) {
    const started = Atomic<i64>(0)
    var task = go waitWrite(port, started)
    const deadline = time.monotonic() + 4000
    while (started.load() == 0 && time.monotonic() < deadline) { time.sleep(1) }
    assert(started.load() == 1)
    time.sleep(30)
    task.cancel()
    print(task.awaitResult().ordinal)
}
"""


def shipped_write(root):
    net = (root / "stdlib/net/net.xr").read_text(encoding="utf-8")
    return net[net.index("export fn writeBytes("):net.index("export fn shutdownRead(")]


def drive(xray, source, workspace, env, mode, native):
    blocked = mode in ("backpressure", "cancel")
    with socket.socket() as listener:
        if mode != "send":
            listener.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 65536)
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(8)
        source.write_text(f"import net\nnet.{mode}({listener.getsockname()[1]})\n", encoding="utf-8", newline="\n")
        output = workspace / ("write.exe" if os.name == "nt" else "write")
        if native:
            run_product([xray, "build", source, "-o", output], workspace, env)
            confirm_binary(output)

        settled = Event()
        received = bytearray()
        errors = []

        def serve():
            try:
                with listener.accept()[0] as peer:
                    peer.settimeout(5)
                    if blocked:
                        assert settled.wait(8)
                    elif mode == "snapshot":
                        sleep(0.35)
                    while chunk := peer.recv(65536):
                        received.extend(chunk)
            except (AssertionError, OSError) as error:
                errors.append(error)

        thread = Thread(target=serve)
        thread.start()
        try:
            result = run_product([output] if native else [xray, "run", source], workspace, env)
        finally:
            settled.set()
            thread.join(timeout=9)
        assert not thread.is_alive() and not errors, (mode, errors)
        assert not result.stderr, result.stderr
        if mode == "backpressure":
            length, code = map(int, result.stdout.splitlines())
            assert code == 1 and 0 < length < 16 * 1024 * 1024, result.stdout
            assert len(received) == length and received.count(165) == length, (length, len(received))
            print(f"{'native' if native else 'register'} timeout after {length} verified bytes", flush=True)
        elif mode == "snapshot":
            length = 16 * 1024 * 1024
            assert len(received) == length and received.count(165) == length, len(received)
            assert result.stdout == b"16777216\n", result.stdout
            print(f"{'native' if native else 'register'} resumed and sent all {length} snapshot bytes", flush=True)
        elif mode == "cancel":
            assert 0 < len(received) < 16 * 1024 * 1024, len(received)
            assert received.count(165) == len(received), len(received)
            assert result.stdout == b"3\n", result.stdout
            print(f"{'native' if native else 'register'} cancelled after {len(received)} peer bytes", flush=True)
        else:
            assert received == bytes([255, 128, 0, 65, 66, 0]), received
            assert result.stdout == b"6\n0\n0\n-1\n2\n", result.stdout
        return result.stdout


def main():
    xray, root = (Path(arg).resolve() for arg in sys.argv[1:])
    with TemporaryDirectory(prefix="xray-net-tcp-write-") as temp:
        workspace = Path(temp).resolve()
        stdlib = workspace / "stdlib"
        shutil.copytree(root / "stdlib", stdlib)
        module = stdlib / "net/net.xr"
        module.write_text(MODULE, encoding="utf-8", newline="\n")
        source = workspace / "main.xr"
        env = dict(os.environ, XRAY_STDLIB_PATH=str(stdlib), NO_COLOR="1", XRAY_WORKERS="1")
        register = drive(xray, source, workspace, env, "send", native=False)
        native = drive(xray, source, workspace, env, "send", native=True)
        assert register == native
        print(f"send register/native: {register!r}", flush=True)
        for mode in ("backpressure", "snapshot", "cancel"):
            for native in (False, True):
                drive(xray, source, workspace, env, mode, native=native)

        module.write_text(MODULE.replace("__tcpWrite(", "writeBytes(") + shipped_write(root),
                          encoding="utf-8", newline="\n")
        for mode in ("send", "backpressure", "snapshot", "cancel"):
            print(f"public writeBytes {mode}", flush=True)
            register = drive(xray, source, workspace, env, mode, native=False)
            native = drive(xray, source, workspace, env, mode, native=True)
            if mode != "backpressure":
                assert register == native
        source.write_text("import net\nnet.__writeBytes(null, Array<u8>())\n", encoding="utf-8", newline="\n")
        refuse(xray, source, workspace, env, b"import requires an exported declaration")

        module.write_text(MODULE, encoding="utf-8", newline="\n")
        source.write_text("import net\nnet.__tcpWrite(null, Array<u8>())\n", encoding="utf-8", newline="\n")
        refuse(xray, source, workspace, env, b"import requires an exported declaration")
        source.write_text("import net\n", encoding="utf-8", newline="\n")
        module.write_text(MODULE.replace("export fn writeTcp", "export nosuspend fn writeTcp"),
                          encoding="utf-8", newline="\n")
        message = refuse(xray, source, workspace, env, b"declared no_suspend function may suspend")
        assert b"__tcpWrite" in message, message


if __name__ == "__main__":
    main()
