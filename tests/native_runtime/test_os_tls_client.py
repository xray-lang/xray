"""Check OpenSSL client and server transport against independent loopback TLS peers."""
import os
from pathlib import Path
import socket
import ssl
import sys
from tempfile import TemporaryDirectory
from threading import Thread
from time import monotonic, sleep

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import proc
from xraytest.tls import alert_reason


def run(command, workspace):
    result = proc.run(command, cwd=workspace, timeout=60)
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
        listener.settimeout(60)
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
                    peer.settimeout(60)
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
                            # Let both peers finish the handshake before the transport is retired.
                            with tls.unwrap():
                                pass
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
            server.join(timeout=70)
        assert not server.is_alive(), server_observations
        if expected.startswith(b"connected"):
            assert server_observations == [sni, "h2" if overlap else None], server_observations
        elif idle:
            assert server_observations == [True, "eof"], server_observations
        else:
            assert isinstance(server_observations[-1], (ConnectionError, ssl.SSLError)), server_observations


def receive_exact(peer, length):
    received = bytearray()
    while len(received) < length:
        chunk = peer.recv(length - len(received))
        assert chunk, len(received)
        received.extend(chunk)
    return received


def check_records(binary, workspace, mode, status, *, mutual=False):
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.load_cert_chain(workspace / "server.pem", workspace / "key.pem")
    if mutual:
        context.load_verify_locations(workspace / "ca.pem")
        context.verify_mode = ssl.CERT_REQUIRED
    observations = []
    with socket.socket(socket.AF_INET) as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(60)

        def serve():
            try:
                peer, _ = listener.accept()
                with peer:
                    peer.settimeout(60)
                    with context.wrap_socket(peer, server_side=True, suppress_ragged_eofs=False) as tls:
                        if mutual:
                            assert tls.getpeercert()["subject"] == ((("commonName", "Xray TLS test client"),),)
                        if mode == "missing-alert":
                            with socket.socket(fileno=tls.detach()) as transport:
                                transport.shutdown(socket.SHUT_WR)
                                observations.append("tcp eof")
                            return
                        if mode == "peer-alert":
                            with tls.unwrap():
                                observations.append("both alerts")
                            return
                        if mode == "exchange":
                            length = 32769
                            expected = bytes((index * 17) & 255 for index in range(length))
                            assert receive_exact(tls, length) == expected
                            binary_reply = bytes([0, 128, 255, 0, 1])
                            tls.sendall(binary_reply)
                            assert receive_exact(tls, len(binary_reply)) == binary_reply
                            observations.append("binary round trip")
                        if mode == "cancelled":
                            try:
                                tls.recv(1)
                            except (ssl.SSLEOFError, ConnectionResetError):
                                observations.append("transport aborted")
                                return
                            raise AssertionError("cancel completed an authenticated shutdown")
                        if mode == "unread":
                            tls.sendall(b"unread record")
                        assert tls.recv(1) == b""
                        observations.append("client alert")
                        if mode == "late-alert":
                            sleep(0.75)
                            with socket.socket(fileno=tls.detach()) as transport:
                                transport.settimeout(60)
                                assert transport.recv(1) == b""
                            observations.append("tcp eof")
                        elif mode == "exchange":
                            with tls.unwrap():
                                observations.append("both alerts")
            except ConnectionError as error:
                observations.append("transport aborted" if mode == "cancelled" else error)
            except Exception as error:
                observations.append(error)

        expected = {
            "exchange": ["binary round trip", "client alert", "both alerts"],
            "peer-alert": ["both alerts"],
            "missing-alert": ["tcp eof"],
            "late-alert": ["client alert", "tcp eof"],
            "unread": ["client alert"],
            "cancelled": ["transport aborted"],
        }[mode]

        server = Thread(target=serve)
        server.start()
        try:
            port = listener.getsockname()[1]
            output = run(
                [binary, port, "tls.xray.test", "ca.pem", 5000, 0, 0, "client-identity" if mutual else mode], workspace
            )
            assert output == b"connected without ALPN\n" + status + b"\n", output
        finally:
            server.join(timeout=70)
        assert not server.is_alive() and observations == expected, observations


def receive_handshake_alert(peer, context):
    incoming, outgoing = ssl.MemoryBIO(), ssl.MemoryBIO()
    tls = context.wrap_bio(incoming, outgoing, server_hostname="tls.xray.test")
    try:
        tls.do_handshake()
    except ssl.SSLWantReadError:
        peer.sendall(outgoing.read())
    else:
        raise AssertionError("expected ClientHello to require a response")
    header = receive_exact(peer, 5)
    assert header[:2] == bytes((21, 3)) and header[3:] == bytes((0, 2)), header
    return bytes(receive_exact(peer, 2))


def check_server(binary, workspace, *, require=False, identity=None, offer=("h2", "http/1.1"),
                 alert=None, alpn_mismatch=False):
    context = ssl.create_default_context(cafile=str(workspace / "ca.pem"))
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    if offer:
        context.set_alpn_protocols(offer)
    if alert or alpn_mismatch:
        # With TLS 1.2 the client sees the alert during the handshake.
        context.maximum_version = ssl.TLSVersion.TLSv1_2
    if identity:
        context.load_cert_chain(workspace / identity, workspace / "client-key.pem")
    observations = []
    with socket.socket(socket.AF_INET) as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(60)

        def exchange():
            try:
                # The TCP listener provides the address. The Xray peer has the TLS server role.
                peer, _ = listener.accept()
                with peer:
                    peer.settimeout(60)
                    if alpn_mismatch:
                        observations.append(receive_handshake_alert(peer, context))
                        return
                    with context.wrap_socket(peer, server_hostname="tls.xray.test", suppress_ragged_eofs=False) as tls:
                        observations.append(tls.selected_alpn_protocol())
                        tls.sendall(bytes([0, 0x80, 0xFF]))
                        assert receive_exact(tls, 4) == bytes([0xFF, 1, 0, 0x80])
                        with tls.unwrap():
                            observations.append("both alerts")
            except ssl.SSLError as error:
                observations.append(alert_reason(error) if alert else error)
            except Exception as error:
                observations.append(error)

        client = Thread(target=exchange)
        client.start()
        try:
            port = listener.getsockname()[1]
            output = run([binary, "--server", port, "require" if require else "open"], workspace)
        except AssertionError as error:
            raise AssertionError(error, observations) from error
        finally:
            client.join(timeout=70)
        assert not client.is_alive(), observations
        if alpn_mismatch:
            assert output == b"handshake protocol rejected\n", output
            # RFC 7301: the disjoint ALPN offer must fail with fatal alert 120.
            assert observations == [bytes((2, 120))], observations
        elif alert:
            assert output == b"client verification failed\n", output
            assert observations == [alert], observations
        else:
            expected = b"accepted http/1.1\n" if offer else b"accepted without ALPN\n"
            assert output == expected + b"server close alerts exchanged\n", output
            assert observations == ["http/1.1" if offer else None, "both alerts"], observations


def check_managed(binary, workspace, mode, *, ordinary_workers=False):
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    # A managed close can retire the transport as soon as the handshake succeeds.
    # This peer verifies that handshake without sending resumption tickets afterward.
    context.num_tickets = 0
    context.load_cert_chain(workspace / "server.pem", workspace / "key.pem")
    observations = []
    notice = workspace / "read-armed"
    notice.unlink(missing_ok=True)
    with socket.socket(socket.AF_INET) as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(60)

        def serve():
            try:
                peer, _ = listener.accept()
                with peer:
                    peer.settimeout(60)
                    with context.wrap_socket(peer, server_side=True, suppress_ragged_eofs=False) as tls:
                        observations.append("verified")
                        if mode == "managed-exchange":
                            observations.append(bytes(receive_exact(tls, 3)))
                            tls.sendall(bytes([0xFF, 0, 0x89, 0x0A]))
                            assert tls.recv(1) == b""
                            with tls.unwrap():
                                observations.append("close alert")
                        elif mode in ("managed-async-read", "managed-async-eof", "managed-async-truncated",
                                      "managed-async-entry-read"):
                            deadline = monotonic() + 60
                            while not notice.is_file() and monotonic() < deadline:
                                sleep(0.001)
                            assert notice.is_file()
                            if mode == "managed-async-read":
                                tls.sendall(bytes([0xFF, 0x80, 0, 0x41, 0x42, 0]))
                                observations.append(tls.recv(1))
                            elif mode == "managed-async-eof":
                                observations.append("send close alert")
                                with tls.unwrap():
                                    observations.append("peer close alert")
                            elif mode == "managed-async-entry-read":
                                tls.sendall(bytes([255, 128, 0, 65, 66, 0]))
                                observations.append("payload before close alert")
                                with tls.unwrap():
                                    observations.append("peer close alert")
                            else:
                                with socket.socket(fileno=tls.detach()) as transport:
                                    transport.shutdown(socket.SHUT_WR)
                                    # OpenSSL may send a fatal TLS alert after a truncated stream.
                                    close_deadline = monotonic() + 60
                                    while True:
                                        remaining = close_deadline - monotonic()
                                        assert remaining > 0, "truncated TLS transport did not close"
                                        transport.settimeout(remaining)
                                        if not transport.recv(4096):
                                            break
                                observations.append("transport eof without alert")
                        elif mode == "managed-close" or mode.startswith("managed-async-"):
                            if mode == "managed-async-register-oom":
                                tls.sendall(b"R")
                            observations.append(tls.recv(1))
            except ssl.SSLEOFError:
                observations.append("transport closed")
            except ConnectionError:
                observations.append("transport closed")
            except ssl.SSLError:
                observations.append("verification failed")
            except Exception as error:
                observations.append(error)

        server = Thread(target=serve)
        server.start()
        try:
            port = listener.getsockname()[1]
            host = "other.xray.test" if mode == "managed-reject" else "tls.xray.test"
            assert run([binary, port, host, "ca.pem", 5000, int(ordinary_workers), 0, mode], workspace) == (
                mode.encode() + b"\n"
            )
        finally:
            server.join(timeout=70)
        expected = {
            "managed-exchange": ["verified", bytes([0, 0x80, 0xFF]), "close alert"],
            "managed-close": ["verified", "transport closed"],
            "managed-cancel": ["transport closed"],
            "managed-reject": ["verification failed"],
            "managed-async-read": ["verified", "transport closed"],
            "managed-async-entry-read": ["verified", "payload before close alert", "transport closed"],
            "managed-async-eof": ["verified", "send close alert", "transport closed"],
            "managed-async-truncated": ["verified", "transport eof without alert"],
            "managed-async-close": ["verified", "transport closed"],
            "managed-async-alias-close": ["verified", "transport closed"],
            "managed-async-abandon-read": ["verified", "transport closed"],
            "managed-async-register-oom": ["verified", "transport closed"],
            "managed-async-cancel": ["verified", "transport closed"],
            "managed-async-timeout": ["verified", "transport closed"],
        }
        assert not server.is_alive() and observations == expected[mode], (mode, ordinary_workers, observations)


def check_managed_write(binary, workspace, mode, *, ordinary_workers):
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.num_tickets = 0
    context.load_cert_chain(workspace / "server.pem", workspace / "key.pem")
    armed, settled = workspace / "write-armed", workspace / "write-settled"
    armed.unlink(missing_ok=True)
    settled.unlink(missing_ok=True)
    received = bytearray()
    errors = []
    with socket.socket(socket.AF_INET) as listener:
        listener.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 65536)
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(60)

        def serve():
            try:
                peer, _ = listener.accept()
                with peer:
                    peer.settimeout(60)
                    with context.wrap_socket(peer, server_side=True, suppress_ragged_eofs=False) as tls:
                        release = armed if mode == "managed-async-write" else settled
                        deadline = monotonic() + 60
                        while not release.is_file() and monotonic() < deadline:
                            sleep(0.001)
                        assert release.is_file()
                        try:
                            while chunk := tls.recv(65536):
                                received.extend(chunk)
                        except (ssl.SSLEOFError, ConnectionResetError):
                            pass
            except (AssertionError, OSError) as error:
                errors.append(error)

        server = Thread(target=serve)
        server.start()
        try:
            port = listener.getsockname()[1]
            assert run([binary, port, "tls.xray.test", "ca.pem", 5000, int(ordinary_workers), 0, mode], workspace) == (
                mode.encode() + b"\n"
            )
        finally:
            server.join(timeout=70)
    assert not server.is_alive() and not errors and armed.is_file(), (mode, errors)
    count = int(settled.read_text(encoding="utf-8"))
    expected = bytes((i * 29 + 128) % 256 for i in range(256))
    assert len(received) == count and received == (expected * ((count + 255) // 256))[:count], (mode, count, len(received))
    print(f"{mode} (ordinary workers={ordinary_workers}): {count} verified peer bytes", flush=True)


def check_managed_server(binary, workspace, mode, *, ordinary_workers=False):
    port_file = workspace / "server-port"
    armed_file = workspace / "server-armed"
    port_file.unlink(missing_ok=True)
    armed_file.unlink(missing_ok=True)
    observations = []
    aborting = mode in ("server-close", "server-alias-close", "server-cancel", "server-timeout")
    context = ssl.create_default_context(cafile=str(workspace / "ca.pem"))
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.set_alpn_protocols(["h2", "http/1.1"])
    if mode == "server-reject":
        context.maximum_version = ssl.TLSVersion.TLSv1_2
    else:
        context.load_cert_chain(workspace / "client.pem", workspace / "client-key.pem")

    def connect():
        try:
            timeout = monotonic() + 60
            address = None
            while monotonic() < timeout:
                try:
                    text = port_file.read_text(encoding="ascii")
                    if text.endswith("\n"):
                        address = ("127.0.0.1", int(text))
                        break
                except FileNotFoundError:
                    pass
                sleep(0.001)
            assert address is not None
            with socket.create_connection(address, timeout=60) as peer:
                while not armed_file.is_file() and monotonic() < timeout:
                    sleep(0.001)
                assert armed_file.is_file()
                if aborting:
                    assert peer.recv(1) == b""
                    observations.append("closed")
                    return
                with context.wrap_socket(peer, server_hostname="tls.xray.test", suppress_ragged_eofs=False) as tls:
                    observations.append(tls.selected_alpn_protocol())
                    assert receive_exact(tls, 3) == bytes([0, 0x80, 0xFF])
                    tls.sendall(bytes([0xFF, 0, 0x89, 0x0A]))
                    assert tls.recv(1) == b""
                    with tls.unwrap():
                        observations.append("both alerts")
        except ConnectionResetError as error:
            observations.append("closed" if aborting else error)
        except ssl.SSLError as error:
            observations.append(alert_reason(error) if mode == "server-reject" else error)
        except Exception as error:
            observations.append(error)

    client = Thread(target=connect)
    client.start()
    try:
        output = run([binary, "--managed-server", mode, int(ordinary_workers)], workspace)
        assert output == mode.encode() + b"\n", output
    finally:
        client.join(timeout=70)
    expected = {
        "server-exchange": ["http/1.1", "both alerts"],
        "server-reject": ["TLS_ALERT_HANDSHAKE_FAILURE"],
        "server-close": ["closed"],
        "server-alias-close": ["closed"],
        "server-cancel": ["closed"],
        "server-timeout": ["closed"],
    }
    assert not client.is_alive() and observations == expected[mode], observations


def check_handshake_abi(binary, workspace, mode, *, ordinary_workers=False):
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.load_cert_chain(workspace / "server.pem", workspace / "key.pem")
    context.set_alpn_protocols(["h2"])
    observations = []
    with socket.socket(socket.AF_INET) as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(60)

        def serve():
            try:
                peer, _ = listener.accept()
                with peer:
                    peer.settimeout(60)
                    if mode in ("abi-cancel", "abi-abandon", "abi-platform-disabled", "abi-missing-ca"):
                        first = peer.recv(8192)
                        observations.append(bool(first))
                        while first:
                            first = peer.recv(8192)
                        observations.append("closed")
                        return
                    with context.wrap_socket(peer, server_side=True, suppress_ragged_eofs=False) as tls:
                        observations.append(tls.selected_alpn_protocol())
                        assert receive_exact(tls, 3) == bytes([0, 0x80, 0xFF])
                        tls.sendall(bytes([0xFF, 0, 0x89, 0x0A]))
                        assert tls.recv(1) == b""
                        with tls.unwrap():
                            observations.append("both alerts")
            except ssl.SSLError as error:
                observations.append(alert_reason(error) if mode in ("abi-reject", "abi-wrong-ca") else error)
            except Exception as error:
                observations.append(error)

        server = Thread(target=serve)
        server.start()
        try:
            env = os.environ.copy()
            if mode == "abi-platform-disabled":
                env.pop("SSL_CERT_FILE", None)
            else:
                ca = {"abi-wrong-ca": "other.pem", "abi-missing-ca": "missing.pem"}.get(mode, "ca.pem")
                env["SSL_CERT_FILE"] = str(workspace / ca)
            host = "other.xray.test" if mode == "abi-reject" else "tls.xray.test"
            result = proc.run(
                [binary, "--handshake-abi", listener.getsockname()[1], host, mode, int(ordinary_workers)],
                cwd=workspace, env=env, timeout=60,
            )
            assert result.ok and not result.stderr and result.stdout == mode.encode() + b"\n", result
        finally:
            server.join(timeout=70)
        expected = {
            "abi-exchange": ["h2", "both alerts"],
            "abi-reject": ["TLS_ALERT_BAD_CERTIFICATE"],
            "abi-cancel": [True, "closed"],
            "abi-abandon": [True, "closed"],
            "abi-platform-disabled": [False, "closed"],
        "abi-missing-ca": [False, "closed"],
        "abi-wrong-ca": ["TLS_ALERT_UNKNOWN_CA"],
        }
        assert not server.is_alive() and observations == expected[mode], observations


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
        check_records(binary, workspace, "exchange", b"close alerts exchanged")
        check_records(binary, workspace, "exchange", b"close alerts exchanged", mutual=True)
        check_records(binary, workspace, "peer-alert", b"close alerts exchanged")
        check_records(binary, workspace, "missing-alert", b"missing close alert rejected")
        check_records(binary, workspace, "late-alert", b"close deadline expired")
        check_records(binary, workspace, "unread", b"unread application data rejected")
        check_records(binary, workspace, "cancelled", b"pending record cancelled")
        check_server(binary, workspace)
        check_server(binary, workspace, offer=())
        check_server(binary, workspace, offer=("xray-test",), alpn_mismatch=True)
        check_server(binary, workspace, require=True, identity="client.pem")
        check_server(binary, workspace, require=True, alert="TLS_ALERT_HANDSHAKE_FAILURE")
        check_server(binary, workspace, require=True, identity="untrusted-client.pem", alert="TLS_ALERT_UNKNOWN_CA")
        for mode in ("managed-exchange", "managed-close", "managed-cancel", "managed-reject"):
            check_managed(binary, workspace, mode)
        for ordinary_workers in (False, True):
            for mode in ("managed-async-write", "managed-async-write-timeout",
                         "managed-async-write-close", "managed-async-write-cancel",
                         "managed-async-write-timeout-between", "managed-async-write-cancel-between"):
                check_managed_write(binary, workspace, mode, ordinary_workers=ordinary_workers)
            for mode in ("managed-async-read", "managed-async-close", "managed-async-alias-close",
                         "managed-async-abandon-read", "managed-async-register-oom", "managed-async-cancel", "managed-async-timeout",
                         "managed-async-eof", "managed-async-truncated", "managed-async-entry-read"):
                check_managed(binary, workspace, mode, ordinary_workers=ordinary_workers)
            for mode in ("server-exchange", "server-reject", "server-close", "server-alias-close", "server-cancel", "server-timeout"):
                check_managed_server(binary, workspace, mode, ordinary_workers=ordinary_workers)
            abi_cases = ("abi-exchange", "abi-reject", "abi-cancel", "abi-abandon", "abi-wrong-ca")
            if os.name == "nt":
                abi_cases += ("abi-missing-ca", "abi-platform-disabled")
            for mode in abi_cases:
                check_handshake_abi(binary, workspace, mode, ordinary_workers=ordinary_workers)


if __name__ == "__main__":
    main()
