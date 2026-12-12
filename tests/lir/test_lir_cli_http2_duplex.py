"""Drive the shipped HTTP/2 flow-control state machine on hosts without a TLS SDK."""
import os
from pathlib import Path
import socket
import sys
from tempfile import TemporaryDirectory
from threading import Thread

from test_lir_cli_http2_request import UPLOAD, finish_response, read_request
from test_lir_cli_net_connect import run_product
from test_lir_cli_net_tcp_read import confirm_binary
from test_lir_cli_net_tls_transfer import listen


def serve(peer, outcomes):
    try:
        with peer.accept()[0] as tcp:
            tcp.settimeout(12)
            got = read_request(tcp)
            assert got == UPLOAD
            finish_response(tcp)
            assert tcp.recv(1) == b""
            outcomes.append("ok")
    except Exception as exc:
        outcomes.append(repr(exc))


def main():
    cli, root = (Path(path).resolve() for path in sys.argv[1:])
    # Keep Exchange private and run the whole module without rewriting it.
    module = (root / "stdlib/http2/http2.xr").read_bytes()
    fixtures = root / "tests/fixtures/lir_cli/http2_request"
    fixture = (fixtures / "duplex.xr").read_bytes() + b"\n" + (fixtures / "upload.xr").read_bytes()
    with TemporaryDirectory(prefix="xray-http2-duplex-") as tmp, socket.socket() as peer:
        workspace = Path(tmp)
        env = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
        program = workspace / "client.xr"
        program.write_bytes(module + f"\nconst peerPort = {listen(peer, 30)}\n".encode() + fixture)
        exe = workspace / ("client.exe" if os.name == "nt" else "client")
        run_product([cli, "build", "--native", program, "-o", exe], workspace, env)
        confirm_binary(exe)
        for command in ([cli, "run", program], [exe]):
            outcomes = []
            server = Thread(target=serve, args=(peer, outcomes), daemon=True)
            server.start()
            result = run_product(command, workspace, env)
            server.join(15)
            assert outcomes == ["ok"], outcomes
            assert result.stdout == b"ok\n" and not result.stderr, result


if __name__ == "__main__":
    main()
