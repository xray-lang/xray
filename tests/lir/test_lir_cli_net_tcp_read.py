"""Drive owned plain TCP reads through the register VM and native CLI."""
import os
from pathlib import Path
import shutil
import socket
import struct
import sys
from tempfile import TemporaryDirectory
from threading import Thread

from test_lir_cli_net_connect import proc, run_product


MODULE = """import time
import runtime

export final class NetConn {
    private const _storage: __NetConnStorage
    init(storage: __NetConnStorage) { this._storage = storage }
}

export fn bytes(port: i64) {
    const deadline = time.monotonic() + 5000
    const storage = __connectFd("127.0.0.1", port, deadline)
    const conn = NetConn(storage)
    assert(!__connIsTLS(conn))
    assert(__setDeadlineDirection(conn, time.monotonic(), 0))
    assert(__tcpReadOwned(conn, 4, deadline) == null)
    assert(__connIoCode(conn) == 1)
    print(__connLastCode(storage))
    assert(__setDeadlineDirection(conn, 0, 0))
    assert(__setDeadlineDirection(conn, time.monotonic(), 1))
    var bytes = Array<u8>()
    var read = __tcpReadOwned(conn, 4, 0)
    while (read != null) {
        const chunk = read!
        assert(len(chunk) > 0 && len(chunk) <= 4)
        for (var i = 0; i < len(chunk); i++) { bytes.push(chunk[i]) }
        read = __tcpReadOwned(conn, 4, 0)
    }
    assert(__connIoCode(conn) == 0)
    print(__connLastCode(storage))
    var edited = bytes
    edited[0] = 19 as u8
    print(len(bytes))
    for (value in bytes) { print(value) }
    print(edited[0])
    const alias = conn
    __closeConn(alias)
    assert(!__connIsTLS(conn))
    assert(__connIoCode(conn) == 2)
    print(__connLastCode(storage))
    assert(__tcpReadOwned(conn, 4, 0) == null)
    print(__connLastCode(storage))
    print(runtime.finalizerCount())
}

fn waitRead(port: i64, timeout: i64, ready: Atomic<i64>) -> i64 {
    const deadline = time.monotonic() + 5000
    const storage = __connectFd("127.0.0.1", port, deadline)
    const conn = NetConn(storage)
    if (timeout == 0) {
        print(__tcpReadOwned(conn, 1, deadline)![0])
        ready.store(1)
    } else {
        assert(__setDeadlineDirection(conn, deadline, 0))
    }
    if (timeout < 0) {
        assert(__connLastCode(storage) == 0)
        // A second connection tells the peer that the first connect has
        // completed, so its reset tests recv rather than connect.
        const signal = NetConn(__connectFd("127.0.0.1", port, deadline))
        __closeConn(signal)
    }
    const read = __tcpReadOwned(conn, 4, timeout <= 0 ? deadline : time.monotonic() + timeout)
    assert(read == null)
    assert(__connIoCode(conn) == __connLastCode(storage))
    print(__connLastCode(storage))
    __closeConn(conn)
    return 0
}

export fn failure(port: i64, timeout: i64) {
    const ready = Atomic<i64>(0)
    var task = go waitRead(port, timeout, ready)
    if (timeout == 0) {
        const deadline = time.monotonic() + 4000
        while (ready.load() == 0 && time.monotonic() < deadline) { time.sleep(1) }
        assert(ready.load() == 1)
        time.sleep(20)
        task.cancel()
    }
    print(task.awaitResult().ordinal)
    print(runtime.finalizerCount())
}

export fn ownedPeek(conn: NetConn) -> Array<u8>? {
    return __tcpReadOwned(conn, 1, time.monotonic() + 1000)
}
"""

PUBLIC_READ = """
export fn exerciseReadBytes(port: i64) {
    const deadline = time.monotonic() + 5000
    const conn = NetConn(__connectFd("127.0.0.1", port, deadline))
    try {
        readBytes(conn, 0)
        assert(false)
    } catch (error: NetError) {
        assert(error == NetError.Invalid)
        print("Invalid")
    }
    var chunk = try! readBytes(conn, 4)
    while (chunk != null) {
        const bytes = chunk!
        assert(len(bytes) > 0 && len(bytes) <= 4)
        for (byte in bytes) { print(byte) }
        chunk = try! readBytes(conn, 4)
    }
    assert((try! readBytes(conn)) == null)
    assert(__connIoCode(conn) == 0)
    print("EOF")
    __closeConn(conn)
}
"""


def confirm_binary(executable):
    with executable.open("rb") as binary:
        magic = binary.read(4)
    expected = b"MZ" if os.name == "nt" else b"\xcf\xfa\xed\xfe" if sys.platform == "darwin" else b"\x7fELF"
    assert magic.startswith(expected), magic


def paired_peer(xray, workspace, env, mode, native):
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(8)
        port = listener.getsockname()[1]
        basic = mode in ("bytes", "public")
        timeout = {"cancel": 0, "timeout": 400, "reset": -1}.get(mode)
        if mode == "public":
            call = f"net.exerciseReadBytes({port})"
        else:
            call = f"net.bytes({port})" if basic else f"net.failure({port}, {timeout})"
        source = workspace / "main.xr"
        source.write_text(f"import net\n{call}\n", encoding="utf-8", newline="\n")
        output = workspace / ("read.exe" if os.name == "nt" else "read")
        if native:
            run_product([xray, "build", source, "-o", output], workspace, env)
            confirm_binary(output)
        observed = []

        def serve():
            try:
                peer, _ = listener.accept()
                with peer:
                    peer.settimeout(6)
                    if mode == "reset":
                        signal, _ = listener.accept()
                        with signal:
                            signal.settimeout(6)
                            assert signal.recv(1) == b""
                        layout = "HH" if os.name == "nt" else "ii"
                        peer.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack(layout, 1, 0))
                        observed.append("reset on close")
                    else:
                        if basic:
                            peer.sendall(bytes([255, 128, 0, 65, 66, 0]))
                            peer.shutdown(socket.SHUT_WR)
                        if mode == "cancel":
                            peer.sendall(b"\x5a")
                        observed.append(peer.recv(1))
            except OSError as error:
                observed.append(error)

        thread = Thread(target=serve)
        thread.start()
        try:
            result = run_product([output] if native else [xray, "run", source], workspace, env)
        finally:
            thread.join(timeout=9)
        assert not thread.is_alive() and observed == (["reset on close"] if mode == "reset" else [b""]), (mode, observed)
        expected = {
            "bytes": b"1\n0\n6\n255\n128\n0\n65\n66\n0\n19\n2\n2\n0\n",
            "public": b"Invalid\n255\n128\n0\n65\n66\n0\nEOF\n",
            "cancel": b"90\n3\n0\n",
            "reset": b"3\n0\n0\n",
            "timeout": b"1\n0\n0\n",
        }
        assert result.stderr == b"" and result.stdout == expected[mode], (mode, result)
        return result.stdout


def refuse(xray, source, workspace, env, expected):
    result = proc.run([xray, "check", source], cwd=workspace, env=env, timeout=30)
    assert result.returncode != 0 and not result.timed_out and not result.stdout, result
    assert expected in result.stderr, result
    return result.stderr


def main():
    xray, root = (Path(arg).resolve() for arg in sys.argv[1:])
    with TemporaryDirectory(prefix="xray-net-tcp-read-") as temp:
        workspace = Path(temp).resolve()
        stdlib = workspace / "stdlib"
        shutil.copytree(root / "stdlib", stdlib)
        module = stdlib / "net/net.xr"
        source = workspace / "main.xr"
        env = dict(os.environ, NO_COLOR="1", XRAY_STDLIB_PATH=str(stdlib))
        cases = [("bytes", "1"), ("timeout", "1"), ("reset", "1"), ("cancel", "1"),
                 ("bytes", "4"), ("cancel", "4")]
        for leaf in ("__tcpReadOwned", "__streamReadOwned"):
            module.write_text(MODULE.replace("__tcpReadOwned", leaf), encoding="utf-8", newline="\n")
            for mode, workers in cases:
                options = dict(env, XRAY_WORKERS=workers)
                register = paired_peer(xray, workspace, options, mode, native=False)
                native = paired_peer(xray, workspace, options, mode, native=True)
                assert register == native, (leaf, mode)
                print(f"{leaf} {mode} workers={workers} register/native: {register!r}", flush=True)
            source.write_text(f"import net\nnet.{leaf}(null, 1, 1000)\n", encoding="utf-8", newline="\n")
            refuse(xray, source, workspace, env, b"import requires an exported declaration")
            source.write_text("import net\n", encoding="utf-8", newline="\n")
            module.write_text(MODULE.replace("__tcpReadOwned", leaf).replace(
                "export fn ownedPeek", "export nosuspend fn ownedPeek"), encoding="utf-8", newline="\n")
            diagnostic = refuse(xray, source, workspace, env, b"declared no_suspend function may suspend")
            assert leaf.encode("ascii") in diagnostic, diagnostic
        module.write_text(MODULE, encoding="utf-8", newline="\n")
        source.write_text("import net\nnet.__connIoCode(null)\n", encoding="utf-8", newline="\n")
        refuse(xray, source, workspace, env, b"import requires an exported declaration")

        # Load the production read and its error type while unrelated Net
        # operations are still being admitted as a whole module.
        shipped = (root / "stdlib/net/net.xr").read_text(encoding="utf-8")
        error = shipped[shipped.index("export enum NetError"):shipped.index("// Public socket identities")]
        read = shipped[shipped.index("export fn readBytes("):shipped.index("// Drains the whole buffer")]
        module.write_text(MODULE + error + read + PUBLIC_READ, encoding="utf-8", newline="\n")
        register = paired_peer(xray, workspace, env, "public", native=False)
        native = paired_peer(xray, workspace, env, "public", native=True)
        assert register == native
        print(f"public readBytes register/native: {register!r}", flush=True)


if __name__ == "__main__":
    main()
