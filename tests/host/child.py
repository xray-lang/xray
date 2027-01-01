"""The other programs that the checks of child processes start, chosen by the first argument."""

import os
import socket
import subprocess
import sys
import time
from pathlib import Path


def connect(name: str) -> socket.socket:
    """The test holds the other end, and so it sees when this process is over."""
    connection = socket.create_connection(("127.0.0.1", int(os.environ["XRAY_TEST_PORT"])), timeout=60)
    connection.sendall(name.encode() + b"\n")
    assert connection.recv(1) == b"1"
    return connection


mode, argument = sys.argv[1:3]
if mode == "bytes":
    sys.stdout.buffer.write(bytes(range(256)) * 12000)
    sys.stderr.buffer.write(b"\0\xff")
    sys.exit(4)
elif mode == "parent":
    subprocess.Popen([sys.executable, __file__, "survive", argument], stdin=subprocess.DEVNULL,
                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    sys.exit(6)
elif mode == "survive":
    connect(argument).sendall(b"alive")
elif mode == "wait":
    connection = connect(argument)
    Path(argument).touch()
    connection.recv(1)
elif mode == "idle":
    Path(argument).touch()
    time.sleep(600)
elif mode == "leave":
    subprocess.Popen([sys.executable, __file__, "wait", argument], stdin=subprocess.DEVNULL,
                     stdout=subprocess.DEVNULL, start_new_session=True)
    time.sleep(600)
elif mode == "signal":
    Path(argument).touch()
    sys.stdin.buffer.read(1)
elif mode == "echo":
    cwd, quoted, empty = sys.argv[2:]
    assert os.path.samefile(os.getcwd(), cwd)
    assert quoted == 'quoted "value\\' and empty == ""
    assert os.environ["XRAY_UNUSED"] == "other"
    if os.name == "nt":
        import msvcrt

        for stream in (sys.stdin, sys.stdout, sys.stderr):
            msvcrt.setmode(stream.fileno(), os.O_BINARY)
    data = sys.stdin.buffer.read()
    assert data == b"ABC\x00\x80\xff"
    sys.stdout.buffer.write(os.environ["XRAY_MESSAGE"].encode("ascii") + b" " + data)
    sys.stderr.buffer.write(b"\xff\x80\x00\n")
    sys.stdout.flush()
    sys.stderr.flush()
    sys.exit(23)
