"""TLS streams against the implementation of this Python."""

from __future__ import annotations

import socket
import ssl
from threading import Event
from time import sleep

from identity import client_context, server_context
from peer import STEP_SECONDS, Checks, accepted, listener, partial, read_to_end, receive, same
from xraytest.tls import alert_reason

CHECKS = Checks()
LARGE = 16 * 1024 * 1024
RETIRED = (ssl.SSLEOFError, ConnectionError)


def secure(server, context, use):
    """Accept one verified connection and hand it to USE."""
    with accepted(server) as raw, context.wrap_socket(raw, server_side=True, suppress_ragged_eofs=False) as stream:
        same(stream.selected_alpn_protocol(), "h2")
        use(stream)


def nothing_more(stream) -> None:
    try:
        same(stream.recv(1), b"")
    except RETIRED:
        pass


@CHECKS.of("net", outcome=("verified", "another name", "another authority"), workers=(1, 4))
def handshake(run, outcome, workers):
    def shake(server):
        try:
            secure(server, server_context(run.folder, ["h2"]), nothing_more)
            seen = "verified"
        except ssl.SSLError as error:
            seen = alert_reason(error)
        same(seen, {"verified": "verified", "another name": "TLS_ALERT_BAD_CERTIFICATE",
                    "another authority": "TLS_ALERT_UNKNOWN_CA"}[outcome])

    name = "bad.xray.test" if outcome == "another name" else "tls.xray.test"
    trusted = "other.pem" if outcome == "another authority" else "ca.pem"
    with listener() as (server, port):
        same(run("handshake", port, name, 5000, workers=workers, peers=(partial(shake, server),),
                 environment={"SSL_CERT_FILE": str(run.folder / trusted)}),
             "0 1\n0\n" if outcome == "verified" else "6 0\n0\n")


@CHECKS.of("net", mode=("deadline", "cancel"), workers=(1, 4))
def silent_peer(run, mode, workers):
    """The peer sends nothing, so only the program can end the handshake."""
    def withhold(server, control):
        with accepted(server) as peer:
            same(peer.recv(8192)[:1], b"\x16")
            control.listen()
            read_to_end(peer)

    with listener() as (server, port), socket.socket() as control:
        control.bind(("127.0.0.1", 0))
        peers = (partial(withhold, server, control),)
        if mode == "cancel":
            same(run("cancel handshake", port, control.getsockname()[1], workers=workers, peers=peers), "2 0\n")
        else:
            same(run("handshake", port, "tls.xray.test", 200, workers=workers, peers=peers), "1 0\n0\n")


@CHECKS.of("net", offer=("h2", "none"))
def protocol(run, offer):
    def answer(server):
        context = server_context(run.folder, ["http/1.1", "h2"] if offer == "h2" else ["http/1.1"])
        with accepted(server) as raw, context.wrap_socket(raw, server_side=True) as stream:
            same(stream.selected_alpn_protocol(), "h2" if offer == "h2" else None)
            same(stream.recv(1), b"!")
            stream.sendall(b"?")

    with listener() as (server, port):
        same(run("protocol", port, workers=4, peers=(partial(answer, server),)), f"{offer}\ntrue 2\n")


@CHECKS.of("net", workers=(1, 4))
def read(run, workers):
    def send(stream):
        stream.sendall(bytes([255, 128, 0, 65, 66, 0]))
        try:
            stream.unwrap().close()
            raise AssertionError("the program answered the end of the stream")
        except RETIRED:
            pass

    with listener() as (server, port):
        same(run("tls read", port, workers=workers,
                 peers=(partial(secure, server, server_context(run.folder, ["h2"]), send),)),
             "1\n[255, 128, 0, 65] 19 [66, 0]\n0 0\ntrue 2 0\n")


@CHECKS.of("net", mode=("timeout", "truncated", "cancel"), workers=(1, 4))
def failing_read(run, mode, workers):
    def withhold(stream):
        if mode == "truncated":
            with socket.socket(fileno=stream.detach()) as raw:
                raw.settimeout(STEP_SECONDS)
                raw.shutdown(socket.SHUT_WR)
                read_to_end(raw)
            return
        if mode == "cancel":
            stream.sendall(b"\x5a")
        nothing_more(stream)

    with listener() as (server, port):
        same(run("failing tls read", port, mode, workers=workers,
                 peers=(partial(secure, server, server_context(run.folder, ["h2"]), withhold),)),
             {"timeout": "true 1\ntrue 2\n0 0\n", "truncated": "true 6\ntrue 2\n0 0\n", "cancel": "90\n2 0\n"}[mode])


@CHECKS.of("net", mode=("complete", "timeout", "cancel"))
def write(run, mode):
    settled = Event()
    received = []

    def take(stream):
        if mode == "cancel":
            received.append(receive(stream, 1))
        if mode != "complete":
            assert settled.wait(STEP_SECONDS)
        try:
            while chunk := stream.recv(65536):
                received.append(chunk)
        except (ssl.SSLEOFError, ConnectionResetError):
            pass

    with listener(receive_buffer=65536) as (server, port):
        arguments = ("cancel tls write", port)
        if mode != "cancel":
            arguments = ("tls write", port, 200 if mode == "timeout" else 0)
        output = run(*arguments, workers=1, ended=settled,
                     peers=(partial(secure, server, server_context(run.folder, ["h2"]), take),))
    data = b"".join(received)
    same(data.count(165), len(data))
    if mode == "cancel":
        same(output, "2 0\n")
        assert 1 < len(data) < LARGE, len(data)
    else:
        same(output, f"{len(data)} {1 if mode == 'timeout' else 0}\n-1 2\n")
        assert 0 < len(data) < LARGE if mode == "timeout" else len(data) == LARGE, len(data)


@CHECKS.of("net")
def shutdown(run):
    with listener() as (server, port):
        same(run("tls shutdown", port, workers=1,
                 peers=(partial(secure, server, server_context(run.folder, ["h2"]),
                                lambda stream: same(receive(stream, 4), bytes([255, 128, 0, 65]))),)),
             "false 6 true\n4 0\n")


@CHECKS.of("tls_teardown", operation=("handshake", "read", "write"), end=("cancel", "close"))
def teardown(run, operation, end):
    """Another task ends a connection whose owner waits for the peer."""
    def withhold(data, control):
        with accepted(data) as raw, accepted(control) as controller:
            if operation == "handshake":
                header = receive(raw, 5)
                same(header[:2], b"\x16\x03")
                same(receive(raw, int.from_bytes(header[3:5], "big"))[0], 1)
                stream = raw
            else:
                stream = server_context(run.folder, []).wrap_socket(raw, server_side=True)
            with stream:
                if operation != "handshake":
                    same(receive(stream, 1), b"X" if operation == "read" else b"\0")
                # The peer has seen the first message or the first byte. Send
                # nothing, and let the worker park its read.
                sleep(0.06)
                controller.sendall(b"R")
                if operation == "write":
                    # Take the bytes only after the writer has stopped.
                    same(receive(controller, 1), b"D")
                count = 0
                try:
                    while chunk := stream.recv(65536):
                        assert operation == "write" and chunk == bytes(len(chunk)), chunk[:16]
                        count += len(chunk)
                except (ConnectionResetError, ssl.SSLEOFError):
                    pass
                assert count + 1 < LARGE, count

    with listener(receive_buffer=65536 if operation == "write" else 0) as (data, port), \
            listener() as (control, control_port):
        same(run(operation, end, port, control_port, workers=2, peers=(partial(withhold, data, control),)),
             "true\ntrue\n2\ntrue\ntrue\n0\n0\n")


def published_port(signal) -> int:
    with accepted(signal) as control:
        return int.from_bytes(receive(control, 2), "big")


@CHECKS.of("tls_server", mode=("success", "reject", "timeout"))
def server(run, mode):
    """The program is the server and asks its peer for a certificate."""
    def dial(signal):
        port = published_port(signal)
        if mode == "timeout":
            with socket.create_connection(("127.0.0.1", port), 30) as raw:
                same(raw.recv(1), b"")
            return
        if mode == "reject":
            context = client_context(run.folder)
            context.maximum_version = ssl.TLSVersion.TLSv1_2
            with socket.create_connection(("127.0.0.1", port), 30) as raw:
                try:
                    context.wrap_socket(raw, server_hostname="tls.xray.test").close()
                except ssl.SSLError as error:
                    same(alert_reason(error), "TLS_ALERT_HANDSHAKE_FAILURE")
                else:
                    raise AssertionError("the server accepted a peer without a certificate")
        context = client_context(run.folder, certificate=True)
        with socket.create_connection(("127.0.0.1", port), 30) as raw, \
                context.wrap_socket(raw, server_hostname="tls.xray.test") as stream:
            same(stream.selected_alpn_protocol(), "h2")
            stream.sendall(b"A")
            same(receive(stream, 1), b"I")

    served = "true\nh2\n1\n65\n1\n"
    expected = {"success": served, "reject": "true\nfalse\nfalse\n" + served, "timeout": "false\ntrue\nfalse\n"}
    with listener() as (signal, port):
        output = run(port, 200 if mode == "timeout" else 5000, 2 if mode == "reject" else 1,
                     peers=(partial(dial, signal),))
        same(output, expected[mode] + "0\n")


@CHECKS.of("tls_server_retire", end=("cancel", "close"))
def server_teardown(run, end):
    def withhold(signal):
        with accepted(signal) as control:
            port = int.from_bytes(receive(control, 2), "big")
            context = client_context(run.folder)
            context.maximum_version = ssl.TLSVersion.TLSv1_2
            outgoing = ssl.MemoryBIO()
            client = context.wrap_bio(ssl.MemoryBIO(), outgoing, server_hostname="tls.xray.test")
            try:
                client.do_handshake()
            except ssl.SSLWantReadError:
                pass
            with socket.create_connection(("127.0.0.1", port), 30) as raw:
                raw.sendall(outgoing.read())
                header = receive(raw, 5)
                assert header[0] == 22 and receive(raw, int.from_bytes(header[3:5], "big"))[0] == 2
                # The server sent its first message. Send nothing more, so that the
                # owner of the socket still waits for the handshake.
                control.sendall(b"R")
                read_to_end(raw)

    with listener() as (signal, port):
        same(run(port, end, peers=(partial(withhold, signal),)), f"true\n{2 if end == 'cancel' else 42}\ntrue\n0\n")
