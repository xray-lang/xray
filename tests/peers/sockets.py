"""Plain TCP and UDP against sockets of this process."""

from __future__ import annotations

import errno
import os
import socket
from threading import Event
from time import sleep

from peer import (STEP_SECONDS, Checks, accepted, free_port, ipv6_loopback, listener, partial, read_to_end, receive,
                  reset_on_close, same)

CHECKS = Checks()
LARGE = 16 * 1024 * 1024
WIRE = bytes([255, 128, 0, 65, 66, 0])
FAMILIES = [("127.0.0.1", socket.AF_INET)] + ([("::1", socket.AF_INET6)] if ipv6_loopback() else [])
IPV6 = int(len(FAMILIES) == 2)


@CHECKS.of("net")
def connect(run):
    def gone(server):
        for _ in range(2):
            with accepted(server) as peer:
                same(peer.recv(1), b"")

    refused = free_port()
    with listener() as (server, port):
        life = "true 1\ntrue\n0\ntrue 0\n0\n"
        same(run("connect", port, refused, IPV6, peers=(partial(gone, server),)),
             "0\n4\n8\n1\n0 1\n0\n0\n" + 2 * life)


@CHECKS.of("net")
def accept(run):
    one = "true\n0\ntrue\n3\ntrue\n0\n" + "true\n" * 6 + "0\n"
    # The single worker enters accept before the parent can act on the published port.
    same(run("accept", IPV6, workers=1), one * len(FAMILIES) + "37\n1\n2 true 0\nerrors\n")


@CHECKS.of("net", workers=(1, 4))
def read(run, workers):
    def send(server):
        with accepted(server) as peer:
            peer.sendall(WIRE)
            peer.shutdown(socket.SHUT_WR)
            same(peer.recv(1), b"")

    with listener() as (server, port):
        same(run("read", port, workers=workers, peers=(partial(send, server),)),
             "1\n[255, 128, 0, 65, 66, 0] 19\ntrue true 2 0\n")


@CHECKS.of("net", mode=("timeout", "reset", "cancel"), workers=(1, 4))
def failing_read(run, mode, workers):
    def withhold(server):
        with accepted(server) as peer:
            if mode == "reset":
                with accepted(server) as signal:
                    same(signal.recv(1), b"")
                reset_on_close(peer)
                return
            if mode == "cancel":
                peer.sendall(b"\x5a")
            same(peer.recv(1), b"")

    with listener() as (server, port):
        same(run("failing read", port, mode, workers=workers, peers=(partial(withhold, server),)),
             {"timeout": "true 1\n0 0\n", "reset": "true 3\n0 0\n", "cancel": "90\n2 0\n"}[mode])


@CHECKS.of("net")
def write(run):
    def take(server):
        with accepted(server) as peer:
            same(read_to_end(peer), WIRE)

    with listener() as (server, port):
        same(run("write", port, workers=1, peers=(partial(take, server),)), "6\n0 0\n-1 2\n")


@CHECKS.of("net", mode=("write to full peer", "write snapshot", "cancel write"))
def large_write(run, mode):
    settled = Event()
    received = []

    def take(server):
        with accepted(server) as peer:
            if mode == "write snapshot":
                # The writer has to wait for room several times.
                receive(peer, 1)
                sleep(0.05)
                received.append(b"\xa5")
            else:
                assert settled.wait(STEP_SECONDS)
            received.append(read_to_end(peer))

    with listener(receive_buffer=65536) as (server, port):
        output = run(mode, port, workers=1, peers=(partial(take, server),), ended=settled)
    data = b"".join(received)
    same(data.count(165), len(data))
    if mode == "write snapshot":
        same((output, len(data)), (f"{LARGE}\n", LARGE))
    elif mode == "cancel write":
        same(output, "2\n")
        assert 0 < len(data) < LARGE, len(data)
    else:
        same(output, f"{len(data)} 1\n")
        assert 0 < len(data) < LARGE, len(data)


@CHECKS.of("net")
def half_close(run):
    def answer(server):
        with accepted(server) as peer:
            same(read_to_end(peer), b"native")
            peer.sendall(WIRE)

    with listener() as (server, port):
        same(run("half close", port, workers=1, peers=(partial(answer, server),)),
             "true 0\n6\nfalse true 0\n-1\n[255, 128, 0, 65, 66, 0] 0\nfalse 2\ntrue 2\n")


@CHECKS.of("net", workers=(1, 4))
def read_into(run, workers):
    def answer(server):
        with accepted(server) as peer:
            same(peer.recv(1), b"!")
            peer.sendall(WIRE + b",")
            peer.shutdown(socket.SHUT_WR)
            same(peer.recv(1), b"")

    with listener() as (server, port):
        same(run("read into", port, workers=workers, peers=(partial(answer, server),)),
             "[255, 128, 0, 65, 66, 0, 44]\n")


@CHECKS.of("net", workers=(1, 4))
def copy(run, workers):
    data = (WIRE + b",") * 529

    def send(server):
        with accepted(server) as peer:
            peer.sendall(data)
            peer.shutdown(socket.SHUT_WR)
            same(peer.recv(1), b"")

    def take(server):
        with accepted(server) as peer:
            same(read_to_end(peer), data)

    with listener() as (source, first), listener() as (target, second):
        same(run("copy", first, second, workers=workers, peers=(partial(send, source), partial(take, target))),
             f"{len(data)}\n")


@CHECKS.of("net", workers=(1, 4))
def host_errors(run, workers):
    def reset(server):
        with accepted(server) as peer:
            same(peer.recv(1), b"!")
            peer.sendall(b"Z")
            same(peer.recv(1), b"?")
            reset_on_close(peer)

    code = errno.WSAECONNRESET if os.name == "nt" else errno.ECONNRESET
    with listener() as (server, port):
        same(run("host errors", port, workers=workers, peers=(partial(reset, server),)),
             f"0\n0\n{code}\n{code}\n0\n0\n0\n")


def datagrams(host: str, family: int) -> socket.socket:
    sock = socket.socket(family, socket.SOCK_DGRAM)
    sock.bind((host, 0))
    sock.settimeout(STEP_SECONDS)
    return sock


@CHECKS.of("net", workers=(1, 4))
def datagram_bind(run, workers):
    # The number stays taken for TCP, which says nothing about UDP.
    port = free_port()
    with socket.create_server(("127.0.0.1", port)), datagrams(*FAMILIES[0]) as held:
        same(run("datagram bind", port, held.getsockname()[1], IPV6, workers=workers),
             "datagram-bind\nmulticast-bind\n")


@CHECKS.of("net", family=range(len(FAMILIES)))
def datagram_send(run, family):
    host = FAMILIES[family][0]
    with datagrams(*FAMILIES[family]) as sock:
        same(run("datagram send", sock.getsockname()[1], host), "datagram-send\n")
        payload, source = sock.recvfrom(64)
        empty, again = sock.recvfrom(64)
        same((payload, empty, source[0], again), (b"\x00\x80\xff*", b"", host, source))


@CHECKS.of("net", family=range(len(FAMILIES)), workers=(1, 4))
def datagram_receive(run, family, workers):
    host = FAMILIES[family][0]

    def send(first, second):
        greeting, client = first.recvfrom(16)
        same(greeting, b"\x09")
        first.sendto(bytes([0, 128, 255, 2, 5]), client)
        # Datagrams of two senders have no order. Wait until the program has
        # checked the first one and has answered the other socket.
        same(second.recvfrom(16), (b"\x0a", client))
        second.sendto(b"", client)

    with datagrams(*FAMILIES[family]) as first, datagrams(*FAMILIES[family]) as second:
        same(run("datagram receive", host, first.getsockname()[1], second.getsockname()[1], workers=workers,
                 peers=(partial(send, first, second),)), "datagram-receive\n")
