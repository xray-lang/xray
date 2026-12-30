"""Check public HTTP/2 request and cancellation against an independent TLS and frame peer."""
import os
from pathlib import Path
import socket
import ssl
import sys
from tempfile import TemporaryDirectory
from threading import Thread

from test_lir_cli_net_connect import run_product
from test_lir_cli_net_tcp_read import confirm_binary
from test_lir_cli_net_tls_transfer import listen, receive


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


def serve(peer, control, ctx, outcomes):
    try:
        for body in (b"", b"\0\x07\xff", None, UPLOAD):
            with peer.accept()[0] as tcp:
                tcp.settimeout(12)
                with ctx.wrap_socket(tcp, server_side=True) as tls:
                    assert tls.selected_alpn_protocol() == "h2"
                    got = read_request(tls)
                    assert got == (b"" if body is None else body)
                    if body != UPLOAD:
                        tls.sendall(frame(1, 4, 1, FIELDS))
                    if body is None:
                        with control.accept()[0] as signal:
                            signal.sendall(b"R")
                    elif body == UPLOAD:
                        finish_response(tls)
                    else:
                        tls.sendall(frame(0, 0, 1, b"Q") + frame(0, 1, 1, b"\0\xff"))
                    while tls.recv(65536):
                        pass
                    outcomes.append(None if body is None else len(body))
    except Exception as exc:
        outcomes.append(repr(exc))


def main():
    cli, root, identity = map(lambda path: Path(path).resolve(), sys.argv[1:])
    fixtures = root / "tests/fixtures/lir_cli/http2_request"
    fixture = (fixtures / "request.xr").read_text(encoding="utf-8")
    fixture += "\n" + (fixtures / "upload.xr").read_text(encoding="utf-8") + "\nprint(runtime.liveHandles())\n"
    with TemporaryDirectory(prefix="xray-http2-request-") as tmp, socket.socket() as peer, socket.socket() as control:
        workspace = Path(tmp)
        env = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), SSL_CERT_FILE=str(workspace / "ca.pem"),
                   XRAY_WORKERS="4", XRAY_SCHEDULER_SEED="17", NO_COLOR="1")
        run_product([identity, "--make-identity"], workspace, env)
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(workspace / "server.pem", workspace / "key.pem")
        ctx.set_alpn_protocols(["h2"])
        ctx.maximum_version = ssl.TLSVersion.TLSv1_2
        program = workspace / "client.xr"
        program.write_text(f"@entry(main)\nconst peerPort = {listen(peer, 30)}\nconst controlPort = {listen(control, 8)}\n" + fixture,
                           encoding="utf-8")
        exe = workspace / ("client.exe" if os.name == "nt" else "client")
        run_product([cli, "build", "--native", program, "-o", exe], workspace, env)
        confirm_binary(exe)
        row = b"200\n2\nx-proof\nx-proof\none\ntwo\n3\n81\n0\n255\n"
        for command in ([cli, "run", program], [exe]):
            outcomes = []
            server = Thread(target=serve, args=(peer, control, ctx, outcomes), daemon=True)
            server.start()
            output = run_product(command, workspace, env)
            server.join(15)
            assert outcomes == [0, 3, None, 65536], outcomes
            duplex = b"200\n2\nx-proof\nx-proof\none\ntwo\n32767\n81\n0\n255\n"
            assert output.stdout == row + row + b"true\n3\n0\n" + duplex + b"0\n", output.stdout
            assert output.stderr == b"", output.stderr


if __name__ == "__main__":
    main()
