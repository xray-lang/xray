"""A port number for a program that has to be told which one to use."""

from __future__ import annotations

import random
import socket


def free_port() -> int:
    """A number that is free on the loopback address for TCP and UDP.

    The systems hand out numbers from 32768 on by themselves. Such a number, once it is
    released here, may go to any other process before the program binds it.
    """
    for _ in range(50):
        port = random.randrange(20000, 32000)
        try:
            for kind in (socket.SOCK_STREAM, socket.SOCK_DGRAM):
                with socket.socket(socket.AF_INET, kind) as probe:
                    probe.bind(("127.0.0.1", port))
            return port
        except OSError:
            continue
    raise AssertionError("no port number is free")
