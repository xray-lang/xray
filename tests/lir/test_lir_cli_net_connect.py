"""Exercise the canonical private TCP operations through both product CLIs."""
import os
from pathlib import Path
import shutil
import socket
import sys
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import proc


def disconnected(listener):
    connection, _ = listener.accept()
    with connection:
        connection.settimeout(5)
        assert connection.recv(1) == b"", "the original peer must observe EOF"


def ipv6_loopback_available():
    try:
        with socket.socket(socket.AF_INET6) as probe:
            probe.bind(("::1", 0))
            return True
    except OSError:
        return False


def run_product(command, workspace, env):
    result = proc.run(command, cwd=workspace, env=env, timeout=30)
    assert result.ok, (result.argv, result.returncode, result.timed_out, result.stdout, result.stderr)
    return result


def main():
    xray, root = (Path(arg).resolve() for arg in sys.argv[1:])
    with TemporaryDirectory(prefix="xray-net-connect-") as temp, socket.socket() as listener:
        workspace = Path(temp)
        stdlib = workspace / "stdlib"
        shutil.copytree(root / "stdlib", stdlib)
        # Preserve the canonical owner and generated declarations. The public
        # Net module still uses operations beyond the connect slice.
        (stdlib / "net/net.xr").write_text(
            "import runtime\n"
            "export final class NetConn {\n"
            "    private const _storage: __NetConnStorage\n"
            "    init(storage: __NetConnStorage) { this._storage = storage }\n"
            "}\n"
            "export final class NetListener {\n"
            "    private const _storage: __NetListenerStorage\n"
            "    init(storage: __NetListenerStorage) { this._storage = storage }\n"
            "}\n"
            "export fn attempt(addr: string, port: i64, deadline: i64) -> i64 {\n"
            "    const socket = __connectFd(addr, port, deadline)\n"
            "    return __connLastCode(socket)\n"
            "}\n"
            "fn closeMoved(conn: move NetConn) { __closeConn(conn) }\n"
            "export fn closeWhileHeld(port: i64, deadline: i64) {\n"
            "    const storage = __connectFd(\"127.0.0.1\", port, deadline)\n"
            "    var conn = NetConn(storage)\n"
            "    const alias = conn\n"
            "    print(__connLastCode(storage))\n"
            "    print(runtime.finalizerCount())\n"
            "    __closeConn(alias)\n"
            "    print(runtime.finalizerCount())\n"
            "    closeMoved(move conn)\n"
            "    print(runtime.finalizerCount())\n"
            "}\n"
            "export fn listenLifecycle(force: i64, ipv6: i64, deadline: i64) {\n"
            "    const storage = __listenFd(0, 8, force != 0)\n"
            "    print(storage != null)\n"
            "    const listener = NetListener(storage!)\n"
            "    const alias = listener\n"
            "    const port = __listenerPort(alias)\n"
            "    print(port > 0 && port <= 65535)\n"
            "    print(runtime.finalizerCount())\n"
            "    print(__listenFd(port, 8, true) == null)\n"
            "    const address = ipv6 != 0 ? \"::1\" : \"127.0.0.1\"\n"
            "    const peer = __connectFd(address, port, deadline)\n"
            "    print(__connLastCode(peer))\n"
            "    __closeConn(NetConn(peer))\n"
            "    __closeListener(listener)\n"
            "    print(__listenerPort(alias) == port)\n"
            "    print(runtime.finalizerCount())\n"
            "    __closeListener(alias)\n"
            "    print(runtime.finalizerCount())\n"
            "}\n", encoding="utf-8", newline="\n")
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(5)
        port = listener.getsockname()[1]
        with socket.socket() as closed:
            closed.bind(("127.0.0.1", 0))
            closed.listen()
            refused = closed.getsockname()[1]
        probe_ipv6 = int(ipv6_loopback_available())
        source = workspace / "main.xr"
        source.write_text(
            "import net\nimport time\n"
            f'print(net.attempt("127.0.0.1", {port}, time.monotonic() + 2000))\n'
            # Windows may report loopback refusal after its initial SYN retries.
            f'print(net.attempt("127.0.0.1", {refused}, time.monotonic() + 5000))\n'
            f'print(net.attempt("localhost", {port}, time.monotonic() + 2000))\n'
            f'print(net.attempt("127.0.0.1", {port}, time.monotonic()))\n'
            f'net.closeWhileHeld({port}, time.monotonic() + 2000)\n'
            'net.listenLifecycle(1, 0, time.monotonic() + 2000)\n'
            f'net.listenLifecycle(0, {probe_ipv6}, time.monotonic() + 2000)\n', encoding="utf-8", newline="\n")
        env = dict(os.environ, XRAY_STDLIB_PATH=str(stdlib), NO_COLOR="1")
        register = run_product([xray, "run", source], workspace, env)
        disconnected(listener)
        disconnected(listener)
        executable = workspace / ("connect.exe" if os.name == "nt" else "connect")
        run_product([xray, "build", source, "-o", executable], workspace, env)
        with executable.open("rb") as stream:
            magic = stream.read(4)
        if os.name == "nt":
            assert magic.startswith(b"MZ"), magic
        elif sys.platform == "darwin":
            assert magic == b"\xcf\xfa\xed\xfe", magic
        else:
            assert magic == b"\x7fELF", magic
        native = run_product([executable], workspace, env)
        disconnected(listener)
        disconnected(listener)
        assert register.stderr == native.stderr == b"", (register.stderr, native.stderr)
        listener_observations = b"true\ntrue\n1\ntrue\n0\ntrue\n0\n0\n"
        expected = b"0\n4\n8\n1\n0\n1\n0\n0\n" + 2 * listener_observations
        assert register.stdout == native.stdout == expected, (register.stdout, native.stdout)


if __name__ == "__main__":
    main()
