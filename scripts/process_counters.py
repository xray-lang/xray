#!/usr/bin/env python3
"""Read a process's retired instructions and cycles from the host's own tools.

macOS reports both through `/usr/bin/time -l`; Linux through `perf stat` when
it is installed and permitted. Other hosts, or a tool that prints neither
number, yield None. Retired instructions barely move with system load or code
layout, so comparing them separates "the program did more work" from "the
same work ran at a different speed".
"""
from __future__ import annotations

from pathlib import Path
import re
import shutil
import subprocess
import sys

TIMEOUT = 300


def _number(pattern: str, text: str) -> int | None:
    match = re.search(pattern, text, re.MULTILINE)
    return int(match.group(1)) if match else None


def measure(argv: list, cwd: Path, env: dict | None = None) -> dict | None:
    """Run argv once and return {"tool", "instructions", "cycles", "returncode"}."""
    if sys.platform == "darwin" and Path("/usr/bin/time").exists():
        done = subprocess.run(["/usr/bin/time", "-l", *map(str, argv)], cwd=cwd, env=env,
                              capture_output=True, timeout=TIMEOUT)
        text = done.stderr.decode(errors="replace")
        instructions = _number(r"^\s*(\d+)\s+instructions retired", text)
        cycles = _number(r"^\s*(\d+)\s+cycles elapsed", text)
        tool = "time -l"
    elif sys.platform.startswith("linux") and shutil.which("perf"):
        done = subprocess.run(["perf", "stat", "-x", ",", "-e", "instructions,cycles", *map(str, argv)],
                              cwd=cwd, env=env, capture_output=True, timeout=TIMEOUT)
        text = done.stderr.decode(errors="replace")
        instructions = _number(r"^(\d+),[^,]*,instructions", text)
        cycles = _number(r"^(\d+),[^,]*,cycles", text)
        tool = "perf stat"
    else:
        return None
    if instructions is None or cycles is None:
        return None
    return {"tool": tool, "instructions": instructions, "cycles": cycles, "returncode": done.returncode}
