"""Run concurrency fixtures under random worker counts and scheduler seeds.

Every fixture directory holds a cases.json that states the exact exit status,
stdout and stderr of each entry program. The language promises no order for
task start or completion, so a fixture's stated output must hold under every
schedule, on the register VM and in a native program alike. This runner
prebuilds runnable native programs and then runs every case once per round on
each backend, each time with a worker count drawn from --workers and a fresh
XRAY_SCHEDULER_SEED. A case whose set_env pins XRAY_WORKERS keeps that count
and still gets a fresh seed. Any difference from the stated output, other
than the wall-clock warning about a cancelled task that keeps running, is a
failure: either the fixture depends on one schedule or the runtime is wrong.

Each failure prints the environment that reproduces it. The master seed,
printed at the start, replays the whole draw sequence with --seed. Each
registered lowering refusal must match its original diagnostic on every
draw. Native build and C emission have separate empty output directories.
When lowering succeeds, the original runtime assertions apply.
"""

from __future__ import annotations

import argparse
import base64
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
from xraytest import lir_refusal, proc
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
KINDS = ("CRASH", "RC", "CONTENT", "ORDER", "STDERR", "CHECK", "BUILD", "REFUSAL")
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
    def __init__(self, name, source, expected, set_env, native_error):
        self.name, self.source, self.expected, self.set_env = name, source, expected, set_env
        self.native_error = native_error
        self.key = "test_scheduler_stress/" + name
        self.diagnostic = self.origin = None

    def configure(self, root, spec):
        if self.native_error or self.source != root / spec["entry"]:
            raise ValueError(f"Conflicting scheduler refusal for {self.name}")
        if spec["origin"] == "entry":
            self.origin = self.source
        elif spec["origin"] == lir_refusal.CORE_ASSERTIONS:
            self.origin = lir_refusal.CORE_ASSERTIONS
        else:
            raise ValueError(f"Unexpected diagnostic origin for {self.name}")
        self.diagnostic = spec["diagnostic"]

    def matches(self, result, paranoid):
        if self.native_error:
            return result == (1, b"", f"{self.source}{self.native_error}\n".encode())
        return self.diagnostic and lir_refusal.valid_lowering_refusal(
            self.source, self.diagnostic, result, paranoid=paranoid, diagnostic_path=self.origin)


def original(result):
    return (None if result.timed_out else result.returncode), result.stdout, result.stderr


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
            cases.append(Case(label, source, expected, case.get("set_env", {}), case.get("native_lowering_error")))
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

    paranoid = lir_refusal.paranoid_build(binary)
    specs = lir_refusal.additional_refusals()
    if len({case.name for case in cases}) != len(cases):
        parser.error("duplicate scheduler cases")
    for case in cases:
        if case.key in specs:
            case.configure(root, specs[case.key])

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

    def execute(command, env, timeout):
        return original(proc.run(command, cwd=scratch(), env=env, timeout=timeout))

    def build(source, folder, env, *, emit=False):
        folder.mkdir()
        target = folder / ("program.c" if emit else ("program.exe" if os.name == "nt" else "program"))
        command = [binary, "build", *(["-c"] if emit else []), source, "-o", target]
        if args.compiler and not emit:
            command += ["--cc", args.compiler]
        result = execute(command, env, 120)
        product = target if result[0] == 0 and target.is_file() else None
        return result, product

    # Known gaps keep both their original runtime expectation and their place
    # in the draw sequence. Their compiler invocations are observations too.
    special = {c.source for c in cases if c.diagnostic or c.native_error}
    sources = sorted({c.source for c in cases})
    checks, binaries = {}, {}

    def prepare(source):
        if source in special:
            return execute([binary, "check", source], environment, args.timeout)
        if "native" in backends:
            folder = Path(tempfile.mkdtemp(prefix="program-", dir=work))
            return build(source, folder / "bin", environment)
        return None

    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        for source, result in zip(sources, pool.map(prepare, sources)):
            if source in special:
                checks[source] = result
            elif result is not None:
                binaries[source] = result

    runs = [(case, backend) for case in cases for backend in backends]
    master = args.seed if args.seed is not None else int.from_bytes(os.urandom(4), "little")
    rng = random.Random(master)
    print(f"{len(cases)} cases on {', '.join(backends)}: {len(runs)} draws per round, "
          f"{args.rounds} rounds, workers {workers}, {args.jobs} jobs, master seed {master}", flush=True)

    def run(case, backend, env):
        if backend == "vm":
            return {"vm": execute([binary, "run", case.source], env, args.timeout)}, []
        if case.source not in special:
            compiled, executable = binaries[case.source]
            if executable is None:
                return {"prebuild": compiled}, []
            return {"native": execute([executable], env, args.timeout)}, []

        with tempfile.TemporaryDirectory(prefix="products-", dir=work) as directory:
            folder = Path(directory)
            emitted, generated = build(case.source, folder / "c", env, emit=True)
            compiled, executable = build(case.source, folder / "bin", env)
            observations = {"c": emitted, "build": compiled}
            if executable is None:
                # Include dangling links and stray partial products, not just the expected paths.
                leftovers = [str(p.relative_to(folder)) for sub in ("c", "bin") for p in (folder / sub).iterdir()]
                return observations, sorted(leftovers)
            observations["native"] = execute([executable], env, args.timeout)
            return observations, [] if generated else ["missing C output"]

    mismatches, total, started = [], 0, time.monotonic()
    tally, evidence, runtime = {}, {}, 0
    failed = set()

    def mismatch(case, backend, index, settings, kind, got, *, products=()):
        label = f"{case.name} [{backend}]"
        failed.add(case.name)
        tally.setdefault(kind, {}).setdefault(label, 0)
        tally[kind][label] += 1
        replay = " ".join(f"{key}={value}" for key, value in sorted(settings.items()))
        mismatches.append({"round": index, "case": case.name, "backend": backend, "kind": kind,
                           "env": settings, "exit": got[0], "stdout": got[1].decode("utf-8", "replace"),
                           "stderr": got[2].decode("utf-8", "replace"), "products": list(products)})
        print(f"MISMATCH {kind} round {index} {label}: {replay} {case.source}\n"
              f"  got  exit={got[0]} stdout={got[1][:300]!r} stderr={got[2][:300]!r}\n"
              f"  want exit={case.expected[0]} stdout={case.expected[1][:300]!r} "
              f"stderr={case.expected[2][:300]!r}", flush=True)
        if any(mark in got[2] for mark in SANITIZER_MARKS):
            print(got[2].decode("utf-8", "replace"), flush=True)

    for case in cases:
        if case.source in checks and checks[case.source] != (0, b"", b""):
            mismatch(case, "check", -1, {}, "CHECK", checks[case.source])

    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        for round_index in range(args.rounds):
            futures = {}
            for case, backend in runs:
                count, seed = rng.choice(workers), rng.randrange(1, 1 << 31)
                settings = dict(case.set_env)
                settings.setdefault("XRAY_WORKERS", str(count))
                settings["XRAY_SCHEDULER_SEED"] = str(seed)
                future = pool.submit(run, case, backend, dict(environment, **settings))
                futures[future] = case, backend, settings
            for future in concurrent.futures.as_completed(futures):
                case, backend, settings = futures[future]
                observations, products = future.result()
                total += 1
                # A native executable always uses the runtime oracle. A VM
                # refusal is matched before stripping any advisory output.
                vm_refusal = backend == "vm" and case.diagnostic and case.matches(observations["vm"], paranoid)
                if backend in observations and not vm_refusal:
                    runtime += 1
                    code, stdout, stderr = observations[backend]
                    got = code, stdout, CANCEL_ADVICE.sub(b"", stderr)
                    if products:
                        mismatch(case, backend, round_index, settings, "BUILD", observations["c"], products=products)
                    if got != case.expected or any(mark in stderr for mark in SANITIZER_MARKS):
                        mismatch(case, backend, round_index, settings, classify(got, case.expected), got)
                    continue

                if "prebuild" in observations:
                    mismatch(case, backend, round_index, settings, "BUILD", observations["prebuild"])
                    continue
                # Compare unmodified exit, stdout and stderr across every
                # phase and draw. Keep one lossless transcript for identical observations.
                actual = next(iter(observations.values()))
                if backend == "native":
                    wrong = [row for row in observations.values() if not case.matches(row, paranoid) or row != actual]
                    if wrong or products:
                        mismatch(case, backend, round_index, settings, "REFUSAL",
                                 wrong[0] if wrong else actual, products=products)
                        continue
                record = evidence.setdefault(case.name, {
                    "key": case.key, "program": str(case.source), "origin": str(case.origin or case.source),
                    "exit": actual[0], "stdout": "", "stderr_base64": base64.b64encode(actual[2]).decode("ascii"),
                    "draws": [],
                })
                if actual != (record["exit"], b"", base64.b64decode(record["stderr_base64"])):
                    mismatch(case, backend, round_index, settings, "REFUSAL", actual)
                    continue
                record["draws"].append({"round": round_index, "backend": backend, "env": settings,
                                        "phases": list(observations)})
            if (round_index + 1) % 50 == 0 or round_index + 1 == args.rounds:
                print(f"round {round_index + 1}: {total} draws, {runtime} runs, {len(mismatches)} mismatches, "
                      f"{time.monotonic() - started:.0f}s", flush=True)

    refused = 0
    for case in cases:
        record = evidence.get(case.name)
        if not record:
            continue
        draws = record["draws"]
        refused += len(draws)
        lanes = ["native"] if case.native_error else backends
        expected = {(index, lane) for index in range(args.rounds) for lane in lanes}
        actual = {(draw["round"], draw["backend"]) for draw in draws}
        raw = base64.b64decode(record["stderr_base64"])
        if actual != expected or len(draws) != len(expected):
            mismatch(case, "coverage", -1, {}, "REFUSAL", (record["exit"], b"", raw))
        elif case.diagnostic and paranoid and case.name not in failed:
            lir_refusal.publish_refusal(case.key, case.source, case.origin, case.diagnostic, raw)

    print(f"done: {total} draws, {runtime} runs, {refused} refusals, {len(mismatches)} mismatches")
    for kind in KINDS:
        for name, count in sorted(tally.get(kind, {}).items()):
            print(f"  {kind:7} {count:5} {name}")
    report = {"master_seed": master, "rounds": args.rounds, "workers": workers, "backends": backends,
              "cases": len(cases), "runs": runtime, "draws": total, "refusals": refused, "evidence": evidence,
              "skipped": [], "skipped_vm": [], "mismatches": mismatches}
    (work / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"report: {work / 'report.json'}")
    return 1 if mismatches or total != len(runs) * args.rounds or runtime + refused != total else 0


if __name__ == "__main__":
    raise SystemExit(main())
