"""HTTP/2 against a peer that reads and writes each frame itself."""

from __future__ import annotations

import socket
import ssl
from struct import pack

from peer import Checks, accepted, listener, partial, receive, same
from identity import server_context

CHECKS = Checks()
TLS_CHECKS = Checks()

# Indexed :status 200 and two literal x-proof fields.
FIELDS = b"\x88\x00\x07x-proof\x03one\x00\x07x-proof\x03two"
UPLOAD = b"A" + bytes(65534) + b"\xff"


def frame(kind, flags, stream, payload=b""):
    return (len(payload).to_bytes(3, "big") + bytes((kind, flags))
            + stream.to_bytes(4, "big") + payload)


def read_frame(tls):
    header = receive(tls, 9)
    size = int.from_bytes(header[:3], "big")
    return header[3], header[4], int.from_bytes(header[5:], "big"), receive(tls, size)


def resume_upload(tls):
    # Grant one stream byte but no connection credit. Response DATA must
    # neither unblock the upload nor trigger a premature WINDOW_UPDATE.
    # PING establishes that the client has processed the preceding frames.
    one = (1).to_bytes(4, "big")
    tls.sendall(frame(8, 0, 1, one) + frame(1, 4, 1, FIELDS) +
                frame(0, 0, 1, b"Q") + frame(6, 0, 0, b"boundary"))
    ack = read_frame(tls)
    if ack == (4, 1, 0, b""):
        ack = read_frame(tls)
    assert ack == (6, 1, 0, b"boundary"), ack
    # The stream had one byte available. Reducing its initial window by
    # two must preserve a debt of one even as connection credit returns.
    initial = b"\x00\x04" + (65533).to_bytes(4, "big")
    tls.sendall(frame(4, 0, 0, initial) + frame(8, 0, 0, one) +
                frame(6, 0, 0, b"negative"))
    ack = read_frame(tls)
    assert ack == (4, 1, 0, b""), ack
    ack = read_frame(tls)
    assert ack == (6, 1, 0, b"negative"), ack
    tls.sendall(frame(8, 0, 1, one) + frame(6, 0, 0, b"now-zero"))
    ack = read_frame(tls)
    assert ack == (6, 1, 0, b"now-zero"), ack
    tls.sendall(frame(8, 0, 1, one))


def finish_response(tls):
    # Upload credit is now zero. Grant the maximum legal connection
    # increment. This must not suppress updates for the *response* bytes.
    # 1 + 16384 + 16384 bytes on the wire, including pad length and padding.
    tls.sendall(frame(8, 0, 0, (2**31 - 1).to_bytes(4, "big")) +
                frame(0, 0, 1, b"\0\xff" + bytes(16382)) +
                frame(0, 8, 1, b"\x01" + bytes(16383)))
    updates = [read_frame(tls), read_frame(tls)]
    assert sorted(updates) == [(8, 0, stream, (32769).to_bytes(4, "big"))
                               for stream in (0, 1)], updates
    tls.sendall(frame(0, 1, 1))


def read_request(tls, pause_at_window=False):
    assert receive(tls, 24) == b"PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n"
    tls.sendall(frame(4, 0, 0))
    headers = False
    body = bytearray()
    while True:
        kind, flags, stream, payload = read_frame(tls)
        if kind == 4:
            assert stream == 0
            if not flags & 1:
                tls.sendall(frame(4, 1, 0))
        elif kind == 1:
            assert stream == 1 and not headers and flags & 4 and payload
            headers = True
        elif kind == 0:
            assert stream == 1 and headers
            body.extend(payload)
            if len(body) == 65535:
                assert not flags & 1
                if pause_at_window:
                    return bytes(body)
                resume_upload(tls)
        if kind in (0, 1) and flags & 1:
            assert headers
            return bytes(body)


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


def scripted(peer):
    """Answer one request with each of the legal and illegal frame sequences."""
    wrong = []
    for index, (frames, _, last) in enumerate(CASES):
        try:
            with accepted(peer) as tcp:
                answer(tcp, frames, last)
        except Exception as error:
            wrong.append(f"case {index}: {error!r}")
    assert not wrong, "\n".join(wrong)


@CHECKS.of("http2")
def frames(run):
    with listener() as (peer, port):
        got = run(port, len(CASES), peers=(partial(scripted, peer),)).splitlines()
    same([(index, line) for index, line in enumerate(got) if line != CASES[index][1]], [])
    same(len(got), len(CASES))


@CHECKS.of("http2")
def flow_control(run):
    def serve(peer):
        with accepted(peer) as tcp:
            same(read_request(tcp), UPLOAD)
            finish_response(tcp)
            same(tcp.recv(1), b"")
        with accepted(peer) as tcp:
            same(read_request(tcp, pause_at_window=True), UPLOAD[:-1])
            # Restore the stream to the maximum with the connection still
            # blocked. The first setting overflows even though the last fits.
            settings = pack(">HIHI", 4, 65536, 4, 65535)
            tcp.sendall(frame(8, 0, 1, (2**31 - 1).to_bytes(4, "big")) + frame(4, 0, 0, settings))
            end = read_frame(tcp)
            if end == (4, 1, 0, b""):
                end = read_frame(tcp)
            same(end, goaway(FLOW))
            same(tcp.recv(1), b"")

    with listener() as (peer, port):
        same(run(port, 0, peers=(partial(serve, peer),)), "ok\n")


@TLS_CHECKS.of("http2_request")
def public_request(run):
    context = server_context(run.folder, ["h2"])
    context.maximum_version = ssl.TLSVersion.TLSv1_2

    def serve(peer, control):
        for body in (b"", b"\0\x07\xff", None, UPLOAD):
            with accepted(peer) as tcp, context.wrap_socket(tcp, server_side=True) as tls:
                same(tls.selected_alpn_protocol(), "h2")
                same(read_request(tls), body or b"")
                if body != UPLOAD:
                    tls.sendall(frame(1, 4, 1, FIELDS))
                if body is None:
                    with accepted(control) as signal:
                        signal.sendall(b"R")
                elif body == UPLOAD:
                    finish_response(tls)
                else:
                    tls.sendall(frame(0, 0, 1, b"Q") + frame(0, 1, 1, b"\0\xff"))
                try:
                    while tls.recv(65536):
                        pass
                except ConnectionError:
                    # The cancelled request leaves without a closing alert.
                    assert body is None

    head = "200\n2\nx-proof\nx-proof\none\ntwo\n"
    with listener() as (peer, port), listener() as (control, control_port):
        same(run(port, control_port, workers=4, environment={"XRAY_SCHEDULER_SEED": "17"},
                 peers=(partial(serve, peer, control),)),
             2 * (head + "3\n81\n0\n255\n") + "true\n2\n0\n" + head + "32767\n81\n0\n255\n0\n")
