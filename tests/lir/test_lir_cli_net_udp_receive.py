"""Check the public UDP receive wrapper against two independent socket peers."""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import shutil
import socket
import sys
from tempfile import TemporaryDirectory

from test_lir_cli_net_connect import run_product
from test_lir_cli_net_tcp_read import confirm_binary
from test_lir_cli_net_udp_bind import shipped_udp_module


PROGRAM = """import net
import time
import runtime

fn waitForDatagram(ready: Atomic<i64>) throws(net.NetError) -> i64 {
    const conn = net.udpBind(0, "127.0.0.1")
    var buffer = Array<u8>(4)
    ready.store(1)
    const packet = net.recvFrom(conn, ref buffer, -1)
    print("returned from recvFrom")
    return 10
}

fn observe() {
    const base = runtime.finalizerCount()
    const ready = Atomic<i64>(0)
    var child = go waitForDatagram(ready)
    const deadline = time.monotonic() + 4000
    while (ready.load() == 0 && time.monotonic() < deadline) { time.sleep(1) }
    assert(ready.load() == 1)
    time.sleep(30)
    assert(child.poll() == null)
    child.cancel()
    assert(child.awaitResult().ordinal == 2)
    assert(runtime.finalizerCount() == base)
}
fn acknowledge(conn: net.NetConn, host: string, port: i64) {
    try { assert(net.sendTo(conn, Array<u8>([10]), host, port, 2000) == 1) }
    catch (error) { assert(false) }
}

fn receive(host: string, firstPort: i64, secondPort: i64) throws(net.NetError) {
    const conn = net.udpBind(0, host)
    assert(net.sendTo(conn, Array<u8>([9]), host, firstPort, 2000) == 1)
    var buffer = Array<u8>(4)
    const alias = buffer
    const first = net.recvFrom(conn, ref buffer, 2000)
    assert(first != null && first!.n == 4 && first!.host == host && first!.port == firstPort)
    assert(len(buffer) == 4 && (buffer[0] as i64) == 0 && (buffer[1] as i64) == 128)
    assert((buffer[2] as i64) == 255 && (buffer[3] as i64) == 2)
    assert(len(alias) == 4 && (alias[1] as i64) == 0 && (alias[2] as i64) == 0)
    acknowledge(conn, host, secondPort)
    const kept = buffer
    const empty = net.recvFrom(conn, ref buffer, 2000)
    assert(empty != null && empty!.n == 0 && empty!.host == host && empty!.port == secondPort)
    assert(len(buffer) == 0 && (kept[2] as i64) == 255)
    buffer = kept
    assert(net.recvFrom(conn, ref buffer, 10) == null)
    assert(len(buffer) == 4 && (buffer[2] as i64) == 255)
    net.close(conn)
    assert(net.recvFrom(conn, ref buffer) == null && len(buffer) == 4)
    print("udp-received")
}
"""


def send_packets(first, second):
    handshake, client = first.recvfrom(16)
    assert handshake == b"\x09"
    assert first.sendto(bytes([0, 128, 255, 2, 5]), client) == 5
    # Datagram order across the two senders is unspecified. Wait until
    # the receiver has checked the first payload and acknowledged its peer.
    accepted, peer = second.recvfrom(16)
    assert accepted == b"\x0a" and peer == client, (accepted, peer, client)
    assert second.sendto(b"", client) == 0


def main():
    xray, root = (Path(arg).resolve() for arg in sys.argv[1:3])
    host, family = {"4": ("127.0.0.1", socket.AF_INET), "6": ("::1", socket.AF_INET6)}[sys.argv[3]]
    with (TemporaryDirectory(prefix="xray-udp-receive-") as temp,
          socket.socket(family, socket.SOCK_DGRAM) as first,
          socket.socket(family, socket.SOCK_DGRAM) as second,
          ThreadPoolExecutor(max_workers=1) as peer):
        first.bind((host, 0))
        second.bind((host, 0))
        first.settimeout(10)
        second.settimeout(10)
        workspace = Path(temp).resolve()
        stdlib = workspace / "stdlib"
        shutil.copytree(root / "stdlib", stdlib)
        (stdlib / "net/net.xr").write_text(shipped_udp_module(root), encoding="utf-8", newline="\n")
        program = workspace / "main.xr"
        call = f'receive("{host}", {first.getsockname()[1]}, {second.getsockname()[1]})'
        program.write_text(PROGRAM + "observe()\ntry { " + call + " } catch (error) { assert(false) }\n",
                           encoding="utf-8", newline="\n")
        binary = workspace / ("recv.exe" if os.name == "nt" else "recv")
        env = dict(os.environ, NO_COLOR="1", XRAY_STDLIB_PATH=str(stdlib))
        run_product([xray, "build", program, "-o", binary], workspace, env)
        confirm_binary(binary)
        for workers in ("1", "4"):
            for command in ([xray, "run", program], [binary]):
                reply = peer.submit(send_packets, first, second)
                result = run_product(command, workspace, dict(env, XRAY_WORKERS=workers))
                reply.result()
                assert result.stdout == b"udp-received\n" and result.stderr == b"", result
            print(f"IPv{sys.argv[3]} workers={workers} matched on register and native")


if __name__ == "__main__":
    main()
