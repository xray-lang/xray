"""A system that refuses threads or does not answer name lookups.

`hostfault.c` stands in for the system. Nothing here fails because something takes long: the
library counts refusals, and a lookup waits until this test lets it go.
"""

from __future__ import annotations

import os
import re
import select
import time
from contextlib import contextmanager
from pathlib import Path

import needs
from guest import ROOT, Checks, Guest, same
from needs import NEEDS
from threads import limits

CHECKS = Checks()
LOADER = "DYLD_INSERT_LIBRARIES" if os.uname().sysname == "Darwin" else "LD_PRELOAD"


class Fault:
    """A program that runs on the faulty system."""

    def __init__(self, child, held: int, gate: int):
        self.child, self.held, self.gate = child, held, gate
        self.names = b""

    def wait_for_lookups(self, count: int) -> None:
        """Until COUNT lookups wait for an answer. The program closes its end when it ends."""
        while (begun := self.names.count(b"\n")) < count:
            left = self.child.deadline - time.monotonic()
            ready = left > 0 and select.select([self.held], [], [], left)[0]
            assert ready, f"only {begun} lookups of {count} began"
            more = os.read(self.held, 65536)
            assert more, f"the program ended before {count} lookups: {self.child.finish()}"
            self.names += more

    def answer(self) -> None:
        """Every lookup that waits gets its answer, and so does every later one."""
        os.close(self.gate)
        self.gate = -1


@contextmanager
def faulty(guest: Guest, workers: int, cwd: Path, settings: dict[str, str]):
    held, held_end = os.pipe()
    gate_end, gate = os.pipe()
    environment = {**limits(None, workers), LOADER: str(guest.faults), "HOSTFAULT_HELD": str(held_end),
                   "HOSTFAULT_GATE": str(gate_end), **settings}
    with needs.unless_hung(), guest.start(cwd=cwd, settings=environment, pass_fds=(held_end, gate_end)) as child:
        os.close(held_end)
        os.close(gate_end)
        fault = Fault(child, held, gate)
        try:
            yield fault
        finally:
            os.close(held)
            if fault.gate >= 0:
                os.close(fault.gate)


def refusing(guest: Guest, workers: int, threads: int, **settings: str) -> tuple[int, str, str]:
    """A run on a system that starts THREADS threads and refuses the others."""
    cwd = guest.directory()
    os.mkfifo(cwd / "data.fifo")
    with faulty(guest, workers, cwd, {"HOSTFAULT_THREADS": str(threads), **settings}) as fault:
        return fault.child.finish()


def works_or_says_why(guest: Guest, workers: int) -> None:
    needs.works_or_says_why(guest, workers, lambda threads: refusing(guest, workers, threads))


def works_once_threads_start_again(guest: Guest, workers: int) -> None:
    """Nothing but the next attempts shows a program that the system has recovered."""
    for threads in (0, 1):
        same(refusing(guest, workers, threads, HOSTFAULT_REFUSALS="5"), (0, NEEDS[guest.source.stem][0], ""))


for program in NEEDS:
    CHECKS.of(program, workers=(1, 2, 4))(works_or_says_why)
    CHECKS.of(program, workers=(1, 2, 4))(works_once_threads_start_again)


@CHECKS.of("capacity")
def reports_the_limit_without_a_thread(guest: Guest) -> None:
    """One thread more than the limit blocks, the monitor sees it, and no thread is left
    that could write the report."""
    status, output, report = refusing(guest, 1, 2, **limits(1, 1))
    source = (ROOT / "stdlib/io/io.xr").read_text(encoding="utf-8")
    line = next(number for number, text in enumerate(source.splitlines(), 1) if "__fileOpen(path.toString())" in text)
    assert (status, output) == (1, "") and re.fullmatch(
        r"\[Fatal\] E0704: blocking call thread limit exhausted \(2 blocked, 1 tasks waiting, limit 1\)\n"
        rf"  2 stopped in __fileOpen at [^\n]*io\.xr:{line}:\d+\n", report), (status, output, report)


@contextmanager
def unanswered(guest: Guest, workers: int, names: int):
    """A program that looks names up, once NAMES of them wait for an answer."""
    cwd = guest.directory()
    with faulty(guest, workers, cwd, {}) as fault:
        fault.wait_for_lookups(names)
        (cwd / "waits").touch()
        yield fault


@CHECKS.of("beside", workers=(1, 2))
def answers_the_next_name(guest: Guest, workers: int) -> None:
    with unanswered(guest, workers, 1) as fault:
        fault.child.wait_for("answered")
        fault.answer()
        same(fault.child.finish(), (0, "true\ntrue\n", ""))


@CHECKS.of("queued", workers=(1, 2))
def gives_up_a_name_that_waits_for_its_turn(guest: Guest, workers: int) -> None:
    with unanswered(guest, workers, 64) as fault:
        fault.child.wait_for("cancelled")
        fault.answer()
        same(fault.child.finish(), (0, "cancelled\n64\n", ""))
        # The system never heard of the last name.
        same((fault.names.count(b"\n"), os.read(fault.held, 1)), (64, b""))


@CHECKS.of("limit", workers=(1, 2))
def counts_the_lookup(guest: Guest, workers: int) -> None:
    with faulty(guest, workers, guest.directory(), {}) as fault:
        fault.child.wait_for("gave_up")
        fault.answer()
        same(fault.child.finish(), (0, "true true\n", ""))


@CHECKS.of("unanswered", workers=(1, 2))
def ends_without_the_answer(guest: Guest, workers: int) -> None:
    with unanswered(guest, workers, 1) as fault:
        same(fault.child.finish(), (0, "cancelled\n", ""))


@CHECKS.of("network_waits", workers=(1, 2, 8))
def cancels_every_wait(guest: Guest, workers: int) -> None:
    with unanswered(guest, workers, 50) as fault:
        same(fault.child.finish(), (0, "100 100 0\n", ""))
