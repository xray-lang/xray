#!/usr/bin/env python3
"""Self-test of the random program lane, without an Xray compiler.

A lane that compares executors is only worth its run time if it can fail. This
check puts a compiler with a planted fault in front of the real harness and
requires the right verdict, a small reproduction and a failing exit code. The
fault that matters most is the one both executors share, because no comparison
between them can see it.

The reference runtime is checked against answers written out by hand, since a
mistake there would be reported as a mistake of the compiler.

Usage: check_fuzz_backend_diff_contract.py
"""

from __future__ import annotations

import contextlib
import io
import math
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

SCRIPT_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPT_DIR))

import fuzz_backend_diff as lane  # noqa: E402
from random_program_gen import generate  # noqa: E402
import random_program_twin as twin  # noqa: E402
from xraytest.images import Native  # noqa: E402

TRIGGER = re.compile(r" \^ ")  # the planted faults show only beside this operator
CASES = 12
SEED = "contract"
EXPECTED = lane.expected


def spoiled(output: bytes) -> bytes:
    return output + b"spoiled\n"


class PlantedCompiler(lane.Harness):
    """The real harness in front of a compiler that is right except for a fault.

    The right answers are those of the twin, which `run_lane` collects.
    """

    fault = "none"
    answers: dict[str, lane.Outcome] = {}

    def execute(self, command: list[str], stem: Path, selected: dict | None = None):
        if "build" in command:
            side, act = "native", "build"
        else:
            side, act = ("vm", "run") if "run" in command else ("native", "run")
        text = stem.with_suffix(".xr").read_text(encoding="utf-8")
        fault = self.fault if TRIGGER.search(text) else "none"
        if fault == "refuse" or fault == "native-refuse" and side == "native":
            return 1, b"", f"{stem}.xr:3:7: operation 42 is not supported\n".encode("utf-8")
        if act == "build":
            return 0, b"", b""
        if fault == f"{side}-crash":
            return -11, b"", b""
        if fault == f"{side}-hang":
            return None, b"", b""
        answer = self.answers[text]
        status, output, errors = 0, answer.output, b""
        if answer.kind == "panic":
            code = "E0499" if fault == f"{side}-panic" else answer.detail
            status, errors = 1, f"[Uncaught Panic] {code}: reason\n".encode("ascii")
        if fault in (side, "both"):
            output = spoiled(output)
        return status, output, errors


def run_lane(fault: str, known: tuple = (), *extra: str) -> tuple[int, str]:
    answers = {entry.source: entry.expected for entry in known}
    compiler = type("Planted", (PlantedCompiler,), {"fault": fault, "answers": answers})

    def expected(program, cut=lane.Cut()) -> lane.Outcome:
        answers[program.xray(cut)] = answer = EXPECTED(program, cut)
        return answer

    def images(_, sources, *rest, **options) -> list[Native]:
        return [Native(("image",)) for _ in sources]

    written = io.StringIO()
    arguments = ["--xray", sys.executable, "--seed", SEED, "--count", str(CASES), "--jobs", "1", *extra]
    with mock.patch.multiple(lane, Harness=compiler, KNOWN_DEFECTS=known, expected=expected, build_images=images):
        with contextlib.redirect_stdout(written):
            status = lane.main(arguments)
    return status, written.getvalue()


class Verdicts(unittest.TestCase):
    def verdict(self, fault: str) -> str:
        status, report = run_lane(fault, (), "--no-reduce")
        self.assertEqual(status, 1, report)
        found = re.findall(r"^\[([a-z-]+)\]", report, re.MULTILINE)
        self.assertTrue(found, report)
        self.assertEqual(len(set(found)), 1, report)
        return found[0]

    def test_a_right_compiler_passes(self):
        status, report = run_lane("none")
        self.assertEqual(status, 0, report)
        self.assertIn(f"{CASES} agree", report)

    def test_each_fault_gets_its_verdict(self):
        for fault, verdict in (("vm", "vm-wrong"), ("native", "native-wrong"), ("both", "both-wrong"),
                               ("refuse", "refused"), ("native-refuse", "native-wrong"),
                               ("vm-crash", "crash"), ("native-crash", "crash"), ("native-hang", "timeout")):
            with self.subTest(fault=fault):
                self.assertEqual(self.verdict(fault), verdict)

    def test_the_program_is_reduced_around_the_fault(self):
        _, report = run_lane("both")
        shown = [line[4:] for line in report.splitlines() if line.startswith("    ")]
        self.assertRegex("\n".join(shown), TRIGGER)
        smallest = min(len(generate(f"{SEED}:{i}:0").xray().splitlines()) for i in range(CASES)
                       if TRIGGER.search(generate(f"{SEED}:{i}:0").xray()))
        self.assertLess(len(shown), smallest)

    def test_an_internal_check_reports_its_refusal(self):
        errors = (b"compiler defect: Checked program rejected by LIR\nprogram: a.xr\n"
                  b"a.xr:4:39: no lowering for value 7\nfunction: f (4), block: 1, instruction: 2\n")
        self.assertEqual(lane.Harness.classify(-6, b"", errors), lane.Outcome("refused", "no lowering for value N"))
        self.assertEqual(lane.Harness.classify(-6, b"", b"assertion failed\n").kind, "crash")

    def test_a_different_panic_is_a_failure(self):
        harness = lane.Outcome
        expected = harness("panic", "E0420", b"1\n")
        self.assertEqual(lane.verdict_of(expected, expected, expected), ("agree", "E0420"))
        for wrong in (harness("panic", "E0421", b"1\n"), harness("panic", "E0420", b""), harness("ok", "", b"1\n")):
            self.assertEqual(lane.verdict_of(expected, wrong, expected)[0], "vm-wrong")
            self.assertEqual(lane.verdict_of(expected, wrong, wrong)[0], "both-wrong")

    def copied(self, text: str, line: int, what: str) -> str | None:
        refusal = lane.LENT.match(f"/a/case1.xr:{line}:7: error: E0382: the call of `f` changes {what} while its "
                                  "value is still being read here; keep the value in a `const` first\n".encode("utf-8"))
        return lane.copy_lent(text, refusal)

    def test_what_a_call_may_change_is_copied(self):
        text = 'v1.fd4.push(f(v1.fd4))\nprint(v1.fd.fd4.every(w => v1.fd3), fd4)\n'
        field = "the class field `C.fd4`"
        once = self.copied(text, 1, field)
        self.assertEqual(once, text.replace("f(v1.fd4)", "f((copy v1.fd4))"))
        self.assertEqual(self.copied(once, 1, field), once.replace("v1.fd.fd4", "(copy v1.fd.fd4)"))
        self.assertIsNone(self.copied(text, 2, "the class field `C.fd9`"))
        for variable in ("the module variable `fd4`", "the module variable `fd4` in `g`"):
            self.assertEqual(self.copied(text, 1, variable), text.replace(" fd4", " (copy fd4)"))

    def test_refusals_for_two_reasons_are_not_one_refusal(self):
        first, second = lane.Outcome("refused", "one"), lane.Outcome("refused", "two")
        self.assertEqual(lane.verdict_of(lane.Outcome("ok"), first, second)[0], "both-wrong")


class KnownDefects(unittest.TestCase):
    SOURCE = "print(5 ^ 1)\n"

    def known(self, verdict: str, detail: str, tolerated: bool = False) -> tuple:
        return (lane.Known("planted", self.SOURCE, lane.Outcome("ok", "", b"4\n"), verdict, detail, tolerated),)

    def test_a_tolerated_defect_is_counted_and_passes(self):
        status, report = run_lane("refuse", self.known("refused", "is not supported", tolerated=True))
        self.assertEqual(status, 0, report)
        self.assertIn("known defect", report)

    def test_a_defect_that_is_only_avoided_still_fails_random_programs(self):
        status, report = run_lane("refuse", self.known("refused", "is not supported"), "--no-reduce")
        self.assertEqual(status, 1, report)
        self.assertNotIn("known defect changed", report)

    def test_an_entry_that_no_longer_fails_stops_the_run(self):
        harness = type("Fixed", (lane.Harness,), {"execute": lambda self, command, stem, selected=None: (0, b"4\n", b"")})
        with tempfile.TemporaryDirectory() as temporary, mock.patch.object(
                lane, "KNOWN_DEFECTS", self.known("refused", "is not supported")):
            stale = harness(Path(sys.executable), Path(temporary), 5.0).stale(0)
        self.assertIn("now agree", stale or "")


class Generation(unittest.TestCase):
    def test_programs_are_well_formed_in_python(self):
        for index in range(60):
            program = generate(f"{SEED}:{index}:0")
            compile(program.python(), f"case{index}", "exec")
            self.assertNotRegex(program.xray(), "[\ue000-\uf8ff]")

    def test_a_twin_ends_where_it_panics(self):
        text = ("from random_program_twin import *\ndef program():\n    show('a')\n    try:\n        at((1,), 1)\n"
                "    finally:\n        show('cleanup')\nrun(program)\n")
        self.assertEqual(twin.evaluate(text), (twin.EXIT_PANIC, "E0430", b"a\n"))
        self.assertEqual(twin.evaluate(text.replace("(1,), 1", "(1,), 0")), (twin.EXIT_OK, "", b"a\ncleanup\n"))
        self.assertEqual(twin.evaluate("absent\n")[0], twin.EXIT_ERROR)

    def test_one_seed_is_one_program_in_every_process(self):
        script = ("import sys, zlib; sys.path.insert(0, sys.argv[1]); from random_program_gen import generate\n"
                  "print(zlib.crc32(''.join(generate(f'{i}').xray() for i in range(8)).encode('utf-8')))")
        sums = {subprocess.run([sys.executable, "-c", script, str(SCRIPT_DIR)], check=True, capture_output=True,
                               env={**os.environ, "PYTHONHASHSEED": seed}).stdout for seed in ("1", "2")}
        self.assertEqual(len(sums), 1)


@mock.patch.object(twin, "finish", new=lambda status, reason="": None)  # the panic itself is what these check
class Semantics(unittest.TestCase):
    """Answers written out from the language rules, not from a run."""

    def test_integers_wrap_at_their_width(self):
        low, high = -(2**63), 2**63 - 1
        for result, expected in (
            (twin.add("i8", 127, 1), -128), (twin.sub("u8", 0, 1), 255), (twin.mul("i64", high, 2), -2),
            (twin.neg("i64", low), low), (twin.neg("u16", 1), 65535), (twin.inv("u8", 1), 254), (twin.inv("i32", 5), -6),
            (twin.div("i64", -7, 2), -3), (twin.rem("i64", -7, 2), -1), (twin.rem("i64", 7, -2), 1),
            (twin.div("i64", low, -1), low), (twin.rem("i64", low, -1), 0), (twin.div("i8", -128, -1), -128),
            (twin.shl("i8", 1, 7), -128), (twin.shl("i64", 1, 64), 1), (twin.shl("i64", 1, -1), low),
            (twin.shr("i64", -8, 1), -4), (twin.shr("i8", -1, 40), -1), (twin.shr("u8", 255, 8), 0),
        ):
            self.assertEqual(result, expected)

    def test_conversions(self):
        self.assertEqual(twin.conv("i64", "i8", 200), -56)
        self.assertEqual(twin.conv("i8", "u64", -1), 2**64 - 1)
        self.assertEqual(twin.conv("f64", "i64", -2.9), -2)
        self.assertEqual(twin.conv("i64", "f32", 16777217), 16777216.0)
        # Rounding through binary64 first would give the next value down.
        self.assertEqual(twin.conv("i64", "f32", 2**60 + 2**36 + 1), float(2**60 + 2**37))
        for source, target, value in (("f64", "i8", 128.0), ("f64", "u8", -1.0), ("f64", "i64", 2.0**63),
                                      ("f64", "i64", math.nan), ("f32", "i32", math.inf)):
            with self.assertRaisesRegex(twin.Panic, "E0422"):
                twin.conv(source, target, value)

    def test_panics_carry_their_codes(self):
        for code, act in (("E0420", lambda: twin.div("i64", 1, 0)), ("E0421", lambda: twin.rem("i64", 1, 0)),
                          ("E0430", lambda: twin.at((1,), 1)), ("E0430", lambda: twin.at((1,), -1)),
                          ("E0430", lambda: twin.put((1,), 1, 2)), ("E0433", lambda: twin.cut("abc", 2, 1)),
                          ("E0413", lambda: twin.unwrap(None))):
            with self.assertRaisesRegex(twin.Panic, code):
                act()

    def test_a_budget_ends_the_program_before_its_cleanup(self):
        ends = []
        with mock.patch.object(twin, "finish", new=lambda *end: ends.append(end)):
            with self.assertRaises(twin.Panic):
                try:
                    twin.bounded("x" * (twin.MAX_LENGTH + 1))
                finally:
                    twin.at((1,), 1)
        self.assertEqual(ends[0], (twin.EXIT_TOO_BIG, "length"))

    def test_float_division_never_stops(self):
        self.assertEqual(twin.div("f64", 1.0, 0.0), math.inf)
        self.assertEqual(twin.div("f64", 1.0, -0.0), -math.inf)
        self.assertTrue(math.isnan(twin.div("f64", 0.0, 0.0)))

    def test_text(self):
        for ty, value, expected in (
            ("f64", 1.0, "1.0"), ("f64", -0.0, "-0.0"), ("f64", 0.1, "0.1"), ("f64", 1e15, "1000000000000000.0"),
            ("f64", 1e16, "1e+16"), ("f64", 0.0001, "0.0001"), ("f64", 0.00001, "1e-5"), ("f64", 1.5e300, "1.5e+300"),
            ("f64", math.nan, "nan"), ("f64", -math.inf, "-inf"), ("f32", twin.f32(0.1), "0.1"),
            ("f32", 16777216.0, "16777216.0"), ("f32", twin.f32(3.4028234663852886e38), "3.4028235e+38"),
            ("bool", True, "true"), (("opt", "i64"), None, "null"), (("array", "string"), ("a", "b"), '["a", "b"]'),
            (("array", "i64"), tuple(range(33)), "[" + ", ".join(map(str, range(32))) + ", ...(1 more)]"),
        ):
            self.assertEqual(twin.text(ty, value), expected)


if __name__ == "__main__":
    unittest.main()
