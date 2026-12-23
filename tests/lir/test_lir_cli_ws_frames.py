"""Exercise both WebSocket framing roles against an independent loopback peer."""
import base64
import hashlib
import os
from pathlib import Path
import socket
import sys
from tempfile import TemporaryDirectory
from threading import Thread

from test_lir_cli_net_connect import run_product
from test_lir_cli_net_tcp_read import confirm_binary
from test_lir_cli_net_tls_transfer import listen, receive
from xraytest.build_limits import MODULE_BUILD_SECONDS


def upgrade(sock, *, size=None, first=b""):
    head = bytearray()
    while b"\r\n\r\n" not in head:
        part = sock.recv(4096)
        assert part and len(head) < 16384
        head.extend(part)
    assert head.startswith(b"GET /proof HTTP/1.1\r\n")
    key, = (line.split(b":", 1)[1].strip() for line in head.split(b"\r\n")
            if line.lower().startswith(b"sec-websocket-key:"))
    assert len(base64.b64decode(key, validate=True)) == 16
    digest = hashlib.sha1(key + b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest()
    response = (b"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                b"Connection: Upgrade\r\nSec-WebSocket-Accept: " + base64.b64encode(digest))
    if size is not None:
        response += b"\r\nX-Pad: "
        response += b"x" * (size - len(response) - 4)
        assert len(response) + 4 == size
    sock.sendall(response + b"\r\n\r\n" + first)


def control(sock, opcode, masked):
    first, second = receive(sock, 2)
    assert first == 0x80 | opcode and bool(second & 128) == masked
    length = second & 127
    assert length <= 125
    key = receive(sock, 4) if masked else bytes(4)
    return bytes(b ^ key[i % 4] for i, b in enumerate(receive(sock, length)))


def served(payload, opcode=8, masked=False):
    key = b"abcd" if masked else b""
    body = bytes(b ^ key[i % 4] for i, b in enumerate(payload)) if masked else payload
    return bytes((0x80 | opcode, (0x80 if masked else 0) | len(body))) + key + body


# What the peer sends, the close payload it gets back, and what the program
# reports. RFC 6455 section 5.5.1 echoes the received code; section 7.4.1 has
# 1007 for text that is not UTF-8. None stands for the end of the stream.
ENDINGS = (
    (served(b"\x03\xe9going"), b"\x03\xe9", "closed: 1001 [going]"),
    (served(b"\x0f\xa1" + "\N{SNOWMAN}".encode()), b"\x0f\xa1", "closed: 4001 [\N{SNOWMAN}]"),
    (served(b""), b"", "closed: 1005 []"),
    (served(b"\x03"), b"\x03\xeaprotocol error", "protocol error: 1002 [protocol error]"),
    (served(b"\x03\xed"), b"\x03\xeaprotocol error", "protocol error: 1002 [protocol error]"),
    (served(b"\x03\xe8\xc3\x28"), b"\x03\xefinvalid utf8", "invalid utf8: 1007 [invalid utf8]"),
    (served(b"\xc3\x28", 1), b"\x03\xefinvalid utf8", "invalid utf8: 1007 [invalid utf8]"),
    (b"\x01\x01\xe2\x80\x02\x82x", b"\x03\xefinvalid utf8", "invalid utf8: 1007 [invalid utf8]"),
    (None, None, "closed: 1006 []"),
)


def end_connections(peer):
    # An odd number of endings, taken twice, meets each one in both roles.
    for index, (wire, answer, _) in enumerate(ENDINGS * 2):
        server = index % 2 == 1  # the program takes the server role
        with peer.accept()[0] as sock:
            sock.settimeout(8)
            if not server:
                upgrade(sock)
            assert control(sock, 9, not server) == b""
            if wire is None:
                sock.shutdown(socket.SHUT_WR)
                assert sock.recv(1) == b""
                continue
            if server and wire[0] & 0x80:
                wire = served(wire[2:], wire[0] & 15, True)
            elif server:
                wire = b"\x01\x81abcd\x83" + b"\x80\x82abcd\xe3\x1a"
            sock.sendall(wire)
            assert control(sock, 8, not server) == answer, (index, wire)
            assert sock.recv(1) == b""
    with peer.accept()[0] as sock:
        sock.settimeout(8)
        upgrade(sock)
        assert control(sock, 8, True) == b"\x0f\xa0" + b"x" * 123


def serve(peer, outcomes):
    # Masking key 'abcd' applied to text 'ok'.
    masked_text = b"\x81\x82abcd\x0e\x09"
    ping = bytes(range(125))
    cases = (
        (True, b"\x01\x01o\x89\x7d" + ping + b"\x80\x01k", 1000),
        (True, masked_text, 1002),
        (True, b"\x81\x03abc", 1009),
        (True, b"\x01\x01a\x80\x02bc", 1009),
        (True, b"\x81\x7e\x00\x01", 1002),  # non-minimal length, no body needed
        (False, masked_text, 1000),
        (False, b"\x81\x02ok", 1002),
    )
    try:
        with peer.accept()[0] as sock:
            sock.settimeout(8)
            upgrade(sock, size=16384)
            assert control(sock, 8, True)[:2] == b"\x03\xe8"
            outcomes.append(1000)
        with peer.accept()[0] as sock:
            sock.settimeout(8)
            upgrade(sock, size=16385)
        # The ping proves that the handshake is complete before the peer
        # sends a missing suffix or a later frame.
        for first, later, size in (
            (b"\x82\x02\x00\xff", b"", None),
            (b"\x81\x02a", b"b", None),
            (b"\x81\x02cd\x81\x02ef", b"\x81\x02gh", 16383),
        ):
            with peer.accept()[0] as sock:
                sock.settimeout(8)
                upgrade(sock, size=size, first=first)
                assert control(sock, 9, True) == b""
                if later:
                    sock.sendall(later)
                assert control(sock, 8, True)[:2] == b"\x03\xe8"
                outcomes.append(1000)
        with peer.accept()[0] as sock:
            sock.settimeout(8)
            assert control(sock, 9, False) == b""
            # Finish the masked "ok", then send a separate masked "hi".
            sock.sendall(b"\x09\x81\x82abcd\x09\x0b")
            assert control(sock, 8, False)[:2] == b"\x03\xe8"
            outcomes.append(1000)
        with peer.accept()[0] as sock:
            sock.settimeout(8)
            # Each application ping opens the next batch. Split the next
            # header or payload across batches, including the upgrade.
            wire = b"".join(bytes((130, 1, i)) for i in range(192))
            start = 4
            upgrade(sock, first=wire[:start])
            for end in (65 * 3 + 2, 129 * 3 + 1, len(wire)):
                assert control(sock, 9, True) == b""
                sock.sendall(wire[start:end])
                start = end
            assert control(sock, 8, True)[:2] == b"\x03\xe8"
            outcomes.append(1000)
        with peer.accept()[0] as sock:
            sock.settimeout(8)
            assert control(sock, 9, False) == b""
            sock.sendall(b"\x82abcd\x0e\x09")
            assert control(sock, 8, False)[:2] == b"\x03\xe8"
            outcomes.append(1000)
        for expected in (1002, 1009):
            with peer.accept()[0] as sock:
                sock.settimeout(8)
                assert control(sock, 9, False) == b""
                assert control(sock, 8, False)[:2] == expected.to_bytes(2, "big")
                outcomes.append(expected)
        for client, wire, expected in cases:
            with peer.accept()[0] as sock:
                sock.settimeout(8)
                if client:
                    upgrade(sock)
                ready = control(sock, 9, client)
                assert ready == b""
                sock.sendall(wire)
                if client and expected == 1000:
                    pong = control(sock, 10, client)
                    assert pong == ping
                close = control(sock, 8, client)
                assert close[:2] == expected.to_bytes(2, "big"), close
                outcomes.append(expected)
        end_connections(peer)
        outcomes.append("ended")
    except Exception as exc:
        outcomes.append(repr(exc))


def exchange_program(root):
    # Both batches share the listening peer and the frame sequence of the base exchange.
    directory = root / "tests/fixtures/lir_cli/ws_frames"
    base = (directory / "exchange.xr").read_text(encoding="utf-8").encode()
    functions = (directory / "batch_functions.xr.inc").read_text(encoding="utf-8").encode()
    declaration = b"fn invalidPrefix("
    position = b"\nbufferedServer()\n"
    assert base.count(declaration) == base.count(position) == 1
    body = base.replace(declaration, functions + b"\n" + declaration)
    return body.replace(position, position + b"receiveBatches()\nbufferedExtendedFrames()\n")


def main():
    cli, root = (Path(path).resolve() for path in sys.argv[1:])
    fixture = exchange_program(root)
    with TemporaryDirectory(prefix="xray-ws-frames-") as tmp, socket.socket() as peer:
        workspace = Path(tmp)
        env = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
        program = workspace / "exchange.xr"
        program.write_bytes(f"const peerPort = {listen(peer, 30)}\nconst endings = {2 * len(ENDINGS)}\n".encode() + fixture)
        exe = workspace / ("exchange.exe" if os.name == "nt" else "exchange")
        run_product([cli, "build", "--native", program, "-o", exe], workspace, env, MODULE_BUILD_SECONDS)
        confirm_binary(exe)
        for command in ([cli, "run", program], [exe]):
            outcomes = []
            server = Thread(target=serve, args=(peer, outcomes), daemon=True)
            server.start()
            result = run_product(command, workspace, env)
            server.join(12)
            assert outcomes == [1000] * 7 + [1002, 1009, 1000, 1002, 1009, 1009, 1002, 1000, 1002, "ended"], outcomes
            expected = (b"0 255\nab\ncd\nef\ngh\nok\nhi\n"
                        b"protocol error\nmessage too large\n"
                        b"ok\nprotocol error\nmessage too large\nmessage too large\n"
                        b"protocol error\nok\nprotocol error\n"
                        + "".join(f"{line}\n" for *_, line in ENDINGS * 2).encode())
            assert result.stdout == expected and not result.stderr, result


if __name__ == "__main__":
    main()
