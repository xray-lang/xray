"""The certificates that the driver of the TLS runtime test writes, in contexts of this process."""

from __future__ import annotations

import ssl
from pathlib import Path


def server_context(folder: Path, protocols: list[str]) -> ssl.SSLContext:
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    # A session ticket would sit unread in the socket of the program. Closing over
    # unread bytes resets the connection, and macOS can lose that reset.
    context.num_tickets = 0
    context.load_cert_chain(folder / "server.pem", folder / "key.pem")
    if protocols:
        context.set_alpn_protocols(protocols)
    return context


def client_context(folder: Path, certificate: bool = False) -> ssl.SSLContext:
    context = ssl.create_default_context(cafile=str(folder / "ca.pem"))
    context.set_alpn_protocols(["http/1.1", "h2"])
    if certificate:
        context.load_cert_chain(folder / "client.pem", folder / "client-key.pem")
    return context
