"""Port numbers for a program that has to be told which one to use."""

from __future__ import annotations

import random
import socket
from typing import Iterator


def _numbers() -> Iterator[int]:
    """The systems hand out numbers from 32768 on by themselves. Such a number, once it is
    released here, may go to any other process before the program binds it."""
    for _ in range(50):
        yield random.randrange(20000, 32000)
    raise AssertionError("no port number is free")


def free_port() -> int:
    """A number that is free on the loopback address for TCP and UDP."""
    for port in _numbers():
        try:
            for kind in (socket.SOCK_STREAM, socket.SOCK_DGRAM):
                with socket.socket(socket.AF_INET, kind) as probe:
                    probe.bind(("127.0.0.1", port))
            return port
        except OSError:
            continue


def tcp_server() -> socket.socket:
    """A server on the loopback address whose number is free for UDP. It keeps the number
    from the start: one from free_port() may go to another process before it is bound."""
    for port in _numbers():
        try:
            server = socket.create_server(("127.0.0.1", port))
        except OSError:
            continue
        try:
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
                probe.bind(("127.0.0.1", port))
            return server
        except OSError:
            server.close()
