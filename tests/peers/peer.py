"""The sockets of the test's side, and one run of a program against them."""

from __future__ import annotations

import os
import socket
import struct
import sys
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from dataclasses import dataclass
from functools import partial
from pathlib import Path
from threading import Event
from typing import Callable, Mapping

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests" / "lib"))
from xraytest import proc  # noqa: E402
from xraytest.ports import free_port, tcp_server  # noqa: E402
from xraytest.products import Checks, same  # noqa: E402

# The VM compiles its program before it dials, on a machine that runs other tests.
STEP_SECONDS = proc.scaled_timeout(proc.RUN_SECONDS)


@dataclass(frozen=True)
class Run:
    """One backend of one program."""

    backend: str
    command: tuple
    environment: Mapping[str, str]
    folder: Path

    def __call__(self, *arguments, peers: tuple[Callable, ...] = (), workers: int | None = None,
                 environment: Mapping[str, str] | None = None, ended: Event | None = None) -> str:
        """Run the program while each of PEERS plays its part, and give what it printed.

        ENDED tells the peers that the program is over.
        """
        variables = dict(self.environment, NO_COLOR="1", **(environment or {}))
        if workers:
            variables["XRAY_WORKERS"] = str(workers)
        with ThreadPoolExecutor(max(1, len(peers))) as pool:
            parts = [pool.submit(peer) for peer in peers]
            result = proc.run([*self.command, *map(str, arguments)], cwd=self.folder, env=variables,
                              timeout=proc.RUN_SECONDS)
            if ended:
                ended.set()
            errors = [part.exception() for part in parts]
        shown = f"exit {result.returncode}{', timed out' if result.timed_out else ''}\n{result.combined_text()}"
        for error in errors:
            if error:
                raise AssertionError(f"a peer failed: {error!r}\nthe program: {shown}") from error
        assert result.ok and not result.stderr, shown
        return result.stdout_text()


def listen(sock: socket.socket) -> int:
    sock.bind(("127.0.0.1", 0))
    sock.listen()
    sock.settimeout(STEP_SECONDS)
    return sock.getsockname()[1]


@contextmanager
def listener(receive_buffer: int = 0):
    with socket.socket() as sock:
        if receive_buffer:
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, receive_buffer)
        yield sock, listen(sock)


@contextmanager
def accepted(sock: socket.socket):
    with sock.accept()[0] as peer:
        peer.settimeout(STEP_SECONDS)
        yield peer


def receive(sock, length: int) -> bytes:
    data = bytearray()
    while len(data) < length:
        part = sock.recv(length - len(data))
        assert part, "the program closed the connection before the expected bytes arrived"
        data.extend(part)
    return bytes(data)


def read_to_end(sock) -> bytes:
    data = bytearray()
    while part := sock.recv(65536):
        data.extend(part)
    return bytes(data)


def reset_on_close(sock) -> None:
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("HH" if os.name == "nt" else "ii", 1, 0))


def ipv6_loopback() -> bool:
    try:
        with socket.socket(socket.AF_INET6) as probe:
            probe.bind(("::1", 0))
            return True
    except OSError:
        return False


__all__ = ["Checks", "Run", "STEP_SECONDS", "accepted", "free_port", "ipv6_loopback", "listen", "listener",
           "partial", "read_to_end", "receive", "reset_on_close", "same", "tcp_server"]
