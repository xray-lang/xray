#!/usr/bin/env python3
"""Run the HTTP server demo on both backends and compare every reply.

The demo serves until it is stopped and names a fixed port, so the program runs with
a free port in place of it. The test waits until the server accepts a connection,
sends the requests, checks that the server still runs, and stops it.

Usage: run_http_server_demo.py --compiler XRAY
"""

from __future__ import annotations

import argparse
import http.client
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/lib"))

from xraytest import proc  # noqa: E402
from xraytest.ports import free_port  # noqa: E402

DEMO = ROOT / "demos/06-networking/http_server.xr"
PORT = "3000"
HELLO = '{"message":"Hello from Xray!","method":"GET","path":"/api/hello"}'
# method, path, body, status, reply, headers
REQUESTS = (
    ('GET', '/', None, 200, 'Welcome to Xray HTTP Server!', {}),
    ('GET', '/api/hello', None, 200, HELLO, {}),
    ('POST', '/api/echo', '{"msg":"hi"}', 200, '{"echo":"{\\"msg\\":\\"hi\\"}","length":12}', {}),
    ('POST', '/api/echo', '', 200, '{"echo":"","length":0}', {}),
    ('GET', '/api/greet?name=Ann', None, 200, '{"greeting":"Hello, Ann!"}', {}),
    ('GET', '/api/greet', None, 200, '{"greeting":"Hello, World!"}', {}),
    ('GET', '/api/greet??name=Ann', None, 200, '{"greeting":"Hello, World!"}', {}),
    ('GET', '/api/redirect', None, 302, 'Redirecting...', {'Location': '/api/hello'}),
    ('GET', '/api/missing', None, 404, 'Not Found', {}),
    ('GET', '/api/hello', None, 200, HELLO, {}),
)


def exchange(port: int, request: tuple, timeout: float) -> str | None:
    """Send one request and describe how its reply differs."""
    method, path, body, status, reply, headers = request
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=timeout)
    try:
        connection.request(method, path, None if body is None else body.encode("utf-8"))
        response = connection.getresponse()
        actual = response.status, response.read().decode("utf-8"), {name: response.getheader(name) for name in headers}
    except (OSError, http.client.HTTPException, UnicodeDecodeError) as error:
        return f"{method} {path}: no reply: {error!r}"
    finally:
        connection.close()
    expected = status, reply, headers
    return None if actual == expected else f"{method} {path}: expected {expected!r}, got {actual!r}"


def accepts(port: int) -> bool:
    try:
        socket.create_connection(("127.0.0.1", port), timeout=1).close()
        return True
    except OSError:
        return False


def talk(server: subprocess.Popen, port: int, deadline: float) -> str | None:
    while not accepts(port):
        if server.poll() is not None:
            return "server ended before it accepted a connection"
        if time.monotonic() >= deadline:
            return "server accepted no connection"
        time.sleep(0.02)
    for request in REQUESTS:
        fault = exchange(port, request, max(0.1, deadline - time.monotonic()))
        if fault is not None:
            return fault
    return "server ended after its replies" if server.poll() is not None else None


def serve(command: list[str], port: int, folder: Path) -> str | None:
    """Run the server until all replies were compared, and describe the first fault."""
    group = {} if os.name == "nt" else {"start_new_session": True}
    server = subprocess.Popen(command, cwd=folder, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, **group)
    try:
        fault = talk(server, port, time.monotonic() + proc.scaled_timeout(30))
    finally:
        if server.poll() is None:
            # The server may still end by itself before the signal reaches it.
            with proc.terminate_tree(server) as limit:
                output, _ = server.communicate(timeout=limit)
        else:
            output, _ = server.communicate()
    if fault is None and not output.startswith(f"Server starting on http://localhost:{port}".encode()):
        fault = "server did not name its address"
    return None if fault is None else f"{command}\n{fault}\n{output.decode('utf-8', 'replace')}"


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--compiler", type=Path, required=True)
    compiler = str(parser.parse_args().compiler.resolve())
    text = DEMO.read_text(encoding="utf-8")
    if PORT not in text:
        raise ValueError(f"{DEMO.name} no longer names port {PORT}")
    with tempfile.TemporaryDirectory() as temporary:
        folder = Path(temporary)
        source, program = folder / DEMO.name, folder / "http_server.exe"
        for command in ([compiler, "run", str(source)], [str(program)]):
            port = free_port()
            source.write_text(text.replace(PORT, str(port)), encoding="utf-8")
            if command[0] == str(program):
                built = proc.run([compiler, "build", str(source), "-o", str(program)], cwd=folder, timeout=120)
                if built.returncode:
                    raise SystemExit(built.stderr.decode("utf-8", "replace"))
            fault = serve(command, port, folder)
            if fault is not None:
                raise SystemExit(fault)
    print(f"{len(REQUESTS)} requests on both backends")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
