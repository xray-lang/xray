"""Drive a server example, which runs until it is stopped.

A session names the port the example is written with and the requests to send.
The program runs on a free port instead; the session waits until it accepts a
connection, compares every reply, checks that the program still runs, and
stops it.
"""
from __future__ import annotations

import http.client
import json
import os
from pathlib import Path
import socket
import subprocess
import time

from xraytest import proc

FIELDS = {"method", "path", "body", "status", "reply", "headers"}


def load(case: dict, root: Path) -> dict | None:
    """Return the reviewed session of a case, or None for a program that ends."""
    if case.get("session") is None:
        return None
    session = json.loads((root / case["session"]).read_text(encoding="utf-8"))
    requests = session.get("requests")
    if set(session) != {"port", "requests"} or type(session["port"]) is not int or not requests:
        raise ValueError(f"{case['id']}: invalid server session")
    for request in requests:
        if set(request) - FIELDS or not {"method", "path", "status", "reply"} <= set(request):
            raise ValueError(f"{case['id']}: invalid server request {request!r}")
    return session


def free_port() -> int:
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def on_port(session: dict, text: str, port: int) -> str:
    """The example as written, except for the port that it listens on."""
    if str(session["port"]) not in text:
        raise ValueError("the server example no longer names its port")
    return text.replace(str(session["port"]), str(port))


def _exchange(port: int, request: dict, timeout: float) -> str | None:
    """Send one request and describe how its reply differs."""
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=timeout)
    try:
        body = request.get("body")
        connection.request(request["method"], request["path"], None if body is None else body.encode("utf-8"))
        response = connection.getresponse()
        text = response.read().decode("utf-8")
        headers = {name: response.getheader(name) for name in request.get("headers", {})}
    except (OSError, http.client.HTTPException, UnicodeDecodeError) as error:
        return f"no reply: {error!r}"
    finally:
        connection.close()
    actual = (response.status, text, headers)
    expected = (request["status"], request["reply"], request.get("headers", {}))
    return None if actual == expected else f"expected {expected!r}, got {actual!r}"


def _accepts(port: int) -> bool:
    try:
        socket.create_connection(("127.0.0.1", port), timeout=1).close()
        return True
    except OSError:
        return False


def _talk(server: subprocess.Popen, session: dict, port: int, deadline: float) -> str | None:
    while not _accepts(port):
        if server.poll() is not None:
            return "server ended before it accepted a connection"
        if time.monotonic() >= deadline:
            return "server accepted no connection"
        time.sleep(0.05)
    for request in session["requests"]:
        fault = _exchange(port, request, max(0.1, deadline - time.monotonic()))
        if fault is not None:
            return f"{request['method']} {request['path']}: {fault}"
    return "server ended after its replies" if server.poll() is not None else None


def run(session: dict, port: int, argv: list, *, cwd: Path, env: dict, timeout: float) -> proc.ProcResult:
    """Run the server for one session; exit 0 means that every reply matched.

    timeout is the limit in an ordinary build for the start and all requests.
    """
    timeout = proc.scaled_timeout(timeout)
    group = {} if os.name == "nt" else {"start_new_session": True}
    server = subprocess.Popen([str(arg) for arg in argv], cwd=cwd, env=env, stdin=subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, **group)
    try:
        fault = _talk(server, session, port, time.monotonic() + timeout)
    finally:
        ended = server.poll()
        if ended is None:
            # The server may still end by itself before the signal reaches it.
            with proc.terminate_tree(server) as limit:
                stdout, stderr = server.communicate(timeout=limit)
        else:
            stdout, stderr = server.communicate()
    stdout = stdout.replace(str(port).encode(), str(session["port"]).encode()).replace(b"\r\n", b"\n")
    if fault is None:
        return proc.ProcResult(tuple(argv), 0, stdout, stderr, False)
    return proc.ProcResult(tuple(argv), ended or 1, stdout, fault.encode("utf-8") + b"\n" + stderr, False)
