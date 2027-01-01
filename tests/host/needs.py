"""How many threads some programs need, and what each does when the system starts fewer."""

from __future__ import annotations

import re
import threading
import time
from contextlib import contextmanager
from typing import Callable

from guest import Guest

# What each program prints, and how many threads beside the main one it needs for that with
# one worker and with more. The main thread computes alone. A lookup and a connection have a
# thread of the runtime. A blocked thread needs one that takes its other tasks over, and with
# one worker also the monitor, which finds it blocked. A pinned task has a thread of its own
# beside the monitor. What `talk` needs depends on how many workers start before its services.
NEEDS = {
    "compute": ("64\n", 0, 0),
    "lookup": ("true\n", 1, 1),
    "dial": ("connected\n", 1, 1),
    "both_ends": ("66\n", 2, 1),
    "later": ("66\n", 2, 1),
    "pinned": ("7\n", 2, 2),
    "talk": ("3 true\n", None, None),
}
REFUSED = re.compile(r"\[Fatal\] E0708: the system refuses to start another thread \([^\n]+\)\n(?:  [^\n]+\n)+")

HUNG = threading.Event()


@contextmanager
def unless_hung():
    """Around each run. The first program that hangs is the finding, and every other one that hangs
    would take its whole limit."""
    assert not HUNG.is_set(), "not run, because another program hung"
    try:
        yield
    except TimeoutError:
        HUNG.set()
        raise


def works_or_says_why(guest: Guest, workers: int, run: Callable[[int], tuple[int, str, str]]) -> None:
    """RUN gives the end of the program on a system that starts that many threads beside the main one."""
    output, one, more = NEEDS[guest.source.stem]
    need = one if workers == 1 else more
    for threads in range(5):
        begin = time.monotonic()
        status, printed, report = run(threads)
        where = f"{threads} threads: {(status, printed, report)}"
        if (status == 0) if need is None else threads >= need:
            assert (status, printed, report) == (0, output, ""), where
        else:
            assert (status, printed) == (1, "") and REFUSED.fullmatch(report), where
            assert time.monotonic() - begin >= 1, f"{where}: it gave up before a second of attempts"
