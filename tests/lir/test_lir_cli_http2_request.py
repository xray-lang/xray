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


def frame(kind, flags, stream, payload=b""):
    return (len(payload).to_bytes(3, "big") + bytes((kind, flags))
            + stream.to_bytes(4, "big") + payload)


def read_request(tls):
    assert receive(tls, 24) == b"PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n"
    tls.sendall(frame(4, 0, 0))
    headers = False
    body = bytearray()
    while True:
        header = receive(tls, 9)
        size = int.from_bytes(header[:3], "big")
        kind, flags = header[3:5]
        stream = int.from_bytes(header[5:], "big")
        payload = receive(tls, size)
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
        if kind in (0, 1) and flags & 1:
            assert headers
            return bytes(body)


def serve(peer, control, ctx, outcomes):
    try:
        for body in (b"", b"\0\x07\xff", None):
            with peer.accept()[0] as tcp:
                tcp.settimeout(12)
                with ctx.wrap_socket(tcp, server_side=True) as tls:
                    assert tls.selected_alpn_protocol() == "h2"
                    got = read_request(tls)
                    assert got == (b"" if body is None else body)
                    # Indexed :status 200 and two literal x-proof fields.
                    fields = b"\x88\x00\x07x-proof\x03one\x00\x07x-proof\x03two"
                    tls.sendall(frame(1, 4, 1, fields))
                    if body is None:
                        with control.accept()[0] as signal:
                            signal.sendall(b"R")
                    else:
                        tls.sendall(frame(0, 0, 1, b"Q") + frame(0, 1, 1, b"\0\xff"))
                    while tls.recv(65536):
                        pass
                    outcomes.append(body)
    except Exception as exc:
        outcomes.append(repr(exc))


def main():
    cli, root, identity = map(lambda path: Path(path).resolve(), sys.argv[1:])
    fixture = (root / "tests/fixtures/lir_cli/http2_request/request.xr").read_text(encoding="utf8")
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
        program.write_text(f"const peerPort = {listen(peer)}\nconst controlPort = {listen(control)}\n" + fixture,
                           encoding="utf8")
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
            assert outcomes == [b"", b"\0\x07\xff", None], outcomes
            assert output.stdout == row + row + b"true\n3\n0\n", output.stdout
            assert output.stderr == b"", output.stderr


if __name__ == "__main__":
    main()
