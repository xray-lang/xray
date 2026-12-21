"""Matching compiler output against a `.expected` sibling file.

The rule every diagnostic gate shares: each non-empty line of the expected file
must appear somewhere in the output as a literal substring. Lines are literal,
not patterns -- a diagnostic that happens to contain regex metacharacters must
not silently match something else.

No ANSI stripping happens here, and none is needed: xray emits plain,
un-coloured diagnostics whenever stderr is not a terminal (xr_diag_use_color in
src/frontend/xdiag_fmt.h), and a runner always captures through a pipe.
"""

import re
from pathlib import Path
from typing import Sequence


def expected_lines(path: Path) -> list[str]:
    """Non-empty lines of an expected-diagnostics file, in order.

    A missing file yields no requirements, matching the shell runners: the
    caller decides whether that is an error for its gate.
    """
    if not path.is_file():
        return []
    return [line for line in path.read_text(encoding="utf-8").splitlines() if line]


def missing_lines(output: str, expected: Sequence[str]) -> list[str]:
    """Expected lines absent from output, in the order they were declared."""
    return [line for line in expected if line not in output]


def fixture_stderr(expected: str, source: Path) -> bytes:
    """Substitute an exact runtime location in a fixture's stderr."""
    raw = str(source)
    escaped = "".join(
        f"\\x{ord(ch):02x}" if ch == "\\" or ord(ch) < 32 or ord(ch) == 127 else ch
        for ch in raw
    )
    return expected.replace("{source}", escaped).replace("{raw_source}", raw).encode("utf-8")


def stdlib_site(stderr: bytes) -> bytes:
    """Name a fault site inside the standard library by its module file alone.

    The install directory belongs to the host, and the line moves with every
    edit of the module, so a fixture states only which module raised the fault.
    """
    return re.sub(rb"(?m)^    at [^\n]*[/\\]stdlib[/\\](\w+)[/\\](\w+\.xr):\d+:\d+(?=\r?$)",
                  rb"    at {stdlib}/\1/\2", stderr)
