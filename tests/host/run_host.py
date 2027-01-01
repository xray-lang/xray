#!/usr/bin/env python3
"""Programs in surroundings that this process makes, on both backends.

    run_host.py --binary build/xray --output build/host [--faults LIBRARY | --limits] [CHECK...]

The programs are in `programs`. A check prepares files, limits, streams or child
processes, runs one program among them and looks at what is left. CHECK selects the
checks whose names contain it. A program whose files and result can simply be stated
belongs into a catalogue of `tests/programs/run_programs.py` instead.

With the library that `hostfault.c` makes, the checks are those of a system that refuses
threads or does not answer. They need a loader that puts a library before the system's,
so Windows has none, and a build whose sanitizer stands in for the same functions has none.

With --limits the system itself limits the threads and the processors of a program. A Linux
without a systemd for its users cannot, and then nothing runs, which is a failure where
XRAY_TEST_REQUIRE_LIMITS is set: on a machine that is there to run these checks.
"""

from __future__ import annotations

import argparse
import os
import sys
from functools import partial
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from guest import ROOT, Guest  # noqa: E402

import files  # noqa: E402
import limits  # noqa: E402
import processes  # noqa: E402
import streams  # noqa: E402
import threads  # noqa: E402
from xraytest.artifacts import attempt_folder, run_attempt  # noqa: E402
from xraytest.platform import env_flag  # noqa: E402
from xraytest.products import BACKENDS, build_products, run_checks  # noqa: E402

BESIDE = [*files.CHECKS, *streams.CHECKS, *processes.CHECKS, *threads.CHECKS]
SOURCES = {path.stem: path for path in (HERE / "programs").glob("*.xr")} | streams.OTHER_SOURCES

# CTest knows it as the exit status of a test that did not run.
NOT_RUN = 77


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    surroundings = parser.add_mutually_exclusive_group()
    surroundings.add_argument("--faults", type=Path, metavar="LIBRARY")
    surroundings.add_argument("--limits", action="store_true")
    parser.add_argument("checks", nargs="*", metavar="CHECK")
    args = parser.parse_args()
    if args.limits and (reason := limits.missing()):
        print(f"not run: {reason}")
        return 1 if env_flag("XRAY_TEST_REQUIRE_LIMITS") else NOT_RUN
    args.output.mkdir(parents=True, exist_ok=True)
    binary, folder = args.binary.resolve(), attempt_folder("host-", args.output).resolve()
    groups = [(BESIDE, None), (threads.ALONE, 1)]
    if args.faults:
        import faults
        groups = [(faults.CHECKS, None)]
    if args.limits:
        groups = [(limits.CHECKS, None)]
    programs = {check.program: SOURCES[check.program] for checks, _ in groups for check in checks}
    environment = dict(os.environ, XRAY_STDLIB_PATH=str(ROOT / "stdlib"), NO_COLOR="1")
    products = build_products(binary, programs, folder, environment)

    def on_both(checks) -> list:
        """The chosen checks on each backend."""
        named = [(f"{check.name} on {backend}", partial(check, Guest(
            backend, programs[check.program], products[check.program][backend].command,
            products[check.program][backend].environment, folder, binary, args.faults and args.faults.resolve())))
            for check in checks for backend in BACKENDS]
        return [check for check in named if not args.checks or any(text in check[0] for text in args.checks)]

    chosen = [(on_both(checks), jobs) for checks, jobs in groups]
    failed = [run_checks(group, jobs=jobs) for group, jobs in chosen if group]
    if not failed:
        parser.error(f"no check has a name with {', '.join(args.checks)}")
    return max(failed)


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
