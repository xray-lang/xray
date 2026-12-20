"""Observe an ordinary process launch through its real inherited stdio."""
import os
import sys


cwd, quoted, empty = sys.argv[1:]
assert os.path.samefile(os.getcwd(), cwd)
assert quoted == 'quoted "value\\' and empty == ""
assert os.environ["XRAY_UNUSED"] == "other"
if os.name == "nt":
    import msvcrt

    for stream in (sys.stdin, sys.stdout, sys.stderr):
        msvcrt.setmode(stream.fileno(), os.O_BINARY)
incoming = sys.stdin.buffer.read()
assert incoming == b"ABC\x00\x80\xff"
sys.stdout.buffer.write(os.environ["XRAY_ARGV_FRAME_MESSAGE"].encode("ascii") + b" " + incoming)
sys.stderr.buffer.write(b"\xff\x80\x00\n")
raise SystemExit(23)
