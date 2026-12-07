"""Check OpenSSL transport against a separately configured loopback TLS server."""
import os
from pathlib import Path
import socket
import ssl
import sys
from tempfile import TemporaryDirectory
from threading import Thread

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import proc


def run(command, workspace):
    result = proc.run(command, cwd=workspace, timeout=15)
    assert result.ok and not result.stderr, result
    return result.stdout


def ipv6_available():
    try:
        with socket.socket(socket.AF_INET6) as probe:
            probe.bind(("::1", 0))
        return True
    except OSError:
        return False


def check_case(binary, workspace, hostname, expected, *, ca="ca.pem", cert="server.pem",
               sni="tls.xray.test", idle=False, malformed=False, ipv6=False, overlap=True):
    family, address = (socket.AF_INET6, "::1") if ipv6 else (socket.AF_INET, "127.0.0.1")
    with socket.socket(family) as listener:
        listener.bind((address, 0))
        listener.listen()
        listener.settimeout(8)
        server_observations = []
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.minimum_version = ssl.TLSVersion.TLSv1_2
        context.load_cert_chain(workspace / cert, workspace / "key.pem")
        context.set_alpn_protocols(["h2", "http/1.1"] if overlap else ["xray-test"])
        context.sni_callback = lambda _peer, name, _context: server_observations.append(name)

        def serve():
            try:
                peer, _ = listener.accept()
                with peer:
                    peer.settimeout(6)
                    if idle:
                        # Withhold real TLS progress until the client closes the
                        # TCP stream at its absolute deadline.
                        server_observations.append(bool(peer.recv(8192)))
                        while peer.recv(8192):
                            pass
                        server_observations.append("eof")
                    else:
                        with context.wrap_socket(peer, server_side=True) as tls:
                            server_observations.append(tls.selected_alpn_protocol())
            except OSError as error:
                server_observations.append(error)

        server = Thread(target=serve)
        server.start()
        try:
            port = listener.getsockname()[1]
            timeout = 500 if idle else 5000
            output = run([binary, port, hostname, ca, timeout, int(malformed), int(ipv6)], workspace)
            assert output == expected, (output, expected)
        finally:
            server.join(timeout=9)
        assert not server.is_alive(), server_observations
        if expected.startswith(b"connected"):
            assert server_observations == [sni, "h2" if overlap else None], server_observations
        elif idle:
            assert server_observations == [True, "eof"], server_observations
        else:
            assert isinstance(server_observations[-1], (ConnectionError, ssl.SSLError)), server_observations


def main():
    binary = Path(sys.argv[1]).resolve()
    with TemporaryDirectory(prefix="xray-tls-client-") as directory:
        workspace = Path(directory)
        assert not run([binary, "--make-identity"], workspace)
        check_case(binary, workspace, "tls.xray.test", b"connected h2\n")
        check_case(binary, workspace, "tls.xray.test.", b"connected h2\n")
        check_case(binary, workspace, "127.0.0.1", b"connected h2\n", sni=None)
        if ipv6_available():
            check_case(binary, workspace, "::1", b"connected h2\n", sni=None, ipv6=True)
        check_case(binary, workspace, "tls.xray.test", b"connected without ALPN\n", overlap=False)
        check_case(binary, workspace, "other.xray.test", b"verification failed\n")
        check_case(binary, workspace, "tls.xray.test", b"verification failed\n", ca="other.pem")
        check_case(binary, workspace, "tls.xray.test", b"verification failed\n", cert="common-name.pem")
        check_case(binary, workspace, "tls.xray.test", b"deadline expired\n", idle=True)
        check_case(binary, workspace, ".xray.test", b"invalid configuration\n")
        check_case(binary, workspace, "127.0.0.1.", b"invalid configuration\n")
        check_case(binary, workspace, "tls.xray.test", b"invalid configuration\n", malformed=True)
        check_case(binary, workspace, "tls.xray.test", b"trust configuration failed\n", ca="missing.pem")
        default_failure = b"trust configuration failed\n" if os.name == "nt" else b"verification failed\n"
        check_case(binary, workspace, "tls.xray.test", default_failure, ca="-")


if __name__ == "__main__":
    main()
