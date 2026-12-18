#!/usr/bin/env python3
"""Run random Xray programs against an independent statement of their result.

Each generated program exists twice: as Xray source and as a Python twin that
follows the language specification (random_program_gen, random_program_twin).
The harness runs the twin, `xray run` and the `xray build --native` artifact and
requires all three to print the same bytes and to end the same way.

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
from concurrent.futures import ThreadPoolExecutor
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
sys.path.insert(0, str(REPO / "scripts"))

from random_program_gen import Cut, Program, generate  # noqa: E402
from random_program_twin import EXIT_OK, EXIT_PANIC, EXIT_TOO_BIG  # noqa: E402
from xray_process import run_child  # noqa: E402

TWIN_MODULE = "random_program_twin.py"
REDRAWS = 20
REDUCTION_RUNS = 250
AGREE = "agree"
NOT_REDUCED = ("twin-error", "timeout")

PANIC = re.compile(rb"\[Uncaught Panic\] (E\d{4})")
POSITION = re.compile(r"^.*?\.xr:(\d+):(\d+)(-\d+:\d+)?: ")
C_ERROR = re.compile(r"\berror(?: C\d+)?: (.*)")


@dataclass(frozen=True)
class Outcome:
    """How one execution ended: the kind, its detail, and everything printed."""

    kind: str  # ok, panic, refused, error, crash or timeout
    detail: str = ""
    output: bytes = b""


@dataclass(frozen=True)
class Known:
    """A recorded compiler defect, with the smallest program that shows it.

    The program runs before the random ones. When its verdict changes, the run
    fails until the entry is deleted, so the table cannot outlive a defect.
    `tolerated` entries also excuse random programs that fail the same way; the
    others are forms the generator avoids because they would hide the rest.
    """

    name: str
    source: str
    expected: Outcome
    verdict: str
    detail: str  # a regular expression over the detail
    tolerated: bool = False
    varies: bool = False  # only some C compilers show it, so agreement is no change

    def covers(self, verdict: str, detail: str) -> bool:
        return verdict == self.verdict and re.search(self.detail, detail) is not None


OUT_OF_BOUNDS = "XR_RUN_6002: value operation rejected (status 6)"
KNOWN_DEFECTS = (
    Known("an index out of bounds is reported without its code E0430",
          "var a = [1]\nprint(a[4])\n", Outcome("panic", "E0430"), "both-wrong", "got error " + re.escape(OUT_OF_BOUNDS)),
    Known("`c ? (a) : b` is read as a lambda head when `=>` follows later",
          "const a = true ? (1) : 2\nconst f = (x: i64) => x\nprint(a + f(1))\n", Outcome("ok", "", b"2\n"),
          "refused", "arrow lambda has no return-type position"),
    Known("a match statement requires equal types of blocks that end in an assignment or a call",
          'var a = 1\nmatch (a) { 1 => { a = 3 }, _ => { print("z") } }\nprint(a)\n', Outcome("ok", "", b"3\n"),
          "refused", "match arms need the same admitted type"),
    Known("a literal beside a cast, a negation or a conditional takes the type expected outside",
          "fn f(a: i32) -> i64 { return -a * 3 }\nprint(f(2000000000))\n", Outcome("ok", "", b"-1705032704\n"),
          "both-wrong", "output differs"),
    Known("a literal beside a cast is refused in a comparison where a bool is expected",
          "const a: bool = (1 as u64) <= 2\nprint(a)\n", Outcome("ok", "", b"true\n"),
          "refused", "integer signedness requires an explicit cast"),
    Known("a closure that assigns a name stops narrowing of every binding with that name",
          "fn f(a: i64?) {\n    if (true) {\n        const v = a\n        if (v != null) { print(v + 1) }\n    }\n    var v = 1\n"
          "    const g = fn(w: i64) { v += w }\n    g(2)\n    print(v)\n}\nf(3)\n", Outcome("ok", "", b"4\n3\n"), "refused",
          "operator requires a declared concrete operand contract"),
    Known("a conditional expression is refused between `?` and `:`",
          "fn f(a: bool, b: bool) -> i64 { return a ? b ? 1 : 2 : 3 }\nprint(f(true, false))\n", Outcome("ok", "", b"2\n"),
          "refused", "expected ':' in ternary expression"),
    Known("a tuple assignment on the line after a literal is read as a call",
          "var a = 1\nvar b = 2\na = 5\n(a, b) = (b, a)\nprint(a)\n", Outcome("ok", "", b"2\n"),
          "refused", "assignment target must be variable"),
    Known("a cast of f64 to itself has no implementation",
          "print(1.5 as f64)\n", Outcome("ok", "", b"1.5\n"), "both-wrong", "has no admitted bytecode implementation: fcast"),
    Known("a function with a match cannot call a class method",
          "class C { m(v: i64) -> i64 { return v } }\nfn f(x: i64, g: C) -> i64 { return match (x) { 4 => g.m(1), _ => 2 } }\n"
          "print(f(4, C()))\n", Outcome("ok", "", b"1\n"), "refused", "CLASS_METHOD_REF is not supported"),
    Known("a cleanup block directly inside a match arm yields malformed XIR",
          'fn f(a: i64) {\n    match (a) {\n        1 => {\n            defer { print("d") }\n            print("x")\n        },\n'
          '        _ => { print("y") }\n    }\n}\nf(1)\n', Outcome("ok", "", b"x\nd\n"), "refused",
          "constructed XIR failed checking"),
    Known("a cleanup block cannot read a `var` of the loop body around it",
          "for (i in 0..2) {\n    var v = i\n    defer { print(v) }\n}\n", Outcome("ok", "", b"0\n1\n"), "refused",
          "constructed XIR failed checking"),
    Known("a cleanup block beside a module variable is not lowered",
          "var v = 3\nfn f(a: i64) {\n    defer { v = 5 }\n    print(a)\n}\nf(4)\nprint(v)\n", Outcome("ok", "", b"4\n5\n"),
          "refused", "operation needs a panic landing with active cleanup"),
    Known("a closure that captures cannot be built in a loop",
          "var v = 1\nfn f(a: i64) {\n    for (i in 0..2) { print([1, 2].reduce((x, y) => x + v, 0)) }\n}\nf(4)\n",
          Outcome("ok", "", b"2\n2\n"), "both-wrong", "frame environments require a single activation"),
    Known("a scalar bound in a loop cannot be passed by ref",
          "fn g(a: ref i64) { a += 1 }\nfor (i in 0..2) {\n    var v = i\n    g(ref v)\n    print(v)\n}\n",
          Outcome("ok", "", b"1\n2\n"), "refused", "scalar Cell construction may repeat"),
    Known("a store into the array of an object cannot compute its index by a branch",
          "class C { xs: Array<i64> = [1, 2] }\nfn f(c: C, b: bool) { c.xs[b ? 1 : 0] = 7 }\nconst c = C()\nf(c, true)\n"
          "print(c.xs)\n", Outcome("ok", "", b"[1, 7]\n"), "refused", "managed alias across blocks"),
    Known("a branch on a constant false that changes a collection of the round yields malformed XIR",
          "for (i in 0..2) {\n    var v = [i]\n    if (false) { v.pop() }\n    print(v)\n}\n",
          Outcome("ok", "", b"[0]\n[1]\n"), "refused", "constructed XIR failed checking", tolerated=True),
    Known("an array passed by ref cannot be changed after a call that may fail",
          "enum E { A }\nfn g(v: i64) throws(E) -> i64 { return v }\nfn h(a: ref Array<i64>) {}\nfn f() {\n    var v = [1]\n"
          "    h(ref v)\n    try {\n        print(g(1))\n        v.push(1)\n    } catch (e) {}\n}\nf()\n",
          Outcome("ok", "", b"1\n"), "refused", "Managed Cell owner requires release", tolerated=True),
    Known("an unused product of two equal products cannot be compiled",
          'fn f(v: i64) {\n    const w = (v * v) * (v * v)\n    print("x")\n}\nf(1)\n', Outcome("ok", "", b"x\n"),
          "refused", "value numbering failed", tolerated=True),
    Known("a Map bound in a loop and last used in a handler has no sound lifetime",
          'enum E { A }\nfn g(v: i64) throws(E) -> i64 {\n    if (v > 1) { throw E.A }\n    return v\n}\n'
          'for (x in 0..3) {\n    var m: Map<string, i64> = {"a": x}\n    try { print(g(x)) } catch (e) { m["b"] = 1 }\n}\n',
          Outcome("ok", "", b"0\n1\n"), "refused",
          "Managed Cell reconstruction|managed Cell retirement across invoke", tolerated=True),
    Known("an enum that can hold a string cannot live across a call that may fail",
          'enum E { A { q: string }, B }\nfn g(v: i64) throws(E) -> i64 {\n    if (v > 1) { throw E.B }\n    return v\n}\n'
          'fn f(s: string) {\n    const k: E = E.A{q: s}\n    try { print(g(1)) } catch (h) { print("h") }\n'
          '    print(match (k) { E.A{q} => q, E.B => "b" })\n}\nf("x")\n', Outcome("ok", "", b"1\nx\n"), "refused",
          "non-scalar state across a catch predecessor|(managed|non-String) state across invoke successor",
          tolerated=True),
    Known("a function that reads a module array some 250 times is refused by the VM alone",
          "const t = [1, 2]\nfn f(a: i64) {\n" + "    if (len(t) < a) { return }\n" * 300 + "    print(a)\n}\nf(1)\n",
          Outcome("ok", "", b"1\n"), "vm-wrong", "does not satisfy runtime admission|exceed register capacity",
          tolerated=True),
    Known("comparing an integer with itself does not survive the C compiler",
          "fn f(a: i64) { print(a == a) }\nf(3)\n", Outcome("ok", "", b"true\n"),
          "native-wrong", "self-comparison|tautological", tolerated=True, varies=True),
)


@dataclass
class Report:
    index: int
    verdict: str
    detail: str = ""
    seed: str = ""
    program: Program | None = None
    cut: Cut = Cut()


class Harness:
    def __init__(self, xray: Path, work: Path, timeout: float):
        self.xray, self.work, self.timeout = xray, work, timeout
        shutil.copy(SCRIPT_DIR / TWIN_MODULE, work / TWIN_MODULE)

    def execute(self, command: list[str], stem: Path) -> tuple[int | None, bytes, bytes]:
        """Run one command in its own process tree; None means a timeout."""
        out, err = stem.with_suffix(".out"), stem.with_suffix(".err")
        with out.open("wb") as stdout, err.open("wb") as stderr:
            try:
                status = run_child(command, timeout=self.timeout, stdin=subprocess.DEVNULL, stdout=stdout,
                                   stderr=stderr, cwd=self.work)
            except subprocess.TimeoutExpired:
                status = None
        return status, out.read_bytes(), err.read_bytes()

    def expected(self, program: Program, cut: Cut, stem: Path) -> Outcome:
        source = stem.with_suffix(".py")
        source.write_text(program.python(cut), encoding="utf-8")
        status, output, errors = self.execute([sys.executable, str(source)], stem)
        if status in (EXIT_OK, EXIT_PANIC):
            return Outcome("panic" if status else "ok", errors.decode("utf-8", "strict").strip(), output)
        if status == EXIT_TOO_BIG:
            return Outcome("too-big")
        lines = errors.decode("utf-8", "strict").strip().splitlines()
        return Outcome("twin-error", lines[-1] if lines else f"exit {status}")

    @staticmethod
    def classify(status: int | None, output: bytes, errors: bytes, strict: bool = False) -> Outcome:
        if status is None:
            return Outcome("timeout")
        if status == 0:
            return Outcome("ok", errors.decode("utf-8", "replace").strip(), output)
        if status < 0 or status > 128:
            return Outcome("crash", f"status {status}", output)
        panic = PANIC.search(errors)
        if panic:
            return Outcome("panic", panic.group(1).decode("ascii"), output)
        message = errors.decode("utf-8", "replace").strip()
        if OUT_OF_BOUNDS in message:
            return Outcome("error", OUT_OF_BOUNDS, output) if strict else Outcome("panic", "E0430", output)
        lines = message.splitlines()
        first = lines[0] if lines else f"exit {status} without a message"
        located = POSITION.match(first)
        if first.startswith("native compile failed") and (cause := C_ERROR.search(message)):
            return Outcome("error", f"native compile failed: {cause.group(1)}", output)
        # A located message without any output is the compiler talking.
        kind = "refused" if (located or first.startswith("error: ")) and not output else "error"
        # Numbers name places inside one program, so they would split a class.
        return Outcome(kind, re.sub(r"\b\d+\b", "N", POSITION.sub("", first)), output)

    def judge(self, program: Program, cut: Cut, stem: Path) -> tuple[str, str]:
        """The verdict on one program, or 'too-big' when the twin gave up."""
        expected = self.expected(program, cut, stem)
        if expected.kind in ("twin-error", "too-big"):
            return expected.kind, expected.detail
        return self.compare(program.xray(cut), expected, stem)

    def compare(self, text: str, expected: Outcome, stem: Path, strict: bool = False) -> tuple[str, str]:
        """Run Xray source on both executors and judge them by `expected`."""
        source, artifact = stem.with_suffix(".xr"), stem.with_suffix(".exe")
        source.write_text(text, encoding="utf-8")
        vm = self.classify(*self.execute([str(self.xray), "run", str(source)], stem), strict)
        command = [str(self.xray), "build", "--native", str(source), "-o", str(artifact)]
        native = self.classify(*self.execute(command, stem), strict)
        if native.kind == "ok":
            native = self.classify(*self.execute([str(artifact)], stem), strict)
            artifact.unlink(missing_ok=True)
        return verdict_of(expected, vm, native)

    def stale(self, index: int) -> str | None:
        """Why a known defect no longer behaves as recorded, if so."""
        known = KNOWN_DEFECTS[index]
        verdict, detail = self.compare(known.source, known.expected, self.work / f"known{index}", strict=True)
        if known.covers(verdict, detail) or known.varies and verdict == AGREE:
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
        self.clear(report.index)

    def clear(self, index: int) -> None:
        for path in self.work.glob(f"case{index}.*"):
            path.unlink()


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


def run_case(harness: Harness, seed: str, index: int) -> Report:
    stem = harness.work / f"case{index}"
    report = Report(index, "twin-error", f"no program within budget after {REDRAWS} draws")
    for draw in range(REDRAWS):
        name = f"{seed}:{index}:{draw}"
        program = generate(name)
        verdict, detail = harness.judge(program, Cut(), stem)
        if verdict == "too-big":
            continue
        report = Report(index, verdict, detail, name, program)
        break
    harness.clear(index)
    return report


def excuse(report: Report) -> str | None:
    """The recorded defect that accounts for a failure, if one does."""
    return next((k.name for k in KNOWN_DEFECTS if k.tolerated and k.covers(report.verdict, report.detail)), None)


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
        with ThreadPoolExecutor(options.jobs) as pool:
            stale = [reason for reason in pool.map(harness.stale, range(len(KNOWN_DEFECTS))) if reason]
            reports = list(pool.map(lambda i: run_case(harness, options.seed, i), cases))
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
    print(f"\nrandom programs: seed {options.seed}, {len(reports)} run: {summary} ({panics} agreed on a panic)")
    return 1 if groups or stale else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
