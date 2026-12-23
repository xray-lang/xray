"""Check cross-task TLS teardown and socket retirement against an independent peer."""
import os
from pathlib import Path
import socket
import ssl
import sys
from tempfile import TemporaryDirectory
from threading import Thread
from time import sleep

from test_lir_cli_net_connect import proc, run_product
from test_lir_cli_net_tcp_read import confirm_binary


def listen(sock, timeout):
    """The peer waits as much longer as the product under test may take."""
    sock.bind(("127.0.0.1", 0))
    sock.listen(2)
    sock.settimeout(proc.scaled_timeout(timeout))
    return sock.getsockname()[1]


def receive(sock, length):
    data = bytearray()
    while len(data) < length:
        part = sock.recv(length - len(data))
        assert part, "TLS peer closed before the expected bytes arrived"
        data.extend(part)
    return bytes(data)


def exchange(command, data, control, tls, operation, workspace, env):
    observations = []

    def peer():
        try:
            with data.accept()[0] as raw, control.accept()[0] as controller:
                raw.settimeout(6)
                if operation == "handshake":
                    header = receive(raw, 5)
                    assert header[:2] == b"\x16\x03", header
                    assert receive(raw, int.from_bytes(header[3:5], "big"))[0] == 1
                    stream = raw
                else:
                    stream = tls.wrap_socket(raw, server_side=True)
                with stream:
                    if operation != "handshake":
                        assert receive(stream, 1) == (b"X" if operation == "read" else bytes(1))
                    # The peer has seen the ClientHello or application byte.
                    # Withhold application data and let the worker park its read.
                    sleep(0.06)
                    controller.sendall(b"R")
                    if operation == "write":
                        # The receiver starts draining only after the writer has
                        # stopped. Verify the prefix which reached the wire.
                        assert receive(controller, 1) == b"D"
                    count = 0
                    try:
                        while chunk := stream.recv(65536):
                            assert operation == "write" and chunk == bytes(len(chunk)), chunk[:16]
                            count += len(chunk)
                    except (ConnectionResetError, ssl.SSLEOFError):
                        pass
                    if operation == "write":
                        assert count + 1 < 16777216
                    observations.append("closed")
        except Exception as error:
            observations.append(error)

    service = Thread(target=peer)
    service.start()
    try:
        result = run_product(command, workspace, env)
    except AssertionError as error:
        service.join(10)
        raise AssertionError(f"TLS peer observations: {observations!r}") from error
    service.join(10)
    assert not service.is_alive() and observations == ["closed"], observations
    assert result.stderr == b"" and result.stdout == b"true\ntrue\n2\ntrue\ntrue\n0\n0\n", result


def main():
    cli, root, identity = (Path(arg).resolve() for arg in sys.argv[1:])
    fixture = (root / "tests/fixtures/lir_cli/net_tls_transfer/teardown.xr").read_text(encoding="utf-8")
    with TemporaryDirectory(prefix="xray-tls-transfer-") as directory:
        workspace = Path(directory)
        env = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), SSL_CERT_FILE=str(workspace / "ca.pem"),
                   XRAY_WORKERS="2", NO_COLOR="1")
        run_product([identity, "--make-identity"], workspace, env)
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        # A session ticket would sit unread in the client's socket. Closing over
        # unread bytes resets the connection, and macOS can lose that reset.
        tls.num_tickets = 0
        tls.load_cert_chain(workspace / "server.pem", workspace / "key.pem")
        for operation in ("handshake", "read", "write"):
            for cancel in (False, True):
                with socket.socket() as data, socket.socket() as control:
                    if operation == "write":
                        data.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 65536)
                    # The VM compiles the input before dialing. Keep the peer
                    # available throughout the product's startup budget.
                    port, ctl = listen(data, 30), listen(control, 8)
                    source = workspace / "teardown.xr"
                    settings = (f'const operation = "{operation}"\nconst cancel = {str(cancel).lower()}\n'
                                f"const port = {port}\nconst controlPort = {ctl}\n")
                    source.write_text(settings + fixture + "\ncheck()\nprint(runtime.liveHandles())\n", encoding="utf-8")
                    native = workspace / ("teardown.exe" if os.name == "nt" else "teardown")
                    run_product([cli, "build", source, "-o", native], workspace, env)
                    confirm_binary(native)
                    for backend, product in (("vm", [cli, "run", source]), ("native", [native])):
                        try:
                            exchange(product, data, control, tls, operation, workspace, env)
                        except AssertionError as error:
                            raise AssertionError(f"{backend} {operation} cancel={cancel}") from error


if __name__ == "__main__":
    main()
