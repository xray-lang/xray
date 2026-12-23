"""Exercise the published TLS server context against a verified external peer."""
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
from xraytest.tls import alert_reason


def exchange(command, workspace, env, signal, mode, tls):
    observations = []

    def peer():
        try:
            with signal.accept()[0] as control:
                control.settimeout(5)
                port = int.from_bytes(receive(control, 2), "big")
            for attempt in range(2 if mode == "reject" else 1):
                with socket.create_connection(("127.0.0.1", port), timeout=5) as raw:
                    if mode == "timeout":
                        assert raw.recv(1) == b""
                    elif mode == "reject" and attempt == 0:
                        try:
                            tls.wrap_socket(raw, server_hostname="tls.xray.test").close()
                        except ssl.SSLError as error:
                            assert alert_reason(error) == "TLS_ALERT_HANDSHAKE_FAILURE", error
                        else:
                            raise AssertionError("server accepted a peer without a client certificate")
                        tls.load_cert_chain(workspace / "client.pem", workspace / "client-key.pem")
                    else:
                        with tls.wrap_socket(raw, server_hostname="tls.xray.test") as secure:
                            assert secure.selected_alpn_protocol() == "h2"
                            secure.sendall(b"A")
                            assert receive(secure, 1) == b"I"
            observations.append(mode)
        except Exception as error:
            observations.append(error)

    service = Thread(target=peer)
    service.start()
    try:
        result = run_product(command, workspace, env)
    finally:
        service.join(10)
    assert not service.is_alive() and observations == [mode], observations
    expected = {"success": b"true\nh2\n1\n65\n1\n0\n", "reject": b"true\nfalse\nfalse\ntrue\nh2\n1\n65\n1\n0\n",
                "timeout": b"false\ntrue\nfalse\n0\n"}
    assert result.stderr == b"" and result.stdout == expected[mode], result


def retire(command, workspace, env, signal, cancel):
    observations = []

    def peer():
        try:
            with signal.accept()[0] as control:
                control.settimeout(5)
                port = int.from_bytes(receive(control, 2), "big")
                tls = ssl.create_default_context(cafile=str(workspace / "ca.pem"))
                tls.maximum_version = ssl.TLSVersion.TLSv1_2
                outgoing = ssl.MemoryBIO()
                client = tls.wrap_bio(ssl.MemoryBIO(), outgoing, server_hostname="tls.xray.test")
                try:
                    client.do_handshake()
                except ssl.SSLWantReadError:
                    pass
                with socket.create_connection(("127.0.0.1", port), timeout=5) as raw:
                    raw.sendall(outgoing.read())
                    header = receive(raw, 5)
                    assert header[0] == 22 and receive(raw, int.from_bytes(header[3:5], "big"))[0] == 2
                    # The server sent its ServerHello. Withhold the remaining client
                    # messages so that the socket owner is still parked on the handshake.
                    control.sendall(b"R")
                    while raw.recv(65536):
                        pass
            observations.append("closed")
        except Exception as error:
            observations.append(error)

    service = Thread(target=peer)
    service.start()
    try:
        result = run_product(command, workspace, env)
    finally:
        service.join(10)
    assert not service.is_alive() and observations == ["closed"], observations
    assert result.stderr == b"" and result.stdout == (b"true\n2\ntrue\n0\n" if cancel else b"true\n42\ntrue\n0\n"), result


def main():
    cli, root, identity = (Path(arg).resolve() for arg in sys.argv[1:])
    fixture = (root / "tests/fixtures/lir_cli/net_tls_transfer/server_context.xr").read_text(encoding="utf-8")
    with TemporaryDirectory(prefix="xray-tls-server-context-") as directory:
        workspace = Path(directory)
        env = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
        run_product([identity, "--make-identity"], workspace, env)
        for mode in ("success", "reject", "timeout"):
            tls = ssl.create_default_context(cafile=str(workspace / "ca.pem"))
            tls.set_alpn_protocols(["http/1.1", "h2"])
            if mode == "success":
                tls.load_cert_chain(workspace / "client.pem", workspace / "client-key.pem")
            with socket.socket() as signal:
                port = listen(signal, 8)
                source = workspace / "server.xr"
                settings = f"const controlPort = {port}\nconst timeoutMs = {250 if mode == 'timeout' else 5000}\n"
                settings += f"const attempts = {2 if mode == 'reject' else 1}\n"
                source.write_text(settings + fixture, encoding="utf-8")
                native = workspace / ("server.exe" if os.name == "nt" else "server")
                run_product([cli, "build", source, "-o", native], workspace, env)
                confirm_binary(native)
                for command in ([cli, "run", source], [native]):
                    if mode == "reject":
                        tls = ssl.create_default_context(cafile=str(workspace / "ca.pem"))
                        tls.set_alpn_protocols(["http/1.1", "h2"])
                        tls.maximum_version = ssl.TLSVersion.TLSv1_2
                    exchange(command, workspace, env, signal, mode, tls)

        teardown = (root / "tests/fixtures/lir_cli/net_tls_transfer/server_context_retire.xr").read_text(encoding="utf-8")
        for cancel in (False, True):
            with socket.socket() as signal:
                settings = f"const controlPort = {listen(signal, 8)}\nconst cancel = {str(cancel).lower()}\n"
                source = workspace / "retire.xr"
                source.write_text(settings + teardown, encoding="utf-8")
                native = workspace / ("retire.exe" if os.name == "nt" else "retire")
                run_product([cli, "build", source, "-o", native], workspace, env)
                confirm_binary(native)
                for command in ([cli, "run", source], [native]):
                    retire(command, workspace, env, signal, cancel)


if __name__ == "__main__":
    main()
