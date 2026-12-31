"""The standard streams of a program: when bytes arrive, and what happens when they cannot."""

from __future__ import annotations

import errno
import os
import subprocess
from contextlib import contextmanager

from guest import ROOT, WINDOWS, Checks, Guest, lines, same
from xraytest.diagnostics import fixture_stderr

CHECKS = Checks()


@CHECKS.of("lines")
def each_line_when_it_arrives(guest: Guest) -> None:
    """The answer to a line comes before the next line is sent."""
    with guest.start(cwd=guest.directory(), stdin=subprocess.PIPE) as child:
        for sent, answer in ((b"first\n", "[first]\n"), ("第二\r\n".encode(), "[第二]\n"), (b"\n", "[]\n")):
            child.process.stdin.write(sent)
            child.process.stdin.flush()
            same(child.process.stdout.readline().decode("utf-8"), answer)
        same(child.finish(b"no end of line"), (0, "[no end of line]\nend\n", ""))


@CHECKS.of("lines")
def input_that_is_no_text(guest: Guest) -> None:
    same(guest.run(cwd=guest.directory(), stdin=b"good\n\xff\xfe\nnever read\n"),
         (0, "[good]\nnot UTF-8 text: <stdin>\n", ""))


@CHECKS.of("whole")
def input_of_many_chunks(guest: Guest) -> None:
    same(guest.run(cwd=guest.directory(), stdin=b"alpha\n" + b"e" * 262144 + b"\nbeta\nomega\n"),
         (0, "262162\ntrue\ntrue\ntrue\n", ""))


@CHECKS.of("order")
def one_order_for_all_writers(guest: Guest) -> None:
    expected = lines(*(f"{word} {i}" for i in range(300) for word in ("print", "file", "again", "module")))
    cwd = guest.directory()
    same(guest.run(cwd=cwd), (0, expected, ""))
    with (cwd / "output").open("xb") as output, guest.start(cwd=cwd, stdout=output) as child:
        same(child.finish(), (0, "", ""))
    same((cwd / "output").read_bytes(), expected.encode())


@contextmanager
def refusing(sink: str, cwd):
    """A stream that takes no byte: a pipe without a reader, or a file open for reading."""
    if sink == "pipe":
        read_end, write_end = os.pipe()
        os.close(read_end)
        with os.fdopen(write_end, "wb", buffering=0) as stream:
            yield stream
    else:
        path = cwd / "read-only"
        path.write_bytes(b"")
        with path.open("rb") as stream:
            yield stream
        same(path.read_bytes(), b"")


def lost_output(guest: Guest, place: str) -> None:
    cwd = guest.directory()
    system = "win32=5" if WINDOWS else f"errno={errno.EBADF}"
    for sink, report in (("pipe", ""),
                         ("read-only", f"xray: output write failed at {{source}}:{place}-{place} [{system}]\n")):
        with refusing(sink, cwd) as stream, guest.start(cwd=cwd, stdout=stream) as child:
            same((sink, child.finish()), (sink, (74, "", fixture_stderr(report, guest.source).decode())))


@CHECKS.of("lost")
def print_that_fails(guest: Guest) -> None:
    same(guest.run(cwd=guest.directory()), (0, "a\nb\n", ""))
    lost_output(guest, "1:1")


@CHECKS.of("cleanup")
def print_that_fails_while_unwinding(guest: Guest) -> None:
    same(guest.run(cwd=guest.directory()), (1, "inner\n", fixture_stderr(
        "outer\n[Uncaught Cancellation] at {source}:11:5-11:5\n", guest.source).decode()))
    lost_output(guest, "9:13")


@CHECKS.of("explicit", side=("stdout", "stderr"))
def write_that_reports(guest: Guest, side: str) -> None:
    cwd, name = guest.directory(), f"<{side}>"
    same(guest.run(cwd=cwd), (0, "out written\n", "err"))
    read_only = f"permission denied: {name}" if WINDOWS else f"cannot write {name}: file is not open for writing"
    for sink, refused in (("pipe", f"cannot write {name}: broken pipe"), ("read-only", read_only)):
        with refusing(sink, cwd) as stream, guest.start(cwd=cwd, **{side: stream}) as child:
            answer = (0, "", refused) if side == "stdout" else (0, f"out {refused}\n", "")
            same((sink, child.finish()), (sink, answer))


OTHER_SOURCES = {"whole": ROOT / "tests/diff/cases/semantics/stdlib/io_read_stdin_shared_core.xr"}
