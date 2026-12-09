"""Exercise the shipped UDP binding policy and genuine socket ownership."""
import os
from pathlib import Path
import shutil
import socket
import sys
from tempfile import TemporaryDirectory

from test_lir_cli_net_connect import ipv6_loopback_available, run_product
from test_lir_cli_net_tcp_read import confirm_binary


PROBE = r"""
fn rejects(port: i64, address: string, invalid: bool) -> bool {
    try {
        close(udpBind(port, address))
        return false
    } catch (NetError.Invalid) {
        return invalid
    } catch (NetError.Io) {
        return !invalid
    } catch (error) {
        return false
    }
}

fn wildcardOpens() throws(NetError) -> bool {
    const wildcard = udpBind(0)
    return fd(wildcard) >= 0
}

fn rejectsMulticast(group: string, port: i64, ttl: i64) -> bool {
    try {
        close(udpMulticastBind(group, port, ttl))
        return false
    } catch (NetError.Invalid) {
        return true
    } catch (error) {
        return false
    }
}

fn multicastLifecycle(port: i64) throws(NetError) {
    const group = "239.255.42.77"
    assert(rejectsMulticast("127.0.0.1", port, 1))
    assert(rejectsMulticast("239.255.42.256", port, 1))
    assert(rejectsMulticast(group, 0, 1) && rejectsMulticast(group, 65536, 1))
    assert(rejectsMulticast(group, port, -1) && rejectsMulticast(group, port, 256))
    const baseline = runtime.finalizerCount()
    const quiet = udpMulticastBind(group, port)
    const loopback = udpMulticastBind(group, port, 0, true)
    assert(fd(quiet) >= 0 && fd(loopback) >= 0 && fd(quiet) != fd(loopback))
    assert(!isTLS(quiet) && !isTLS(loopback) && runtime.finalizerCount() == baseline + 2)
    close(quiet)
    assert(fd(loopback) >= 0 && runtime.finalizerCount() == baseline + 1)
    close(loopback)
    assert(fd(quiet) == -1 && fd(loopback) == -1 && runtime.finalizerCount() == baseline)
    const replacement = udpBind(port)
    close(replacement)
    print("multicast-bind")
}

export fn bindLifecycle(port: i64, heldUdpPort: i64, ipv6: bool) throws(NetError) {
    assert(rejects(-1, "", true) && rejects(65536, "", true))
    assert(rejects(0, "not-an-address", false))
    assert(rejects(0, "127.0.0.1\0invisible", false))
    assert(rejects(heldUdpPort, "127.0.0.1", false))

    const baseline = runtime.finalizerCount()
    const conn = udpBind(port, "127.0.0.1")
    const alias = conn
    assert(runtime.finalizerCount() == baseline + 1)
    assert(fd(alias) >= 0 && !isTLS(alias))
    assert(rejects(port, "127.0.0.1", false))
    close(alias)
    close(conn)
    assert(fd(conn) == -1 && runtime.finalizerCount() == baseline)

    const rebound = udpBind(port, "127.0.0.1")
    assert(fd(rebound) >= 0)
    close(rebound)
    assert(wildcardOpens())
    assert(runtime.finalizerCount() == baseline)
    if (ipv6) {
        const loopback = udpBind(0, "::1")
        assert(fd(loopback) >= 0)
        close(loopback)
    }
    assert(runtime.finalizerCount() == baseline)
    print("datagram-bind")
    multicastLifecycle(port)
}
"""


def shipped_bind_module(root):
    text = (root / "stdlib/net/net.xr").read_text(encoding="utf-8")
    identity = text[text.index("export enum NetError"):text.index("fn _classify")]
    wrappers = text[text.index("export fn close("):text.index("export fn negotiatedProtocol(")]
    bind = text[text.index("export fn udpBind("):text.index("fn _deadlineFromTimeout")]
    return "import runtime\n" + identity + wrappers + bind + PROBE


def main():
    xray, root = (Path(arg).resolve() for arg in sys.argv[1:])
    with (
        TemporaryDirectory(prefix="xray-net-udp-bind-") as temp,
        socket.socket(socket.AF_INET, socket.SOCK_STREAM) as tcp,
        socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as held,
    ):
        tcp.bind(("127.0.0.1", 0))
        tcp.listen()
        held.bind(("127.0.0.1", 0))
        workspace = Path(temp).resolve()
        stdlib = workspace / "stdlib"
        shutil.copytree(root / "stdlib", stdlib)
        # Keep the production wrappers and canonical authority while the rest of
        # the public UDP module still requires its own provider leaves.
        (stdlib / "net/net.xr").write_text(shipped_bind_module(root), encoding="utf-8", newline="\n")
        program = workspace / "main.xr"
        ipv6 = "true" if ipv6_loopback_available() else "false"
        program.write_text(
            f"import net\ntry {{\n    net.bindLifecycle({tcp.getsockname()[1]}, {held.getsockname()[1]}, {ipv6})\n"
            "} catch (error) { assert(false) }\n", encoding="utf-8", newline="\n"
        )
        executable = workspace / ("datagram.exe" if os.name == "nt" else "datagram")
        env = dict(os.environ, NO_COLOR="1", XRAY_STDLIB_PATH=str(stdlib))
        run_product([xray, "build", program, "-o", executable], workspace, env)
        confirm_binary(executable)
        for workers in ("1", "4"):
            options = dict(env, XRAY_WORKERS=workers)
            register = run_product([xray, "run", program], workspace, options)
            native = run_product([executable], workspace, options)
            assert register.stdout == native.stdout == b"datagram-bind\nmulticast-bind\n"
            assert register.stderr == native.stderr == b""
            print(f"real UDP bind workers={workers} IPv6={ipv6} register/native: {register.stdout!r}")


if __name__ == "__main__":
    main()
