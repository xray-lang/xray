#!/usr/bin/env python3
# xray - Lightweight typed scripting with native concurrency
# https://www.xray-lang.org
# Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
# Licensed under the MIT License
"""Check that the compiler agrees with the code it constructs.

A build with assertions checks constructed code in more ways than a release
build does. When such a check fails, the compiler is wrong and not the program,
but a user only sees a refusal. None of the programs that both backends run may
be refused that way, and none may be refused by the checks of borrows, unless
the refusal is what the program is there for.
"""
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

DIRECTORIES = ("stdlib", "demos", "tests/diff/cases", "tests/fixtures/xir_language")
PARTS = 4
LEAST_PROGRAMS = 700
REFUSED = re.compile(r"refused \d+ \d+:\d+ (?P<path>.+?\.xr): ")
# What the checks of constructed code say. All but the borrow conflicts mean that
# the compiler does not know what is wrong.
FAILURES = (
    "the compiler does not accept this code and cannot say why yet",
    "is not known well enough to check the borrows around it",
    "the program is too large to check",
    "constructed XIR failed checking",
    "E0382: ",
    "E0383: ",
)


def main() -> int:
    tool, root = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
    sources = sorted(path for name in DIRECTORIES for path in (root / name).rglob("*.xr"))
    with tempfile.TemporaryDirectory() as scratch:
        def part(index: int) -> subprocess.CompletedProcess:
            listing = Path(scratch) / f"programs-{index}.txt"
            listing.write_text("".join(f"{path}\n" for path in sources[index::PARTS]), encoding="utf-8")
            return subprocess.run([tool, "--functions", "--quiet", "--list", listing], cwd=root,
                                  capture_output=True, text=True, encoding="utf-8", errors="strict")
        with ThreadPoolExecutor(PARTS) as pool:
            runs = list(pool.map(part, range(PARTS)))
    lines = [line for run in runs for line in run.stdout.splitlines()]
    checked = sum(line.startswith("packet ") for line in lines)
    # Programs that no backend runs yet are listed with the reason.
    listed = {line.split("  #")[0].strip() for line in
              (root / "tests/diff/known_failures_not_comparable.txt").read_text(encoding="utf-8").splitlines()}

    def meant(line: str) -> bool:
        path = Path(REFUSED.match(line)["path"])
        return path.with_suffix(".reject").exists() or path.relative_to(root).as_posix() in listed
    wrong = [line for line in lines if REFUSED.match(line) and any(text in line for text in FAILURES) and not meant(line)]
    broken = [run for run in runs if run.returncode]
    for run in broken:
        print(f"hirdump exited with {run.returncode}")
        sys.stderr.write(run.stderr[-20000:])
    for line in wrong:
        print(line)
    print(f"{len(sources)} programs, {checked} accepted, {len(wrong)} with wrong code")
    if checked < LEAST_PROGRAMS:
        print(f"fewer than {LEAST_PROGRAMS} programs were accepted")
    return 1 if broken or wrong or checked < LEAST_PROGRAMS else 0


if __name__ == "__main__":
    sys.exit(main())
