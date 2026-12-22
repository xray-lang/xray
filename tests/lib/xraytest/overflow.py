"""The overflow checks of the programs that the suites run.

Every program runs with the checks at `panic`: an overflow that nobody meant
ends it. A program that tests how integers wrap says so in its own source:

    // overflow-checks: off
"""

from __future__ import annotations

import re
from pathlib import Path

WRAPS = re.compile(rb"^// overflow-checks: off\s*$", re.MULTILINE)


def overflow_checks(source: Path | bytes) -> str:
    """The option of `xray run`, `build` and `test` for one program."""
    data = source if isinstance(source, bytes) else source.read_bytes()
    return "--overflow-checks=" + ("off" if WRAPS.search(data) else "panic")
