#!/usr/bin/env python3
"""Each mode of a specification example passes and fails for the right reason."""

import argparse
import contextlib
import io
import sys
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
import check_spec_examples as gate  # noqa: E402

XRAY = ROOT / "build/xray"
UNFINISHED = "dump([1, 2])"  # a program of the specification that the compiler does not support yet


def fence(code: str, markers: str, output: str | None = None) -> str:
    text = f"```xray @id=sample {markers}\n{code}\n```\n"
    return text if output is None else f"{text}```output\n{output}\n```\n"


def verdict(chinese: str, english: str | None = None, *options: str) -> tuple[int, str]:
    text = (f"<!-- xr-spec:cn -->\n{chinese}<!-- /xr-spec:cn -->\n"
            f"<!-- xr-spec:en -->\n{chinese if english is None else english}<!-- /xr-spec:en -->\n")
    printed = io.StringIO()
    with mock.patch.object(gate, "load", lambda root: gate.parse_document(text, "sample.md")), \
            contextlib.redirect_stdout(printed):
        code = gate.main(["--xray", str(XRAY), *options])
    return code, printed.getvalue()


class ExampleTests(unittest.TestCase):
    def accepted(self, *arguments):
        code, printed = verdict(*arguments)
        self.assertEqual(code, 0, printed)

    def refused(self, reason: str, *arguments):
        code, printed = verdict(*arguments)
        self.assertEqual(code, 1, printed)
        self.assertIn(reason, printed)

    def test_check(self):
        self.accepted(fence("var x = 1", "@check"))
        self.refused("there is no value with this name here: `y`", fence("var x = y", "@check"))

    def test_run_on_the_vm_and_natively(self):
        self.accepted(fence("print(1)\nprint(2)", "@run", "1\n2"))
        self.refused("exit code 0, printed\n1\n", fence("print(1)", "@run", "2"))
        self.refused("printed\n1\n", fence("print(1)\nassert(false)", "@run", "1"))
        with mock.patch.object(gate, "wrong_output", side_effect=["", "wrong"]):
            self.refused("native: wrong", fence("print(1)", "@run", "1"))
        with mock.patch.object(gate, "wrong_output", side_effect=["", "wrong"]):
            self.accepted(fence("print(1)", "@run", "1"), None, "--vm-only")

    def test_run_and_the_output_fence_belong_together(self):
        self.refused("@run needs one", fence("print(1)", "@run"))
        self.refused("@run needs one", fence("print(1)", "@check", "1"))

    def test_error(self):
        code = "var x = 1   // error: only the first line\nvar y: i64 = \"a\""
        self.accepted(fence('var x: i64 = "a"   // error: not a number', "@error=E0352"))
        self.refused("wants only that error on line 1", fence('var x: i64 = "a"   // error', "@error=E0351"))
        self.refused("wants only that error on line 1", fence(code, "@error=E0352"))
        self.refused("wants only that error on line 1", fence('var x: i64 = "a"   // error\nvar y = z', "@error=E0352"))
        self.refused("exit code 0", fence("var x = 1   // error", "@error=E0352"))
        self.refused("exactly one line", fence('var x: i64 = "a"', "@error=E0352"))

    def test_fragment(self):
        self.accepted(fence("var x = y", "@fragment"))
        self.refused("expected expression", fence("var x = ", "@fragment"))

    def test_pending(self):
        self.accepted(fence(UNFINISHED, "@pending"))
        self.refused("mark it @check", fence("var x = 1", "@pending"))
        refusal = gate.proc.ProcResult((), 1, b"", b"not supported yet", False)
        with mock.patch.object(gate.Compiler, "emit", return_value=refusal):
            self.accepted(fence("var x = 1", "@pending"))

    def test_exactly_one_mode(self):
        for markers in ("", "@check @fragment", "@parse", "@error", "@error=E1"):
            with self.subTest(markers=markers):
                self.refused("exactly one mode", fence("var x = 1", markers))

    def test_languages(self):
        self.accepted(fence("var x = 1 // 一", "@check"), fence("var x = 1\n// one", "@check"))
        self.refused("differs from the Chinese example", fence("var x = 1", "@check"), fence("var x = 2", "@check"))
        self.refused("differs from the Chinese example", fence("var x = 1", "@check"), fence("var x = 1", "@fragment"))
        self.refused("has fewer examples", fence("var x = 1", "@check"), "")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--xray", type=Path, default=XRAY)
    options, rest = parser.parse_known_args()
    XRAY = options.xray
    unittest.main(argv=[sys.argv[0], *rest])
