"""Exercise the HTTP/1.1 client and server roles against an independent loopback peer."""
import os
from pathlib import Path
import socket
import sys
from tempfile import TemporaryDirectory
from threading import Thread
import time

from test_lir_cli_net_connect import run_product
from test_lir_cli_net_tcp_read import confirm_binary
from test_lir_cli_net_tls_transfer import listen
from xraytest.build_limits import MODULE_BUILD_SECONDS
from xraytest.proc import scaled_timeout

PIECES = 40000
MANY = bytes(i % 251 for i in range(PIECES * 16))
# What one request of the product may take, and one step of this peer.
REQUEST_SECONDS = scaled_timeout(20)
STEP_SECONDS = scaled_timeout(8)


def read_message(sock, buffered=b""):
    """One request or response head with a body framed by Content-Length."""
    data = bytearray(buffered)
    while b"\r\n\r\n" not in data:
        part = sock.recv(65536)
        assert part and len(data) < 65536, bytes(data)
        data.extend(part)
    head, _, rest = bytes(data).partition(b"\r\n\r\n")
    start, *lines = head.decode("ascii").split("\r\n")
    fields = [tuple(part.strip() for part in line.split(":", 1)) for line in lines]
    fields = [(name.lower(), value) for name, value in fields]
    assert len({name for name, _ in fields}) == len(fields), fields
    return start, dict(fields), rest


def read_body(sock, fields, rest):
    length = int(fields.get("content-length", "0"))
    data = bytearray(rest)
    while len(data) < length:
        part = sock.recv(65536)
        assert part
        data.extend(part)
    return bytes(data[:length]), bytes(data[length:])


def slowly(sock, *parts):
    sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    for part in parts:
        sock.sendall(part)
        time.sleep(0.002)


def closed_by_client(sock):
    # A refused body is reported at once, not when the peer closes or at the deadline.
    start = time.monotonic()
    try:
        assert sock.recv(1) == b""
    except ConnectionResetError:
        pass
    assert time.monotonic() - start < REQUEST_SECONDS * 0.3


def ok(body=b"ok"):
    return b"HTTP/1.1 200 OK\r\nContent-Length: %d\r\n\r\n%s" % (len(body), body)


def redirect(status, location):
    return f"HTTP/1.1 {status} Moved\r\nLocation: {location}\r\nContent-Length: 0\r\n\r\n".encode()


CHUNKED = b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"


def client_peer(first, second):
    ports = [sock.getsockname()[1] for sock in (first, second)]
    hosts = [f"127.0.0.1:{port}" for port in ports]

    def turn(listener, line, body, answer, *, sent, absent=(), after=None):
        with listener.accept()[0] as sock:
            sock.settimeout(STEP_SECONDS)
            start, fields, rest = read_message(sock)
            assert start == line + " HTTP/1.1", start
            assert read_body(sock, fields, rest) == (body, b"")
            assert fields["connection"] == "close", fields
            assert fields["host"] == hosts[0 if listener is first else 1], fields
            for name, value in sent.items():
                assert fields.get(name) == value, (line, name, fields)
            for name in absent:
                assert name not in fields, (line, name, fields)
            try:
                slowly(sock, *(answer if isinstance(answer, tuple) else (answer,)))
            except (BrokenPipeError, ConnectionResetError):
                assert after, line  # only a refused answer may be cut short
            if after:
                after(sock)

    secret = {"cookie": "sid=secret", "authorization": "Bearer token", "x-trace": "kept"}
    content = {"content-type": "text/plain", "content-language": "en", "content-length": "3"}
    # A redirect to another port is another origin.
    turn(first, "GET /start", b"", redirect(302, f"http://{hosts[1]}/next"), sent=secret)
    turn(second, "GET /next", b"", ok(b"b"), sent={"x-trace": "kept"}, absent=("cookie", "authorization"))
    turn(first, "POST /form", b"a=1", redirect(301, "/page"), sent=secret | content)
    turn(first, "GET /page", b"", ok(b"page"), sent=secret, absent=tuple(content))
    turn(first, "POST /keep", b"a=1", redirect(307, f"http://{hosts[1]}/kept"), sent=secret | content)
    turn(second, "POST /kept", b"a=1", ok(b"kept"), sent=content, absent=("cookie", "authorization"))
    turn(first, "GET /plain", b"", ok(), sent={}, absent=("content-length", "transfer-encoding"))
    turn(first, "POST /plain", b"", ok(), sent={"content-length": "0"})
    turn(first, "DELETE /plain", b"", ok(), sent={}, absent=("content-length",))
    turn(first, "GET /interim", b"", (b"HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 103 Early Hints\r\nLink: </a>\r\n",
                                      b"\r\n", b"HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nfinal"), sent={})
    turn(first, "GET /switching", b"", b"HTTP/1.1 101 Switching Protocols\r\nUpgrade: x\r\n\r\nraw", sent={})
    turn(first, "HEAD /head", b"", b"HTTP/1.1 200 OK\r\nContent-Length: 50\r\n\r\n", sent={})
    turn(first, "GET /none", b"", b"HTTP/1.1 204 No Content\r\n\r\n", sent={})
    wire = CHUNKED + b"4;name=value\r\nWiki\r\n00005\r\npedia\r\nB\r\n\r\n in\r\n\r\nch\r\n0\r\nX-End: 1\r\n\r\n"
    turn(first, "GET /dribble", b"", tuple(wire[i:i + 1] for i in range(len(wire))), sent={})
    turn(first, "GET /bad-size", b"", CHUNKED + b"zz\r\nabc\r\n", sent={}, after=closed_by_client)
    turn(first, "GET /bad-end", b"", CHUNKED + b"3\r\nabcd\r\n", sent={}, after=closed_by_client)
    turn(first, "GET /endless", b"", CHUNKED + b"1;" + b"x" * 70000, sent={}, after=closed_by_client)
    turn(first, "GET /short", b"", b"HTTP/1.1 200 OK\r\nContent-Length: 9\r\n\r\nshort", sent={})
    turn(first, "GET /short-chunk", b"", CHUNKED + b"5\r\nabc", sent={})
    turn(first, "GET /close", b"", b"HTTP/1.1 200 OK\r\n\r\nto the end", sent={})
    # Decoding again from the first chunk after every read would take minutes here.
    pieces = b"".join(b"10\r\n" + MANY[i:i + 16] + b"\r\n" for i in range(0, len(MANY), 16))
    turn(first, "GET /many", b"", CHUNKED + pieces + b"0\r\n\r\n", sent={})


def server_peer(listener):
    def answers(sock, wire, *expected, closes=False):
        slowly(sock, *(wire if isinstance(wire, tuple) else (wire,)))
        rest = b""
        for status, body, fields in expected:
            start, got, rest = read_message(sock, rest)
            assert start.split(" ", 2)[1] == str(status), start
            if body is not None:
                content, rest = read_body(sock, got, rest)
                assert content == body, content
            for name, value in fields.items():
                assert got.get(name) == value, (name, got)
        assert rest == b"", rest
        if closes:
            assert sock.recv(1) == b""

    host = b"Host: a.test\r\n"
    text = "text/plain; charset=utf-8"
    absent = {"content-length": None, "content-type": None}
    with listener.accept()[0] as sock:
        sock.settimeout(STEP_SECONDS)
        answers(sock, b"GET /hello HTTP/1.1\r\n" + host + b"\r\n", (200, b"hello", {"content-type": text}))
        # Any body after the answers to HEAD would be read as the next head.
        answers(sock, b"".join(b"HEAD %s HTTP/1.1\r\n%s\r\n" % (path, host) for path in (b"/hello", b"/page", b"/none"))
                + b"GET /page HTTP/1.1\r\n" + host + b"\r\n",
                (200, None, {"content-length": "5", "content-type": text}), (200, None, {"content-length": "4"}),
                (404, None, {"content-length": "9"}), (200, b"page", {}))
        answers(sock, b"GET /empty HTTP/1.1\r\n" + host + b"\r\nGET /nothing HTTP/1.1\r\n" + host + b"\r\n"
                b"GET /hello HTTP/1.1\r\n" + host + b"\r\n",
                (204, None, absent), (204, None, {"content-length": None}), (200, b"hello", {}))
        wire = (b"POST /echo HTTP/1.1\r\n" + host + b"Transfer-Encoding: chunked\r\n\r\n"
                b"3\r\n\x00\xff\r\r\n2;a=b\r\n\n!\r\n0\r\nX-End: 1\r\n\r\n"
                b"POST /echo HTTP/1.1\r\n" + host + b"Content-Length: 4\r\n\r\nbody")
        answers(sock, tuple(wire[i:i + 1] for i in range(len(wire))),
                (200, b"\x00\xff\r\n!", {}), (200, b"body", {}))
        answers(sock, wire, (200, b"\x00\xff\r\n!", {}), (200, b"body", {}))
    refused = (
        (400, b"GET /hello HTTP/1.1\r\n\r\n"),
        (400, b"GET /hello HTTP/1.1\r\n" + host + b"Host: b.test\r\n\r\n"),
        (400, b"POST /echo HTTP/1.1\r\n" + host + b"Transfer-Encoding: chunked\r\n\r\nzz\r\n"),
        (400, b"POST /echo HTTP/1.1\r\n" + host + b"Transfer-Encoding: chunked\r\n\r\n1\r\nabc"),
        (413, b"POST /echo HTTP/1.1\r\n" + host + b"Transfer-Encoding: chunked\r\n\r\n100001\r\n"),
    )
    for status, wire in refused:
        with listener.accept()[0] as sock:
            sock.settimeout(STEP_SECONDS)
            answers(sock, wire, (status, b"Bad Request" if status == 400 else b"Payload Too Large",
                                 {"connection": "close"}), closes=True)
    return 1 + len(refused)


SERVER_ROUNDS = 6
EXPECTED = b"""other origin: 200 [b]
post to page: 200 [page]
post again: 200 [kept]
plain get: 200 [ok]
empty post: 200 [ok]
empty delete: 200 [ok]
interim: 200 [final]
switching: 101 []
head: 200 []
no content: 204 []
dribble: 200 [Wikipedia\r\n in\r\n\r\nch]
bad size: invalid chunked body
bad end: invalid chunked body
endless size: invalid chunked body
short: connection closed before the response ended
short chunk: connection closed before the response ended
until close: 200 [to the end]
""" + b"many: 200 %d %d\nserved true\n" % (len(MANY), sum(MANY)) + b"served false\n" * (SERVER_ROUNDS - 1)


def serve(first, second, outcome):
    try:
        client_peer(first, second)
        assert server_peer(second) == SERVER_ROUNDS
        outcome.append("done")
    except Exception as exc:
        import traceback
        outcome.append("".join(traceback.format_exception(exc)))


def main():
    cli, root = (Path(path).resolve() for path in sys.argv[1:])
    module = (root / "stdlib/http/http.xr").read_bytes()
    fixture = (root / "tests/fixtures/lir_cli/http1_exchange/exchange.xr").read_bytes()
    with TemporaryDirectory(prefix="xray-http1-") as tmp, socket.socket() as first, socket.socket() as second:
        workspace = Path(tmp)
        env = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
        ports = (f"\nconst firstPort = {listen(first, 20)}\nconst secondPort = {listen(second, 20)}\n"
                 f"const serverRounds = {SERVER_ROUNDS}\nconst requestMs = {int(REQUEST_SECONDS * 1000)}\n")
        program = workspace / "exchange.xr"
        program.write_bytes(module + ports.encode() + fixture)
        exe = workspace / ("exchange.exe" if os.name == "nt" else "exchange")
        run_product([cli, "build", "--native", program, "-o", exe], workspace, env, MODULE_BUILD_SECONDS)
        confirm_binary(exe)
        for command in ([cli, "run", program], [exe]):
            outcome = []
            peer = Thread(target=serve, args=(first, second, outcome), daemon=True)
            peer.start()
            try:
                result = run_product(command, workspace, env)
            finally:
                peer.join(25)
                assert outcome == ["done"], "".join(outcome)
            assert result.stdout == EXPECTED and not result.stderr, result


if __name__ == "__main__":
    main()
