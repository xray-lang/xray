"""Speak the cluster protocol to a node from an independent implementation.

The peers here share the secret, except for the ones that try to get in without
it. The program under test only answers questions about what it saw.
"""
from hashlib import sha256
import hmac
import os
from pathlib import Path
from queue import Empty, Queue
import socket
from struct import pack, unpack
import sys
from tempfile import TemporaryDirectory
from threading import Event, Thread
import time

from test_lir_cli_net_connect import run_product
from test_lir_cli_net_tcp_read import confirm_binary
from test_lir_cli_net_tls_transfer import listen, receive
from xraytest.build_limits import MODULE_BUILD_SECONDS

SECRET = b"a shared secret"
VERSION = 7
REQUEST, ACK, DONE, PING, PONG, MESSAGE = 1, 2, 3, 5, 6, 7


def frame(kind, payload):
    return pack(">IB", len(payload) + 1, kind) + payload


def read_frame(tcp):
    size = int.from_bytes(receive(tcp, 4), "big")
    body = receive(tcp, size)
    return body[0], body[1:]


def party(name, nonce, flags=1):
    return bytes((len(name),)) + name + nonce + pack(">I", flags)


def proof(label, dialer, acceptor):
    return hmac.new(SECRET, label + bytes((VERSION,)) + dialer + acceptor, sha256).digest()


def request(tcp, name, nonce):
    """Say hello and return the name, the nonce and the proof of the node."""
    tcp.sendall(frame(REQUEST, bytes((VERSION,)) + party(name, nonce)))
    kind, body = read_frame(tcp)
    assert kind == ACK and body[0] == VERSION, (kind, body)
    size = body[1]
    assert len(body) == 2 + size + 16 + 32 + 4 and body[-4:] == pack(">I", 1), body
    return body[2:2 + size], body[2 + size:18 + size], body[18 + size:50 + size]


def closed(tcp):
    try:
        return tcp.recv(1) == b""
    except ConnectionResetError:
        return True


class Peer:
    """An admitted peer that keeps its heartbeat and collects messages."""

    def __init__(self, tcp):
        self.tcp = tcp
        self.messages = Queue()
        self.beating = Event()
        self.beating.set()
        self.over = Event()
        for work in (self.read, self.beat):
            Thread(target=work, daemon=True).start()

    def read(self):
        try:
            while True:
                kind, body = read_frame(self.tcp)
                if kind == PING:
                    self.tcp.sendall(frame(PONG, body))
                elif kind != PONG:
                    self.messages.put((kind, body))
        except (AssertionError, OSError):
            self.over.set()

    def ping(self):
        self.tcp.sendall(frame(PING, pack(">Q", int(time.monotonic() * 1000))))

    def beat(self):
        while not self.over.wait(0.5):
            if self.beating.is_set():
                try:
                    self.ping()
                except OSError:
                    return

    def send(self, hops, origin, sequence, first, topic=b"t.x"):
        self.tcp.sendall(frame(MESSAGE, message(hops, origin, sequence, first, topic)))

    def expect(self, *fields):
        got = self.messages.get(timeout=10)
        assert got == (MESSAGE, message(*fields)), (got, fields)


def message(hops, origin, sequence, first, topic=b"t.x"):
    return (bytes((hops,)) + origin + pack(">Q", sequence) + bytes((len(topic),)) + topic
            + bytes((first,)) + bytes(63))


def dial(port):
    tcp = socket.create_connection(("127.0.0.1", port), 8)
    tcp.settimeout(8)
    return tcp


def admitted(port, name):
    tcp = dial(port)
    nonce = os.urandom(16)
    theirs, answer, stated = request(tcp, name, nonce)
    sides = party(name, nonce), party(theirs, answer)
    assert theirs == b"node" and stated == proof(b"xray-cluster-ack", *sides)
    tcp.sendall(frame(DONE, proof(b"xray-cluster-done", *sides)))
    return Peer(tcp)


class Node:
    def __init__(self, control):
        self.control = control
        self.lines = control.makefile("r", encoding="utf-8", newline="\n")
        self.port = int(self.lines.readline())

    def ask(self, what):
        self.control.sendall(what)
        return self.lines.readline().rstrip("\n")

    def await_nodes(self, *names, within=10.0):
        until = time.monotonic() + within
        while (got := sorted(self.ask(b"N").split())) != sorted(names):
            assert time.monotonic() < until, (got, names)
            time.sleep(0.05)


def refuse_strangers(node):
    """Nobody gets in without the secret, whatever the node said before."""
    first, second = dial(node.port), dial(node.port)
    _, challenge, stated = request(first, b"mallory", os.urandom(16))
    # Let the node answer its own challenge on another connection.
    _, _, borrowed = request(second, b"mallet", challenge)
    first.sendall(frame(DONE, borrowed))
    assert closed(first)
    # Return the proof of the node to it.
    second.sendall(frame(DONE, borrowed))
    assert closed(second)
    # Open an exchange under the name that the node has.
    third = dial(node.port)
    third.sendall(frame(REQUEST, bytes((VERSION,)) + party(b"node", challenge)))
    assert closed(third)
    assert stated != borrowed and node.ask(b"N") == ""
    for tcp in (first, second, third):
        tcp.close()


def pass_on_once(node, one, two):
    origin = os.urandom(16)
    one.send(3, origin, 1, 1)
    two.expect(2, origin, 1, 1)
    # Copies that came round, then a message that may not travel on.
    two.send(2, origin, 1, 1)
    two.send(1, origin, 1, 1)
    two.send(0, origin, 2, 2)
    two.send(1, origin, 3, 3)
    one.expect(0, origin, 3, 3)
    # A copy that may travel farther than the first is passed on again.
    two.send(9, origin, 1, 1)
    one.expect(8, origin, 1, 1)

    assert node.ask(b"S") == "Accepted"
    kind, body = one.messages.get(timeout=10)
    own, sequence = body[1:17], unpack(">Q", body[17:25])[0]
    assert (kind, body) == (MESSAGE, message(3, own, sequence, 99, b"t.own")), body
    two.expect(3, own, sequence, 99, b"t.own")
    # What the node published itself is not passed on when it comes back.
    one.send(2, own, sequence, 99, b"t.own")
    one.send(1, origin, 4, 4)
    two.expect(0, origin, 4, 4)


def accept_dialer(node, peer, name, label, name_in_proof=None):
    """Answer one join of the node, with a proof made for `label`."""
    node.control.sendall(b"J")
    tcp = peer.accept()[0]
    tcp.settimeout(8)
    kind, body = read_frame(tcp)
    assert kind == REQUEST and body[0] == VERSION and body[1:6] == b"\x04node", body
    nonce = os.urandom(16)
    sides = body[1:], party(name, nonce)
    stated = proof(label, body[1:], party(name_in_proof or name, nonce))
    tcp.sendall(frame(ACK, bytes((VERSION, len(name))) + name + nonce + stated + pack(">I", 1)))
    return tcp, sides


def join_only_the_right_node(node, peer):
    for name, label, claimed in ((b"three", b"xray-cluster-done", None),
                                 (b"three", b"xray-cluster-ack", b"trees"),
                                 (b"node", b"xray-cluster-ack", None)):
        tcp, _ = accept_dialer(node, peer, name, label, claimed)
        assert closed(tcp), name
        assert node.lines.readline() == "false\n"
        tcp.close()
    tcp, sides = accept_dialer(node, peer, b"three", b"xray-cluster-ack")
    assert read_frame(tcp) == (DONE, proof(b"xray-cluster-done", *sides))
    assert node.lines.readline() == "true\n"
    return Peer(tcp)


def drive(control, peer):
    with control.accept()[0] as tcp:
        tcp.settimeout(15)
        node = Node(tcp)
        refuse_strangers(node)
        one = admitted(node.port, b"one")
        node.await_nodes("one")
        two = admitted(node.port, b"two")
        node.await_nodes("one", "two")
        pass_on_once(node, one, two)
        three = join_only_the_right_node(node, peer)
        node.await_nodes("one", "two", "three")

        # The beats taught the node a rhythm of 500 ms. A pause of 2000 ms is
        # far outside of it, but shorter than the configured 3000 ms.
        time.sleep(2.2)
        one.beating.clear()
        one.ping()
        until = time.monotonic() + 2.0
        while time.monotonic() < until:
            assert "one" in node.ask(b"N").split(), "dead before the timeout"
            time.sleep(0.05)
        one.ping()
        # Silence that lasts longer than the timeout is a failure.
        node.await_nodes("two", "three", within=10.0)
        assert one.over.wait(10) and not two.over.is_set() and not three.over.is_set()
        tcp.sendall(b"Q")
        assert two.over.wait(10) and three.over.wait(10)


def main():
    cli, root = (Path(path).resolve() for path in sys.argv[1:])
    fixture = (root / "tests/fixtures/lir_cli/cluster_peers/node.xr").read_text(encoding="utf-8")
    with TemporaryDirectory(prefix="xray-cluster-peers-") as tmp, socket.socket() as control, socket.socket() as peer:
        workspace = Path(tmp)
        env = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
        program = workspace / "node.xr"
        program.write_text(fixture + f"\nconst controlPort = {listen(control, 30)}\n"
                           f"const peerPort = {listen(peer, 30)}\nserve()\n", encoding="utf-8")
        exe = workspace / ("node.exe" if os.name == "nt" else "node")
        run_product([cli, "build", "--native", program, "-o", exe], workspace, env, MODULE_BUILD_SECONDS)
        confirm_binary(exe)
        for command in ([cli, "run", program], [exe]):
            outcomes = Queue()

            def serve():
                try:
                    drive(control, peer)
                    outcomes.put("ok")
                except BaseException as exc:
                    outcomes.put(repr(exc))

            Thread(target=serve, daemon=True).start()
            result = run_product(command, workspace, env)
            try:
                outcome = outcomes.get(timeout=20)
            except Empty:
                outcome = "the peers did not finish"
            assert outcome == "ok", outcome
            assert result.stdout == b"ok\n" and not result.stderr, result


if __name__ == "__main__":
    main()
