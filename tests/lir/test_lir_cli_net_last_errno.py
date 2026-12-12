"""Exercise stored socket errors through both product backends."""
import errno
import os
from pathlib import Path
import shutil
import socket
import struct
import sys
from tempfile import TemporaryDirectory
from threading import Thread

from test_lir_cli_net_connect import run_product
from test_lir_cli_net_tcp_read import confirm_binary
from test_lir_cli_net_tls_checked import MODULE


PROBE = """
export fn checkErrno(port: i64) {
    const deadline = time.monotonic() + 5000
    const socket = NetConn(__connectFd("127.0.0.1", port, deadline))
    assert(__connIoCode(socket) == 0 && lastErrno(socket) == 0)
    assert(__setDeadlineDirection(socket, time.monotonic(), 0))
    assert(__streamReadOwned(socket, 1, deadline) == null)
    assert(__connIoCode(socket) == 1)
    print(lastErrno(socket))
    assert(__setDeadlineDirection(socket, 0, 0))
    assert(__writeBytes(socket, Array<u8>(1, 33 as u8)) == 1)
    const received = __streamReadOwned(socket, 1, deadline)
    assert(received != null && received![0] == 90 as u8)
    assert(__connIoCode(socket) == 0)
    print(lastErrno(socket))
    assert(__writeBytes(socket, Array<u8>(1, 63 as u8)) == 1)
    assert(__streamReadOwned(socket, 1, deadline) == null)
    assert(__connIoCode(socket) == 3)
    print(lastErrno(socket))
    print(lastErrno(socket))
    // The write half is still open. A successful empty write clears the reset.
    assert(__writeBytes(socket, Array<u8>()) == 0)
    assert(__connIoCode(socket) == 0)
    print(lastErrno(socket))
    if (__shutdownDirection(socket, 1)) {
        assert(__connIoCode(socket) == 0 && lastErrno(socket) == 0)
        assert(__writeBytes(socket, Array<u8>()) == -1 && __connIoCode(socket) == 2)
    } else {
        assert(lastErrno(socket) != 0)
    }
    __closeConn(socket)

    const listener = NetListener(__listenFd(0, 8, true)!)
    assert(__setAcceptDeadline(listener, time.monotonic()))
    assert(__accept(listener) == null && __listenerLastCode(listener) == 1)
    print(lastErrno(listener))
    assert(__setAcceptDeadline(listener, 0))
    const peer = NetConn(__connectFd("127.0.0.1", __listenerPort(listener), deadline))
    const accepted = NetConn(__accept(listener)!)
    assert(__listenerLastCode(listener) == 0)
    print(lastErrno(listener))
    __closeConn(peer)
    __closeConn(accepted)
    __closeListener(listener)
}
"""


def paired_peer(xray, workspace, env, native):
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(8)
        program = workspace / "main.xr"
        program.write_text(f"import net\nnet.checkErrno({listener.getsockname()[1]})\n", encoding="utf-8", newline="\n")
        executable = workspace / ("errno.exe" if os.name == "nt" else "errno")
        command = [xray, "run", program]
        if native:
            run_product([xray, "build", program, "-o", executable], workspace, env)
            confirm_binary(executable)
            command = [executable]
        seen = []

        def serve():
            try:
                with listener.accept()[0] as peer:
                    peer.settimeout(6)
                    assert peer.recv(1) == b"!"
                    peer.sendall(b"Z")
                    assert peer.recv(1) == b"?"
                    linger = "HH" if os.name == "nt" else "ii"
                    peer.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack(linger, 1, 0))
                seen.append("peer reset")
            except (OSError, AssertionError) as error:
                seen.append(error)

        peer = Thread(target=serve)
        peer.start()
        try:
            result = run_product(command, workspace, env)
        finally:
            peer.join(timeout=9)
        assert not peer.is_alive() and seen == ["peer reset"], seen
        reset = errno.WSAECONNRESET if os.name == "nt" else errno.ECONNRESET
        assert result.stdout == f"0\n0\n{reset}\n{reset}\n0\n0\n0\n".encode() and result.stderr == b"", result
        return result.stdout


def main():
    xray, root = (Path(arg).resolve() for arg in sys.argv[1:])
    with TemporaryDirectory(prefix="xray-net-last-errno-") as temp:
        workspace = Path(temp).resolve()
        stdlib = workspace / "stdlib"
        shutil.copytree(root / "stdlib", stdlib)
        shipped = (root / "stdlib/net/net.xr").read_text(encoding="utf-8")
        start = shipped.index("export fn lastErrno(")
        wrapper = shipped[start:shipped.index("\n}", start) + 2]
        (stdlib / "net/net.xr").write_text("import time\n" + MODULE + wrapper + "\n" + PROBE,
                                         encoding="utf-8", newline="\n")
        env = dict(os.environ, NO_COLOR="1", XRAY_STDLIB_PATH=str(stdlib))
        for workers in ("1", "4"):
            options = dict(env, XRAY_WORKERS=workers)
            register = paired_peer(xray, workspace, options, False)
            native = paired_peer(xray, workspace, options, True)
            assert register == native
            print(f"raw socket errno workers={workers} register/native: {register!r}")


if __name__ == "__main__":
    main()
