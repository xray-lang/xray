"""Exercise the shipped UDP bind and send paths against real sockets."""
from contextlib import ExitStack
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

export fn sendDatagrams(port: i64, host: string) throws(NetError) {
    const baseline = runtime.finalizerCount()
    const sender = udpBind(0, host)
    const payload = Array<u8>([0, 128, 255, 42])
    assert(sendTo(sender, payload, host, port, 2000) == 4)
    assert(sendTo(sender, Array<u8>(), host, port, 0) == 0)
    close(sender)
    assert(sendTo(sender, payload, host, port) == -1)
    assert(runtime.finalizerCount() == baseline)
    print("datagram-send")
}
"""


def shipped_udp_module(root):
    text = (root / "stdlib/net/net.xr").read_text(encoding="utf-8")
    timeout = next(line for line in text.splitlines(keepends=True) if line.startswith("const _DEFAULT_TIMEOUT_MS:"))
    identity = text[text.index("export enum NetError"):text.index("fn _classify")]
    resolution = text[text.index("fn _orderResolvedAddresses("):text.index("export fn lookup(")]
    wrappers = text[text.index("export fn close("):text.index("export fn negotiatedProtocol(")]
    datagram = text[text.index("export fn udpBind("):]
    start = text.index("export final class UdpFrom")
    sender = text[start:text.index("\n}", start) + 2]
    return "import runtime\nimport time\n" + timeout + identity + resolution + wrappers + sender + "\n" + datagram


def confirm_sent_datagrams(receiver):
    payload, source = receiver.recvfrom(64)
    empty, empty_source = receiver.recvfrom(64)
    assert (payload, empty) == (b"\x00\x80\xff*", b""), (payload, empty)
    assert source[0] == receiver.getsockname()[0] and source[1] > 0 and empty_source == source, (source, empty_source)


def main():
    xray, root = (Path(arg).resolve() for arg in sys.argv[1:])
    with (
        ExitStack() as sockets,
        TemporaryDirectory(prefix="xray-net-udp-bind-") as temp,
        socket.socket(socket.AF_INET, socket.SOCK_STREAM) as tcp,
        socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as held,
    ):
        tcp.bind(("127.0.0.1", 0))
        tcp.listen()
        held.bind(("127.0.0.1", 0))
        held.settimeout(5)
        held_port = held.getsockname()[1]
        workspace = Path(temp).resolve()
        stdlib = workspace / "stdlib"
        shutil.copytree(root / "stdlib", stdlib)
        # Keep the production wrappers and canonical authority while the rest of
        # the public UDP module still requires its own provider leaves.
        (stdlib / "net/net.xr").write_text(shipped_udp_module(root) + PROBE, encoding="utf-8", newline="\n")
        program = workspace / "main.xr"
        receivers = [held]
        if ipv6_loopback_available():
            receiver = sockets.enter_context(socket.socket(socket.AF_INET6, socket.SOCK_DGRAM))
            receiver.bind(("::1", 0))
            receiver.settimeout(5)
            receivers.append(receiver)
        ipv6 = "true" if len(receivers) == 2 else "false"
        sends = "".join(f'    net.sendDatagrams({peer.getsockname()[1]}, "{peer.getsockname()[0]}")\n'
                        for peer in receivers)
        program.write_text(
            f"import net\ntry {{\n    net.bindLifecycle({tcp.getsockname()[1]}, {held_port}, {ipv6})\n"
            f"{sends}"
            "} catch (error) { assert(false) }\n", encoding="utf-8", newline="\n"
        )
        executable = workspace / ("datagram.exe" if os.name == "nt" else "datagram")
        env = dict(os.environ, NO_COLOR="1", XRAY_STDLIB_PATH=str(stdlib))
        run_product([xray, "build", program, "-o", executable], workspace, env)
        confirm_binary(executable)
        for workers in ("1", "4"):
            options = dict(env, XRAY_WORKERS=workers)
            register = run_product([xray, "run", program], workspace, options)
            for peer in receivers:
                confirm_sent_datagrams(peer)
            native = run_product([executable], workspace, options)
            for peer in receivers:
                confirm_sent_datagrams(peer)
            expected = b"datagram-bind\nmulticast-bind\n" + b"datagram-send\n" * len(receivers)
            assert register.stdout == native.stdout == expected
            assert register.stderr == native.stderr == b""
            print(f"real UDP bind and send workers={workers} IPv6={ipv6} register/native: {register.stdout!r}")


if __name__ == "__main__":
    main()
