"""Answer one HTTP/2 request with legal and illegal frame sequences and check both ends."""
import os
from pathlib import Path
import socket
from struct import pack
import sys
from tempfile import TemporaryDirectory
from threading import Thread

from test_lir_cli_http2_request import frame, read_frame, read_request
from test_lir_cli_net_connect import run_product
from test_lir_cli_net_tcp_read import confirm_binary
from test_lir_cli_net_tls_transfer import listen
from xraytest.build_limits import MODULE_BUILD_SECONDS
from xraytest.library_probe import library_probe

DATA, HEADERS, RESET, PING, GOAWAY, WINDOW, CONTINUATION = 0, 1, 3, 6, 7, 8, 9
END, END_HEADERS, PADDED, PRIORITY = 1, 4, 8, 0x20
PROTOCOL, FLOW, SIZE, COMPRESSION, CALM = 1, 3, 6, 9, 11
OK = b"\x88"  # :status 200 is entry 8 of the static table


def text(value):
    size = len(value)
    if size < 127:
        return bytes((size,)) + value
    out, rest = bytearray((127,)), size - 127
    while rest >= 128:
        out.append(rest & 127 | 128)
        rest >>= 7
    out.append(rest)
    return bytes(out) + value


def field(name, value):
    return b"\0" + text(name) + text(value)


def status(code):
    return b"\x08" + text(code)  # the name of entry 8 with a value of its own


def head(block, flags=END_HEADERS, kind=HEADERS):
    return frame(kind, flags, 1, block)


def reset(code):
    return RESET, 0, 1, pack(">I", code)


def goaway(code):
    return GOAWAY, 0, 0, pack(">II", 0, code)


BODY = frame(DATA, END, 1, b"body")
PART = head(OK) + frame(DATA, 0, 1, b"part")
LONG = OK + field(b"x-long", b"v" * 40000) + field(b"x-last", b"end")

# Frames the peer sends, what the program prints, and the frame that must
# reach the peer before the connection ends. RFC 9113 names each error.
CASES = [
    # A stream is complete only when END_STREAM arrived (8.1).
    (head(OK) + BODY, "200  0 body", None),
    (head(OK) + BODY + frame(RESET, 0, 1, pack(">I", 0)), "200  0 body", None),
    (PART + frame(RESET, 0, 1, pack(">I", 0)), "ConnectionFailed", None),
    (PART + frame(RESET, 0, 1, pack(">I", 8)), "ConnectionFailed", None),
    (PART + frame(GOAWAY, 0, 0, pack(">II", 0, 0)), "ConnectionFailed", None),
    (PART + frame(WINDOW, 0, 1, pack(">I", 0)), "FramingError", reset(PROTOCOL)),
    # Interim responses are not the response, and trailers are not its head.
    (head(status(b"103") + field(b"link", b"</a>")) + head(status(b"100")) +
     head(OK + field(b"x-proof", b"one")) + BODY, "200 x-proof 3 body", None),
    (PART + head(field(b"x-sum", b"9"), END | END_HEADERS), "200  0 part", None),
    (head(status(b"100"), END | END_HEADERS), "ProtocolError", reset(PROTOCOL)),
    (head(status(b"101")), "ProtocolError", reset(PROTOCOL)),
    (PART + head(field(b"x-sum", b"9")), "ProtocolError", reset(PROTOCOL)),
    # A block may be split anywhere, and nothing may stand between its parts (4.3).
    (head(LONG[:16384], 0) + head(LONG[16384:32768], 0, CONTINUATION) +
     head(LONG[32768:], END_HEADERS, CONTINUATION) + BODY, "200 x-long,x-last 40003 body", None),
    (head(OK, END) + head(b"", END_HEADERS, CONTINUATION), "200  0 ", None),
    (head(OK, 0) + frame(PING, 0, 0, bytes(8)), "FramingError", goaway(PROTOCOL)),
    (head(OK, 0) + frame(CONTINUATION, END_HEADERS, 3), "FramingError", goaway(PROTOCOL)),
    (head(OK, END_HEADERS, CONTINUATION), "FramingError", goaway(PROTOCOL)),
    (head(OK + field(b"x-long", b"v" * 16000), 0) + head(b"v" * 16384, 0, CONTINUATION) * 4,
     "ProtocolError", goaway(CALM)),
    # Malformed responses (8.1.1).
    (frame(DATA, 0, 1, b"early"), "ProtocolError", reset(PROTOCOL)),
    (head(field(b"x-proof", b"one")), "ProtocolError", reset(PROTOCOL)),
    (head(field(b"x-proof", b"one") + OK), "ProtocolError", reset(PROTOCOL)),
    (head(OK + OK), "ProtocolError", reset(PROTOCOL)),
    (head(status(b"20")), "ProtocolError", reset(PROTOCOL)),
    (head(OK + field(b":path", b"/")), "ProtocolError", reset(PROTOCOL)),
    (PART + head(OK, END | END_HEADERS), "ProtocolError", reset(PROTOCOL)),
    (head(OK + field(b"X-Proof", b"one")), "ProtocolError", reset(PROTOCOL)),
    (head(OK + field(b"x-proof", b"one\r\nx-more: two")), "ProtocolError", reset(PROTOCOL)),
    # Fields of an HTTP/1 connection have no place in a message (8.2.2).
    (head(OK + field(b"connection", b"close")), "ProtocolError", reset(PROTOCOL)),
    (head(OK + field(b"transfer-encoding", b"chunked")), "ProtocolError", reset(PROTOCOL)),
    (PART + head(field(b"keep-alive", b"timeout=5"), END | END_HEADERS), "ProtocolError", reset(PROTOCOL)),
    # The last frame of the stream needs no room behind it (6.9).
    (head(OK) + frame(DATA, 0, 1, b"a" * 16384) * 2 + frame(DATA, END, 1, b"a" * 16384),
     "200  0 " + "a" * 49152, None),
    # Only stream 1 exists: this client opened no other and allows no push.
    (head(OK) + frame(HEADERS, END_HEADERS, 3, OK), "FramingError", goaway(PROTOCOL)),
    (head(OK) + frame(DATA, 0, 2, b"x"), "FramingError", goaway(PROTOCOL)),
    # The nine bytes of a header are enough to refuse the frame (4.2).
    (frame(DATA, 0, 1, bytes(16385))[:9], "FramingError", goaway(SIZE)),
    (frame(PING, 0, 0, bytes(9))[:9], "FramingError", goaway(SIZE)),
    # Every refusal says why before the connection ends (5.4.1).
    (head(OK) + frame(DATA, PADDED, 1, b"\x05four"), "FramingError", goaway(PROTOCOL)),
    (head(OK) + frame(DATA, PADDED, 1), "FramingError", goaway(SIZE)),
    (frame(HEADERS, END_HEADERS | PRIORITY, 1, bytes(3)), "FramingError", goaway(SIZE)),
    # A change of the table size starts a block (RFC 7541, 4.2).
    (head(b"\x20" + OK) + BODY, "200  0 body", None),
    (head(OK + b"\x20"), "CompressionError", goaway(COMPRESSION)),
]


def answer(tcp, frames, last):
    tcp.settimeout(8)
    assert read_request(tcp) == b""
    tcp.sendall(frames)
    got = []
    try:
        while tcp.recv(1, socket.MSG_PEEK):
            got.append(read_frame(tcp))
    except ConnectionResetError:
        pass  # The client closed with some of the frames unread.
    # A PING or SETTINGS answer may precede the reason; nothing may follow it.
    got = [item for item in got if item != (4, 1, 0, b"")]
    assert got == ([] if last is None else [last]), got


def serve(peer, outcomes):
    for index, (frames, _, last) in enumerate(CASES):
        try:
            with peer.accept()[0] as tcp:
                answer(tcp, frames, last)
            outcomes.append("ok")
        except Exception as exc:
            outcomes.append(f"case {index}: {exc!r}")


def main():
    cli, root = (Path(path).resolve() for path in sys.argv[1:])
    # Keep Exchange private and run the whole module without rewriting it.
    module = (root / "stdlib/http2/http2.xr").read_bytes()
    fixture = (root / "tests/fixtures/lir_cli/http2_frames/exchange.xr").read_bytes()
    want = "".join(line + "\n" for _, line, _ in CASES).encode()
    with TemporaryDirectory(prefix="xray-http2-frames-") as tmp, socket.socket() as peer:
        workspace = Path(tmp)
        env = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
        program = library_probe(workspace, "client", module, f"const peerPort = {listen(peer, 30)}\n"
                                f"const exchanges = {len(CASES)}\n".encode() + fixture)
        exe = workspace / ("client.exe" if os.name == "nt" else "client")
        run_product([cli, "build", "--native", program, "-o", exe], workspace, env, MODULE_BUILD_SECONDS)
        confirm_binary(exe)
        for command in ([cli, "run", program], [exe]):
            outcomes = []
            server = Thread(target=serve, args=(peer, outcomes), daemon=True)
            server.start()
            result = run_product(command, workspace, env)
            server.join(15)
            differs = [f"case {index}: {got!r}, want {line!r}" for index, (got, line)
                       in enumerate(zip(result.stdout.decode().splitlines(), want.decode().splitlines()))
                       if got != line]
            assert outcomes == ["ok"] * len(CASES) and not differs, "\n".join(outcomes + differs)
            assert result.stdout == want and not result.stderr, result


if __name__ == "__main__":
    main()
