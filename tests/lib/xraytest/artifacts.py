"""The output folders of one run of a test script, removed when the run passes.

A run compiles hundreds of small programs, and nothing reads them once every
check has passed. Kept, they add more than a gigabyte per run of the suite to
the build tree. A failing run keeps its folders and names them, so the commands
and outputs behind the failure stay available. A run that is killed at its time
limit cannot clean up either, and also leaves its folders behind.

XRAY_TEST_KEEP_OUTPUT keeps the folders of a passing run as well. CI sets it for
the jobs that upload them. It is separate from XRAY_TEST_KEEP_TMP, which keeps
the workspaces under the temporary directory of the system.
"""

from __future__ import annotations

import os
import shutil
import sys
import tempfile
from pathlib import Path

from . import platform

_attempts: list[str] = []


def attempt_folder(prefix, parent=None) -> Path:
    """Create a folder that only this run writes to, under `parent` if given."""
    folder = tempfile.mkdtemp(prefix=prefix, dir=parent)
    _attempts.append(os.path.abspath(folder))
    return Path(folder)


def run_attempt(main):
    """Return the status of `main`, then settle the folders that it created.

    The status decides, not a call at the end of `main`: this way an early
    return after a pass cleans up too, and no failure can.
    """
    passed = False
    try:
        status = main()
        passed = not status
        return status
    except SystemExit as error:
        passed = not error.code
        raise
    finally:
        _settle(passed)


def _settle(passed):
    keep = not passed or platform.env_flag("XRAY_TEST_KEEP_OUTPUT")
    while _attempts:
        folder = _attempts.pop()
        if not keep:
            shutil.rmtree(folder, ignore_errors=True)
        # A file that is still open on Windows must not fail a passing test.
        if os.path.isdir(folder):
            print(f"[xraytest] test output kept in {folder}", file=sys.stderr, flush=True)
