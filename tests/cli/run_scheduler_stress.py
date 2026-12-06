"""Run concurrency fixtures under random worker counts and scheduler seeds.

Every fixture directory holds a cases.json that states the exact exit status,
stdout and stderr of each entry program. The language promises no order for
task start or completion, so a fixture's stated output must hold under every
schedule, on the register VM and in a native program alike. This runner
builds each native program once and then runs every case once per round on
each backend, each time with a worker count drawn from --workers and a fresh
XRAY_SCHEDULER_SEED. A case whose set_env pins XRAY_WORKERS keeps that count
and still gets a fresh seed. Any difference from the stated output, other
than the wall-clock warning about a cancelled task that keeps running, is a
failure: either the fixture depends on one schedule or the runtime is wrong.

Each failure prints the environment that reproduces it. The master seed,
printed at the start, replays the whole draw sequence with --seed. A program
the native backend does not build yet, or that LIR lowering refuses before the
VM runs it, is listed and skipped on that backend; the fixture's own lane owns
that refusal, and the other backend still runs it.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import json
import os
from pathlib import Path
import random
import re
import sys
import tempfile
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import proc
from xraytest.diagnostics import fixture_stderr

# Fixture directories whose programs spawn tasks, wait on channels or timers,
# or run task cleanup. Directories with a dedicated runner that asserts a
# worker-count-specific result (atomic_task_workers) are not listed.
DEFAULT_FIXTURES = (
    "await_cancel",
    "channel_blocking",
    "channel_local",
    "channel_select",
    "channel_timeout",
    "invoke_defer/suspending",
    "invoke_defer/task_exit",
    "invoke_try_assert",
    "main_affinity",
    "streams",
    "task_await",
    "task_background",
    "task_check_cancelled",
    "task_errors",
    "task_handles",
    "task_pinned",
    "task_scope",
    "thread_spawn",
    "time_sleep",
)
KINDS = ("CRASH", "RC", "CONTENT", "ORDER", "STDERR")
LOWERING_REFUSAL = "is not supported by LIR lowering yet"
COMPILE_ERROR = re.compile(r"^\S.*:\d+:\d+: error: ")
SANITIZER_MARKS = (b"ThreadSanitizer", b"AddressSanitizer", b"runtime error:", b"LeakSanitizer")
# The runtime warns when a task's step still runs 100 ms after its
# cancellation. The wall clock times that warning, and this runner starts more
# threads than there are processors on purpose, so even a short step can be
# descheduled past it. The warning is advice to the author, not program
# output, and is left out of the comparison.
CANCEL_ADVICE = re.compile(
    rb"^\[Warning\] task #\d+(?: \(.*?\))? still runs \d+ ms after its cancellation\b.*\n", re.M)
BACKENDS = ("native", "vm")


class Case:
    def __init__(self, name, source, expected, set_env):
        self.name, self.source, self.expected, self.set_env = name, source, expected, set_env
        self.executable = None


def load_cases(root, directories, selected):
    """Read every runnable case; refusal cases have no runtime output to check."""
    cases = []
    for directory in directories:
        fixtures = root / "tests/fixtures/lir_cli" / directory
        table = json.loads((fixtures / "cases.json").read_text(encoding="utf-8"))
        utf8 = any("source" in case for case in table.values())
        stdout_key, stderr_key = ("stdout_utf8", "stderr_utf8") if utf8 else ("stdout", "stderr")
        for name, case in table.items():
            if "source_error" in case or "lowering_error" in case or "setup" in case:
                continue
            label = f"{directory}/{name}"
            if selected and label not in selected and name not in selected:
                continue
            source = fixtures / case.get("source", f"{name}.xr")
            expected = (case["exit"], case[stdout_key].encode("utf-8"),
                        fixture_stderr(case[stderr_key], source))
            cases.append(Case(label, source, expected, case.get("set_env", {})))
    return cases


def classify(got, expected):
    """CRASH: a timeout or a signal. RC: another exit status. CONTENT: stdout
    lines added or lost. ORDER: the same stdout lines in another order.
    STDERR: stdout matches and only stderr differs."""
    if got[0] is None or got[0] < 0:
        return "CRASH"
    if got[0] != expected[0]:
        return "RC"
    if got[1] != expected[1]:
        return "ORDER" if sorted(got[1].splitlines()) == sorted(expected[1].splitlines()) else "CONTENT"
    return "STDERR"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--compiler", help="Use this native C provider")
    parser.add_argument("--fixtures", action="append", default=[],
                        help="Fixture directory under tests/fixtures/lir_cli; repeatable")
    parser.add_argument("--case", action="append", default=[],
                        help="Run only this case, as NAME or DIRECTORY/NAME; repeatable")
    parser.add_argument("--rounds", type=int, default=1000)
    parser.add_argument("--workers", default="1,2,4,8", help="Comma-separated worker counts to draw from")
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1))
    parser.add_argument("--seed", type=int, help="Master seed for the worker and scheduler seed draws")
    parser.add_argument("--timeout", type=float, default=30.0, help="Seconds allowed for one run")
    parser.add_argument("--backends", default=",".join(BACKENDS),
                        help="Comma-separated backends to run: native, vm or both")
    args = parser.parse_args()
    root, binary = args.root.resolve(), args.binary.resolve()
    workers = [int(value) for value in args.workers.split(",")]
    if args.rounds < 1 or args.jobs < 1 or not workers or min(workers) < 1:
        parser.error("rounds, jobs and every worker count must be positive")
    backends = [value for value in args.backends.split(",") if value]
    if not backends or set(backends) - set(BACKENDS) or len(set(backends)) != len(backends):
        parser.error("backends must name native, vm or both, once each")
    cases = load_cases(root, args.fixtures or DEFAULT_FIXTURES, set(args.case))
    if not cases:
        parser.error("no runnable cases matched")
    found = {case.name for case in cases} | {case.name.rsplit("/", 1)[1] for case in cases}
    if set(args.case) - found:
        parser.error("unknown cases: " + ", ".join(sorted(set(args.case) - found)))

    args.output.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="scheduler-stress-", dir=args.output.resolve()))
    environment = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1", XRAY_BACKTRACE="0")
    environment.pop("XRAY_WORKERS", None)
    environment.pop("XRAY_SCHEDULER_SEED", None)
    if os.name == "nt":
        environment["PATH"] = str(binary.parent) + os.pathsep + environment.get("PATH", "")
    local = threading.local()

    def scratch():
        # Each pool thread runs its programs in its own directory.
        if not hasattr(local, "cwd"):
            local.cwd = Path(tempfile.mkdtemp(prefix="cwd-", dir=work))
        return local.cwd

    def build(source):
        executable = work / "bin" / (source.parent.name + "__" + source.stem + (".exe" if os.name == "nt" else ""))
        command = [binary, "build", source, "-o", executable]
        if args.compiler:
            command += ["--cc", args.compiler]
        result = proc.run(command, cwd=scratch(), env=environment, timeout=120)
        ok = not result.returncode and not result.timed_out and executable.is_file()
        return source, executable if ok else None, result

    (work / "bin").mkdir()
    built, broken = {}, []
    if "native" in backends:
        with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
            for source, executable, result in pool.map(build, sorted({case.source for case in cases})):
                built[source] = executable
                if executable is None:
                    broken.append((source, result.returncode, result.stderr[-2000:]))
    for source, code, stderr in broken:
        reason = stderr.decode("utf-8", "replace").strip().splitlines()
        print(f"SKIP native {source.relative_to(root)}: exit={code} {reason[0] if reason else ''}", flush=True)
    for case in cases:
        case.executable = built.get(case.source)

    def lowers(source):
        # Checking and lowering finish before any task starts, so one run shows
        # whether the VM refuses the program; the refusal is the same under
        # every schedule.
        result = proc.run([binary, "run", source], cwd=scratch(), env=dict(environment, XRAY_WORKERS="1"),
                          timeout=args.timeout)
        lines = result.stderr.decode("utf-8", "replace").splitlines()
        refused = (result.returncode == 1 and not result.stdout and lines and
                   (lines[0].endswith(LOWERING_REFUSAL) or COMPILE_ERROR.match(lines[0]) is not None))
        return source, not refused, lines[0] if refused else ""

    refused = []
    if "vm" in backends:
        with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
            for source, ok, reason in pool.map(lowers, sorted({case.source for case in cases})):
                if not ok:
                    refused.append((source, reason))
    for source, reason in refused:
        print(f"SKIP vm {source.relative_to(root)}: {reason}", flush=True)
    refused_sources = {source for source, _ in refused}
    # A run is one case on one backend; native runs need a built program and
    # VM runs a program that lowering accepts.
    runs = [(case, backend) for case in cases for backend in backends
            if (backend == "native" and case.executable) or
            (backend == "vm" and case.source not in refused_sources)]

    master = args.seed if args.seed is not None else int.from_bytes(os.urandom(4), "little")
    rng = random.Random(master)
    print(f"{len(cases)} cases on {', '.join(backends)}: {len(runs)} runs per round, "
          f"{len(broken)} sources skipped on native, {len(refused)} on vm, {args.rounds} rounds, workers {workers}, "
          f"{args.jobs} jobs, master seed {master}", flush=True)

    def run(case, backend, count, seed):
        settings = dict(case.set_env)
        settings.setdefault("XRAY_WORKERS", str(count))
        settings["XRAY_SCHEDULER_SEED"] = str(seed)
        command = [case.executable] if backend == "native" else [binary, "run", case.source]
        result = proc.run(command, cwd=scratch(), env=dict(environment, **settings), timeout=args.timeout)
        code = None if result.timed_out else result.returncode
        return (code, result.stdout, CANCEL_ADVICE.sub(b"", result.stderr)), settings

    mismatches, total, started = [], 0, time.monotonic()
    tally = {}
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        for round_index in range(args.rounds):
            draws = [(case, backend, rng.choice(workers), rng.randrange(1, 1 << 31)) for case, backend in runs]
            futures = {pool.submit(run, case, backend, count, seed): (case, backend)
                       for case, backend, count, seed in draws}
            for future in concurrent.futures.as_completed(futures):
                case, backend = futures[future]
                got, settings = future.result()
                total += 1
                if got == case.expected:
                    continue
                kind = classify(got, case.expected)
                label = f"{case.name} [{backend}]"
                tally.setdefault(kind, {}).setdefault(label, 0)
                tally[kind][label] += 1
                replay = " ".join(f"{key}={value}" for key, value in sorted(settings.items()))
                program = case.executable if backend == "native" else f"{binary} run {case.source}"
                mismatches.append({"round": round_index, "case": case.name, "backend": backend, "kind": kind,
                                   "env": settings, "exit": got[0], "stdout": got[1].decode("utf-8", "replace"),
                                   "stderr": got[2].decode("utf-8", "replace")})
                # A sanitizer report is printed whole: a CI log may be all
                # that is left of a rare interleaving.
                report = any(mark in got[2] for mark in SANITIZER_MARKS)
                print(f"MISMATCH {kind} round {round_index} {label}: {replay} {program}\n"
                      f"  got  exit={got[0]} stdout={got[1][:300]!r} stderr={got[2][:300]!r}\n"
                      f"  want exit={case.expected[0]} stdout={case.expected[1][:300]!r} "
                      f"stderr={case.expected[2][:300]!r}", flush=True)
                if report:
                    print(got[2].decode("utf-8", "replace"), flush=True)
            if (round_index + 1) % 50 == 0 or round_index + 1 == args.rounds:
                print(f"round {round_index + 1}: {total} runs, {len(mismatches)} mismatches, "
                      f"{time.monotonic() - started:.0f}s", flush=True)

    print(f"done: {total} runs, {len(mismatches)} mismatches, {len(broken)} sources skipped on native, "
          f"{len(refused)} on vm")
    for kind in KINDS:
        for name, count in sorted(tally.get(kind, {}).items()):
            print(f"  {kind:7} {count:5} {name}")
    report = {"master_seed": master, "rounds": args.rounds, "workers": workers, "backends": backends,
              "cases": len(cases),
              "runs": total, "skipped": [str(source.relative_to(root)) for source, _, _ in broken],
              "skipped_vm": [str(source.relative_to(root)) for source, _ in refused],
              "mismatches": mismatches}
    (work / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"report: {work / 'report.json'}")
    return 1 if mismatches else 0


if __name__ == "__main__":
    raise SystemExit(main())
