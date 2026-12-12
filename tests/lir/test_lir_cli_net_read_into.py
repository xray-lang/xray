"""Compare the shipped readInto and copy functions against real TCP peers."""
import os
from pathlib import Path
import re
import shutil
import socket
import sys
from tempfile import TemporaryDirectory
from threading import Thread

from test_lir_cli_net_connect import proc, run_product
from test_lir_cli_net_tcp_read import confirm_binary


APPLICATION = """
export fn verifyRead(port: i64) {
    const conn = NetConn(__connectFd("127.0.0.1", port, time.monotonic() + 5000))
    assert(__connIoCode(conn) == 0)
    var buffer = Array<u8>(8, 9 as u8)
    const snapshot = buffer
    const capacity = buffer.capacity
    assert(readInto(conn, ref buffer, 0) == -1)
    assert(readInto(conn, ref buffer, -1) == -1)
    assert(__connIoCode(conn) == 8 && len(buffer) == 8 && buffer[0] == 9 as u8)
    assert(__setDeadlineDirection(conn, time.monotonic(), 0))
    assert(readInto(conn, ref buffer) == -1)
    assert(__connIoCode(conn) == 1 && len(buffer) == 8 && buffer[0] == 9 as u8)
    assert(__setDeadlineDirection(conn, 0, 0))
    assert(__writeBytes(conn, Array<u8>(1, 33 as u8)) == 1)
    var count = readInto(conn, ref buffer, 3)
    assert(count > 0 && count <= 3)
    while (count > 0) {
        assert(len(buffer) == count && buffer.capacity == capacity)
        for (byte in buffer) { print(byte) }
        count = readInto(conn, ref buffer)
    }
    assert(count == 0 && len(buffer) == 0 && buffer.capacity == capacity && __connIoCode(conn) == 0)
    assert(len(snapshot) == 8 && snapshot[0] == 9 as u8 && snapshot[7] == 9 as u8)
    __closeConn(conn)
    assert(readInto(conn, ref buffer) == -1 && __connIoCode(conn) == 2)
    assert(len(buffer) == 0 && buffer.capacity == capacity)
    print("EOF")
}

export fn copyTo(input: i64, output: i64) {
    const deadline = time.monotonic() + 5000
    const src = NetConn(__connectFd("127.0.0.1", input, deadline))
    const dst = NetConn(__connectFd("127.0.0.1", output, deadline))
    assert(__connIoCode(src) == 0 && __connIoCode(dst) == 0)
    print(copy(src, dst, 1024))
    assert(shutdownWrite(dst))
    __closeConn(src)
    __closeConn(dst)
}

fn unauthorized(conn: NetConn, buffer: ref Array<u8>) -> i64 {
    return readInto(conn, ref buffer)
}

export fn forbidden() {
    const conn = NetConn(__connectFd("127.0.0.1", 1, time.monotonic() + 1000))
    var buffer = Array<u8>(8)
    print(unauthorized(conn, ref buffer))
}
"""


def real_functions(root):
    source = (root / "stdlib/net/net.xr").read_text(encoding="utf-8")
    names = ("readInto", "shutdownWrite", "_clampCopyBuffer", "_pump", "copy")
    functions = [re.search(rf"(?m)^(?:export )?fn {name}\([^\n]+\n(?:.*\n)*?^}}\n", source).group() for name in names]
    constants = re.findall(r"(?m)^const (?:_DIRECTION_WRITE|_[A-Z]+_COPY_BUFFER):[^\n]+", source)
    klass = re.search(r"(?m)^export final class NetConn implements Sendable \{\n(?:.*\n)*?^}\n", source).group()
    return "\n".join(["import time", *constants, klass, *functions, APPLICATION])


def bound_listener():
    listener = socket.socket()
    listener.bind(("127.0.0.1", 0))
    listener.listen()
    listener.settimeout(8)
    return listener


def read_to_end(peer):
    output = bytearray()
    for chunk in iter(lambda: peer.recv(4096), b""):
        output.extend(chunk)
    return bytes(output)


def paired_peer(xray, workspace, env, native):
    sent = bytes([255, 128, 0, 65, 66, 0, 44])
    copied = sent * 529
    with bound_listener() as read, bound_listener() as send, bound_listener() as receive:
        read_port, send_port, receive_port = (server.getsockname()[1] for server in (read, send, receive))
        source = workspace / "main.xr"
        source.write_text(
            f"import net\nnet.verifyRead({read_port})\nnet.copyTo({send_port}, {receive_port})\n",
            encoding="utf-8", newline="\n")
        executable = workspace / ("read-into.exe" if os.name == "nt" else "read-into")
        if native:
            run_product([xray, "build", source, "-o", executable], workspace, env)
            confirm_binary(executable)
        outcomes = {}

        def serve(server, role):
            try:
                with server.accept()[0] as peer:
                    peer.settimeout(6)
                    if role == "read":
                        assert peer.recv(1) == b"!"
                        peer.sendall(sent)
                    if role == "send":
                        peer.sendall(copied)
                    if role != "receive":
                        peer.shutdown(socket.SHUT_WR)
                    outcomes[role] = read_to_end(peer)
            except (AssertionError, OSError) as error:
                outcomes[role] = error

        threads = [Thread(target=serve, args=(server, role))
                   for server, role in ((read, "read"), (send, "send"), (receive, "receive"))]
        for thread in threads:
            thread.start()
        try:
            result = run_product([executable] if native else [xray, "run", source], workspace, env)
        finally:
            for thread in threads:
                thread.join(timeout=9)
        assert not any(thread.is_alive() for thread in threads)
        assert outcomes == {"read": b"", "send": b"", "receive": copied}, outcomes
        expected = b"".join(f"{byte}\n".encode() for byte in sent) + f"EOF\n{len(copied)}\n".encode()
        assert result.stdout == expected and result.stderr == b"", result
        return result.stdout


def main():
    xray, root = (Path(arg).resolve() for arg in sys.argv[1:])
    with TemporaryDirectory(prefix="xray-net-read-into-") as temp:
        workspace = Path(temp).resolve()
        stdlib = workspace / "stdlib"
        shutil.copytree(root / "stdlib", stdlib)
        (stdlib / "net/net.xr").write_text(real_functions(root), encoding="utf-8", newline="\n")
        env = dict(os.environ, NO_COLOR="1", XRAY_STDLIB_PATH=str(stdlib))
        for workers in ("1", "4"):
            options = dict(env, XRAY_WORKERS=workers)
            assert paired_peer(xray, workspace, options, False) == paired_peer(xray, workspace, options, True)
        refused = workspace / "forbidden.xr"
        refused.write_text("import net\nnet.forbidden()\n", encoding="utf-8", newline="\n")
        for operation in ("run", "build"):
            result = proc.run([xray, operation, refused], cwd=workspace, env=env, timeout=30)
            assert not result.ok and not result.timed_out and result.stdout == b"", result
            assert b"Net readInto requires a caller-owned local Array<u8> binding" in result.stderr, result


if __name__ == "__main__":
    main()
