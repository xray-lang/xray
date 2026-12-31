#!/usr/bin/env python3
"""Run random Xray programs against an independent statement of their result.

Each generated program exists twice: as Xray source and as a Python twin that
follows the language specification (random_program_gen, random_program_twin).
The harness runs the twin, `xray run` and the native code and requires all three
to print the same bytes and to end the same way. Native code of many programs is
compiled together (xraytest.images); a program that fails is built alone again.

Comparing only the VM with the native artifact is not enough: they share the
parser, the checker and the lowering, so a mistake made there is made by both.

Verdicts:
  agree          all three match
  vm-wrong       only the VM differs from the twin
  native-wrong   only the native artifact differs from the twin
  both-wrong     both differ from the twin (a shared stage, or a twin mistake)
  refused        the compiler refused a program built from admitted forms
  crash          a process died from a signal or an internal abort
  timeout        a process did not finish
  twin-error     the Python twin itself failed; the generator needs a fix

A call is refused if it reads a variable or a field of a class where it is and may
change the same one, as far as types can tell. The generator does not follow what a
call can get to. So the harness does what the compiler asks for, and gives such a
call a copy. The summary counts the programs that needed one.

Anything but `agree` fails the run, unless KNOWN_DEFECTS records the failure and
tolerates it; those are counted by name. The smallest program of each distinct
failure is reduced, first by dropping statements and then by simplifying
expressions, for as long as the same verdict remains.

A new failure is either a mistake of the twin, to be fixed against the language
specification, or a compiler defect. For a defect, add its minimal program to
KNOWN_DEFECTS; if it is frequent, also stop the generator from writing the form.

Usage:
  fuzz_backend_diff.py [--xray PATH] [--count N] [--seed S] [--case I ...]
                       [--jobs J] [--keep-dir DIR] [--no-reduce]

Exit: 0 all agree, 1 at least one failure, 2 the harness could not run.
"""

from __future__ import annotations

import argparse
from collections import Counter
from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor
from dataclasses import dataclass
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

SCRIPT_DIR = Path(__file__).resolve().parent
REPO = SCRIPT_DIR.parents[1]
sys.path[:0] = [str(REPO / "scripts"), str(REPO / "tests/lib")]

from random_program_gen import Cut, Program, generate  # noqa: E402
from random_program_twin import EXIT_ERROR, EXIT_OK, EXIT_PANIC, EXIT_TOO_BIG, evaluate  # noqa: E402
from xray_process import run_child  # noqa: E402
from xraytest.images import build_images  # noqa: E402

REDRAWS = 20
REDUCTION_RUNS = 250
AGREE = "agree"
NOT_REDUCED = ("twin-error", "timeout")

PANIC = re.compile(rb"\[Uncaught Panic\] (E\d{4})")
POSITION = re.compile(r"^.*?\.xr:(\d+):(\d+)(-\d+:\d+)?: ")
# MSVC names a warning that /WX stops at on the line after the error.
C_ERROR = re.compile(r"\berror(?: C\d+)?: (?!the following warning is treated as an error)(.*)|\bwarning (C\d+: .*)")
# The statement goes on with a variable or a field that a call in it may change.
LENT = re.compile(rb"^.*?\.xr:(\d+):\d+[^ ]* error: E0382: .* (?:field|variable) `(\w+\.)?(\w+)`.* is still being read\b")
COPIES = 100
# A build with internal checks aborts where a release build reports the refusal.
REJECTED = re.compile(rb"compiler defect: Checked program rejected by LIR\r?\nprogram: [^\n]*\n([^\n]*)\n")


@dataclass(frozen=True)
class Outcome:
    """How one execution ended: the kind, its detail, and everything printed."""

    kind: str  # ok, panic, refused, error, crash or timeout
    detail: str = ""
    output: bytes = b""


@dataclass(frozen=True)
class Known:
    """A recorded compiler defect or a positive regression control.

    The program runs before the random ones. When its verdict changes, the run
    fails until the entry is removed or updated to require agreement.
    `tolerated` entries also excuse random programs that fail the same way; the
    others are forms the generator avoids because they would hide the rest.
    """

    name: str
    source: str
    expected: Outcome
    verdict: str
    detail: str  # a regular expression over the detail
    tolerated: bool = False

    def covers(self, verdict: str, detail: str) -> bool:
        return verdict == self.verdict and re.search(self.detail, detail) is not None


KNOWN_DEFECTS = (
    Known("an unused product of two equal products cannot be compiled",
          'fn f(v: i64) {\n    const w = (v * v) * (v * v)\n    print("x")\n}\nf(1)\n', Outcome("ok", "", b"x\n"),
          "refused", "value numbering failed", tolerated=True),
    Known("the VM keeps a register for every variable that a function lends or a closure captures",
          "fn g(a: ref i64) { a += 1 }\nfn f() {\n" +
          "".join(f"    var v{i} = {i}\n    g(ref v{i})\n" for i in range(260)) + "    print(v0)\n}\nf()\n",
          Outcome("ok", "", b"1\n"), "vm-wrong", "resident control values and cell handles exceed register capacity",
          tolerated=True),
    # Keep the original register-pressure case as a positive control. It must
    # also stop excusing unrelated VM refusals in generated programs.
    Known("spilled module array borrows preserve their address",
          "const t = [1, 2]\nfn f(a: i64) {\n" + "    if (len(t) < a) { return }\n" * 300 + "    print(a)\n}\nf(1)\n",
          Outcome("ok", "", b"1\n"), AGREE, r"^$"),
)


@dataclass
class Report:
    index: int
    verdict: str
    detail: str = ""
    seed: str = ""
    program: Program | None = None
    cut: Cut = Cut()


def expected(program: Program, cut: Cut = Cut()) -> Outcome:
    """What the twin says about a program."""
    status, reason, output = evaluate(program.python(cut))
    kind = {EXIT_OK: "ok", EXIT_PANIC: "panic", EXIT_TOO_BIG: "too-big", EXIT_ERROR: "twin-error"}[status]
    return Outcome(kind, "" if kind == "too-big" else reason, output if kind in ("ok", "panic") else b"")


@dataclass(frozen=True)
class Drawn:
    """A program of the run: the seed that repeats it, its text and its result."""

    seed: str
    source: str
    expected: Outcome


def draw(seed: str, index: int) -> Drawn:
    for number in range(REDRAWS):
        name = f"{seed}:{index}:{number}"
        program = generate(name)
        result = expected(program)
        if result.kind != "too-big":
            return Drawn(name, program.xray(), result)
    return Drawn("", "", Outcome("twin-error", f"no program within budget after {REDRAWS} draws"))


class Harness:
    def __init__(self, xray: Path, work: Path, timeout: float):
        self.xray, self.work, self.timeout = xray, work, timeout
        self.copied: set[Path] = set()  # programs with a copy that the compiler asked for

    def execute(self, command: list[str], stem: Path, selected: dict | None = None) -> tuple[int | None, bytes, bytes]:
        """Run one command in its own process tree; None means a timeout."""
        out, err = stem.with_suffix(".out"), stem.with_suffix(".err")
        with out.open("wb") as stdout, err.open("wb") as stderr:
            try:
                status = run_child(command, timeout=self.timeout, stdin=subprocess.DEVNULL, stdout=stdout,
                                   stderr=stderr, cwd=self.work, env={**os.environ, **(selected or {})})
            except subprocess.TimeoutExpired:
                status = None
        return status, out.read_bytes(), err.read_bytes()

    @staticmethod
    def classify(status: int | None, output: bytes, errors: bytes) -> Outcome:
        if status is None:
            return Outcome("timeout")
        if status == 0:
            return Outcome("ok", errors.decode("utf-8", "replace").strip(), output)
        rejected = REJECTED.match(errors)
        if rejected:
            errors = rejected.group(1)
        elif status < 0 or status > 128:
            return Outcome("crash", f"status {status}", output)
        panic = PANIC.search(errors)
        if panic:
            return Outcome("panic", panic.group(1).decode("ascii"), output)
        message = errors.decode("utf-8", "replace").strip()
        lines = message.splitlines()
        first = lines[0] if lines else f"exit {status} without a message"
        located = POSITION.match(first)
        if first.startswith("native compile failed") and (cause := C_ERROR.search(message)):
            return Outcome("error", f"native compile failed: {cause.group(1) or cause.group(2)}", output)
        # A located message without any output is the compiler talking.
        kind = "refused" if (located or first.startswith("error: ")) and not output else "error"
        # Numbers name places inside one program, so they would split a class.
        return Outcome(kind, re.sub(r"\b\d+\b", "N", POSITION.sub("", first)), output)

    def judge(self, program: Program, cut: Cut, stem: Path) -> tuple[str, str]:
        """The verdict on one program, or 'too-big' when the twin gave up."""
        result = expected(program, cut)
        if result.kind in ("twin-error", "too-big"):
            return result.kind, result.detail
        return self.compare(program.xray(cut), result, stem)

    def interpret(self, text: str, stem: Path) -> Outcome:
        """Run the source, which stays beside STEM with the copies that it needed."""
        for _ in range(COPIES):
            stem.with_suffix(".xr").write_text(text, encoding="utf-8")
            result = self.execute([str(self.xray), "run", str(stem.with_suffix(".xr"))], stem)
            refused = LENT.match(result[2]) if result[0] else None
            copied = copy_lent(text, refused) if refused else None
            if not copied:
                break
            text = copied
            self.copied.add(stem)
        return self.classify(*result)

    def compare(self, text: str, result: Outcome, stem: Path) -> tuple[str, str]:
        """Run Xray source on both executors and judge them by `result`."""
        vm = self.interpret(text, stem)
        source, artifact = stem.with_suffix(".xr"), stem.with_suffix(".exe")
        native = self.classify(*self.execute([str(self.xray), "build", str(source), "-o", str(artifact)], stem))
        if native.kind == "timeout":
            native = Outcome("timeout", "compile")
        if native.kind == "ok":
            native = self.classify(*self.execute([str(artifact)], stem))
            artifact.unlink(missing_ok=True)
        return verdict_of(result, vm, native)

    def judge_all(self, drawn: list[Drawn], pool: ThreadPoolExecutor, jobs: int) -> list[tuple[str, str]]:
        """Judge many programs, with a few runs of the C compiler for all of them."""
        stems = [self.work / f"case{number}" for number in range(len(drawn))]

        def translate(item) -> tuple[Outcome, Outcome]:
            program, stem = item
            if program.expected.kind == "twin-error":
                return Outcome("ok"), Outcome("skipped")
            vm = self.interpret(program.source, stem)
            command = [str(self.xray), "build", "-c", str(stem.with_suffix(".xr")), "-o", str(stem.with_suffix(".c"))]
            return vm, self.classify(*self.execute(command, stem))

        outcomes = list(pool.map(translate, zip(drawn, stems)))
        built = [number for number, (_, native) in enumerate(outcomes) if native.kind == "ok"]
        natives = build_images(self.xray, [stems[number].with_suffix(".c") for number in built], self.work / "images",
                               jobs=jobs)
        starts = dict(zip(built, natives))

        def verdict(number: int) -> tuple[str, str]:
            program, (vm, native) = drawn[number], outcomes[number]
            if program.expected.kind == "twin-error":
                return "twin-error", program.expected.detail
            if start := starts.get(number):
                native = Outcome("error", "native compile failed")
                if not start.failure:
                    native = self.classify(*self.execute(list(start.command), stems[number], dict(start.environment)))
            together = verdict_of(program.expected, vm, native)
            if together[0] == AGREE:
                return together
            # The verdict on the program alone is the one that the reduction repeats.
            alone = self.compare(program.source, program.expected, stems[number])
            return alone if alone[0] != AGREE else (together[0], together[1] + ", only beside other programs")

        return list(pool.map(verdict, range(len(drawn))))

    def stale(self, index: int) -> str | None:
        """Why a known defect no longer behaves as recorded, if so."""
        known = KNOWN_DEFECTS[index]
        verdict, detail = self.compare(known.source, known.expected, self.work / f"known{index}")
        if known.covers(verdict, detail):
            return None
        return f"{known.name}: recorded as {known.verdict}, now {verdict} {detail}".rstrip()

    def reduce(self, report: Report) -> None:
        """Make the program smaller in any way that keeps its verdict."""
        program, stem = report.program, self.work / f"case{report.index}"
        budget = REDUCTION_RUNS

        def accept(cut: Cut) -> bool:
            nonlocal budget
            budget -= 1
            if budget < 0 or not program.sound(cut) or self.judge(program, cut, stem) != (report.verdict, report.detail):
                return False
            report.cut = cut
            return True

        statements = [id(s) for s in program.statements()]
        size = max(len(statements) // 2, 1)
        while budget > 0:  # whole groups first, then one statement at a time
            kept = [s for s in statements if s not in report.cut.dropped]
            removed = False
            for start in range(len(kept) - size, -size, -size):
                group = report.cut.dropped | set(kept[max(start, 0) : start + size])
                if group != report.cut.dropped and accept(Cut(group, report.cut.swaps)):
                    removed = True
            if size == 1 and not removed:
                break
            size = max(size // 2, 1)
        changed = True
        while changed and budget > 0:
            changed = False
            for number, replacements in program.simpler(report.cut).items():
                for replacement in replacements:
                    if accept(Cut(report.cut.dropped, {**report.cut.swaps, number: replacement})):
                        changed = True
                        break
                if changed:
                    break


def copy_lent(text: str, refused: re.Match) -> str | None:
    """The program with a copy where the refused line reads the variable or field first."""
    line, owner, name = refused.groups()
    start = sum(map(len, text.splitlines(keepends=True)[: int(line) - 1]))
    path = rf"(?:\w+\.)+{name.decode('ascii')}" if owner else rf"(?<!\.){name.decode('ascii')}"
    # What a statement changes, it needs in its place.
    read = re.compile(rf"(?<!copy )(?<!ref )\b{path}\b(?!\.(?:push|pop|reverse|clear|sort)\(| = |\[[^\n]*\] = )")
    found = read.search(text, start)
    return f"{text[:found.start()]}(copy {found.group()}){text[found.end():]}" if found else None


def verdict_of(expected: Outcome, vm: Outcome, native: Outcome) -> tuple[str, str]:
    """Name the disagreement, with a detail that is stable across programs."""
    for side, outcome in (("vm", vm), ("native", native)):
        if outcome.kind in ("crash", "timeout"):
            return outcome.kind, f"{side} {outcome.detail}".strip()
    if vm.kind == native.kind == "refused" and vm.detail == native.detail:
        return "refused", vm.detail
    vm_right, native_right = vm == expected, native == expected
    if vm_right and native_right:
        return AGREE, expected.detail
    verdict = "native-wrong" if vm_right else "vm-wrong" if native_right else "both-wrong"
    wrong = native if vm_right else vm
    if wrong.kind == expected.kind and wrong.detail == expected.detail:
        return verdict, "output differs" + ("" if vm == native or verdict != "both-wrong" else ", on each side in its own way")
    detail = f"expected {expected.kind} {expected.detail}".strip() + f", got {wrong.kind} {wrong.detail}".rstrip()
    if verdict == "both-wrong" and native != vm:
        detail += f"; native {native.kind} {native.detail}".rstrip()
    return verdict, detail


def excuse(report: Report) -> str | None:
    """The recorded defect that accounts for a failure, if one does."""
    def tolerated(verdict: str, detail: str) -> str | None:
        return next((k.name for k in KNOWN_DEFECTS if k.tolerated and k.covers(verdict, detail)), None)

    # A large program can meet one defect on each side.
    vm, apart, native = report.detail.partition("; native ")
    if report.verdict == "both-wrong" and apart:
        names = tolerated("vm-wrong", vm), tolerated("native-wrong", native)
        return "; ".join(names) if all(names) else None
    return tolerated(report.verdict, report.detail)


def group_failures(reports: list[Report]) -> list[list[Report]]:
    """Failures by verdict and detail, the smallest program of each first."""
    groups: dict[tuple[str, str], list[Report]] = {}
    for report in reports:
        if report.verdict != AGREE and not excuse(report):
            groups.setdefault((report.verdict, report.detail), []).append(report)
    ordered = sorted(groups.items(), key=lambda g: (-len(g[1]), g[0]))
    return [sorted(members, key=lambda m: len(m.program.xray()) if m.program else 0) for _, members in ordered]


def keep(report: Report, directory: Path) -> Path:
    """Write the pair of a failing case, reduced and as generated."""
    directory.mkdir(parents=True, exist_ok=True)
    shutil.copy(SCRIPT_DIR / TWIN_MODULE, directory / TWIN_MODULE)
    stem = directory / f"case{report.index}"
    for suffix, cut in (("", report.cut), ("-full", Cut())):
        stem.with_name(f"{stem.name}{suffix}.xr").write_text(report.program.xray(cut), encoding="utf-8")
        stem.with_name(f"{stem.name}{suffix}.py").write_text(report.program.python(cut), encoding="utf-8")
    return stem.with_suffix(".xr")


def describe(groups: list[list[Report]], seed: str, directory: Path | None) -> None:
    """One paragraph per distinct failure, with its reduced program."""
    for members in groups:
        smallest = members[0]
        print(f"\n[{smallest.verdict}] {smallest.detail}  x{len(members)}"
              f"  cases {' '.join(str(m.index) for m in members[:12])}")
        if not smallest.program:
            continue
        print(f"  reproduce: --seed {seed} --case {smallest.index}")
        for line in smallest.program.xray(smallest.cut).splitlines()[:60]:
            print(f"    {line}")
        if directory:
            for member in members:
                keep(member, directory)
            print(f"  kept: {directory / f'case{smallest.index}.xr'}")


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--xray", type=Path, default=Path(os.environ.get("XRAY_BIN", REPO / "build" / "xray")))
    parser.add_argument("--count", type=int, default=200)
    parser.add_argument("--seed", default="1")
    parser.add_argument("--case", type=int, action="append", help="run only this case of the seed; repeatable")
    parser.add_argument("--jobs", type=int, default=min(os.cpu_count() or 1, 8))
    parser.add_argument("--timeout", type=float, default=60.0)
    parser.add_argument("--keep-dir", type=Path)
    parser.add_argument("--no-reduce", action="store_true")
    options = parser.parse_args(argv)
    xray = options.xray.resolve()
    if not xray.is_file():
        print(f"xray binary is missing: {xray}", file=sys.stderr)
        return 2
    cases = options.case if options.case is not None else list(range(options.count))
    if not cases or options.jobs < 1:
        print("nothing to run", file=sys.stderr)
        return 2
    with tempfile.TemporaryDirectory(prefix="xray-random-programs-") as temporary:
        harness = Harness(xray, Path(temporary), options.timeout)
        seeds = [options.seed] * len(cases)
        if options.jobs == 1:
            drawn = list(map(draw, seeds, cases))
        else:
            with ProcessPoolExecutor(min(options.jobs, 8)) as processes:
                drawn = list(processes.map(draw, seeds, cases, chunksize=8))
        with ThreadPoolExecutor(options.jobs) as pool:
            stale = [reason for reason in pool.map(harness.stale, range(len(KNOWN_DEFECTS))) if reason]
            reports = [Report(case, *verdict, program.seed)
                       for case, program, verdict in zip(cases, drawn, harness.judge_all(drawn, pool, options.jobs))]
            for report in reports:
                if report.seed and report.verdict != AGREE:
                    report.program = generate(report.seed)
            groups = group_failures(reports)
            if not options.no_reduce:
                first = [members[0] for members in groups]
                list(pool.map(harness.reduce, [r for r in first if r.program and r.verdict not in NOT_REDUCED]))
    describe(groups, options.seed, options.keep_dir)
    for reason in stale:
        print(f"\n[known defect changed] {reason}\n  Delete or correct its entry in KNOWN_DEFECTS.")
    known = Counter(name for report in reports if (name := excuse(report)))
    for name, count in known.most_common():
        print(f"known defect x{count}: {name}")
    counts = Counter("known defect" if excuse(report) else report.verdict for report in reports)
    panics = sum(report.verdict == AGREE and bool(report.detail) for report in reports)
    summary = ", ".join(f"{count} {verdict}" for verdict, count in sorted(counts.items()))
    print(f"\nrandom programs: seed {options.seed}, {len(reports)} run: {summary} ({panics} agreed on a panic, "
          f"{len(harness.copied)} needed a copy)")
    return 1 if groups or stale else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
