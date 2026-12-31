"""Pass real binary pipes to the borrowed standard stream fixture."""

import os
import subprocess
import sys


def check_child(binary, mode, stdin, stdout):
    child = subprocess.run([binary, mode], stdin=stdin, stdout=stdout, stderr=subprocess.PIPE, timeout=50)
    if child.returncode or child.stderr != (b"" if mode == "broken" else PAYLOAD):
        raise AssertionError((mode, child.returncode, child.stdout, child.stderr))
    if mode != "broken" and child.stdout != b"crt" + PAYLOAD:
        raise AssertionError((mode, child.stdout))


PAYLOAD = b"A\r\n\x00\x1a\xffB\n"
if __name__ == "__main__":
    for name in ("short", "eof"):
        reader, writer = os.pipe()
        with os.fdopen(reader, "rb") as input_stream, os.fdopen(writer, "wb", buffering=0) as peer:
            if peer.write(PAYLOAD) != len(PAYLOAD):
                raise AssertionError("short fixture write")
            # A single transfer must return available bytes even with a live writer.
            if name == "eof":
                peer.close()
            check_child(sys.argv[1], name, input_stream, subprocess.PIPE)
    reader, writer = os.pipe()
    os.close(reader)
    with os.fdopen(writer, "wb") as broken:
        check_child(sys.argv[1], "broken", subprocess.DEVNULL, broken)
