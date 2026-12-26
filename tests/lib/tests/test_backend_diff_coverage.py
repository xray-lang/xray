"""The coverage gate compares identities and requires both backends to stay selected."""
from contextlib import redirect_stderr, redirect_stdout
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

from _support import load_module


ROOT = Path(__file__).resolve().parents[3]
gate = load_module("backend_coverage", ROOT / "scripts/check_backend_diff_coverage.py")
runner = load_module("coverage_runner", ROOT / "tests/diff/run_backend_diff.py")
FIRST = "tests/diff/cases/first.xr"
SECOND = "tests/diff/cases/second.xr"
EXTRA = "tests/regression/extra.xr"


class Coverage(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        scratch = Path(directory.name).resolve()
        self.root = scratch / "checkout"
        self.ref = scratch / "trusted.txt"
        self.current = self.root / gate.LIST
        self.report = scratch / "evidence" / "coverage.json"
        self.diff = self.current.parent
        self.extra = self.diff / "coro_regression_cases.txt"
        for name in (FIRST, SECOND, EXTRA, "tests/diff/cases/_library.xr", "tests/diff/cases/liveness/loop.xr"):
            file = self.root / name
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_bytes(b"// synthetic input\n")
        self.extra.write_text(EXTRA + "\n", encoding="utf-8")
        self.current.write_text(f"# header\n{EXTRA}\n{FIRST} # reason\n", encoding="utf-8")
        self.ref.write_text(f"{FIRST}\n{EXTRA} # another reason\n", encoding="utf-8")
        for guard in (patch.dict(sys.modules, run_backend_diff=runner),
                      patch.multiple(runner, PROJECT_DIR=self.root, SCRIPT_DIR=self.diff,
                                     CASE_DIR=self.diff / "cases"),
                      patch.object(runner, "run_case", side_effect=AssertionError("no case execution")),
                      patch.object(subprocess, "Popen", side_effect=AssertionError("no subprocess"))):
            guard.start()
            self.addCleanup(guard.stop)

    def check(self, expected, *, baseline=True, output=None):
        args = ["--root", str(self.root), "--report", str(output or self.report)]
        if baseline:
            args.extend(["--baseline", str(self.ref)])
        with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()) as errors:
            status = gate.main(args)
        self.assertEqual(status, expected, errors.getvalue())
        return errors.getvalue()

    def data(self):
        return json.loads(self.report.read_bytes())

    def test_explicit_reference_needs_no_git_or_execution(self):
        self.check(0)
        data = self.data()
        self.assertEqual((data["selected"], data["paired"]), (3, 3))
        self.assertEqual(data["backend_diff_not_comparable"], 2)
        self.assertEqual(data["listed"], [FIRST, EXTRA])
        self.assertEqual((data["added"], data["removed"]), ([], []))

    def test_equal_size_and_smaller_replacements_fail(self):
        for cases in ([SECOND, EXTRA], [SECOND]):
            with self.subTest(cases=cases):
                self.current.write_text("\n".join(cases), encoding="utf-8")
                self.assertIn(SECOND, self.check(1))
                self.assertEqual(self.data()["added"], [SECOND])

    def test_a_removed_entry_cannot_return_after_main_shrinks(self):
        self.current.write_text(EXTRA, encoding="utf-8")
        self.check(0)
        self.assertEqual(self.data()["removed"], [FIRST])
        self.ref.write_bytes(self.current.read_bytes())
        self.current.write_text(FIRST + "\n" + EXTRA, encoding="utf-8")
        self.check(1)
        self.assertEqual(self.data()["added"], [FIRST])

    def test_shrink_to_zero_preserves_an_empty_list(self):
        self.current.write_bytes(b"# no remaining refusals\n")
        self.check(0)
        self.ref.write_bytes(b"")
        self.check(0)
        self.current.write_text(EXTRA, encoding="utf-8")
        self.check(1)

    def test_cannot_remove_a_case_by_omitting_it(self):
        self.current.write_text(FIRST, encoding="utf-8")
        self.extra.write_bytes(b"")
        self.assertIn(EXTRA, self.check(1))
        self.assertEqual(self.data()["not_paired"], {EXTRA: "missing"})

    def test_a_deleted_program_needs_its_reviewed_removal(self):
        reviews = self.root / gate.REVIEWS
        reviews.parent.mkdir(parents=True)
        reviews.write_text("{}", encoding="utf-8")
        self.current.write_text(EXTRA, encoding="utf-8")
        (self.root / FIRST).unlink()
        self.assertIn(FIRST, self.check(1))
        self.assertEqual(self.data()["not_paired"], {FIRST: "missing"})
        reviews.write_text(json.dumps({FIRST: {"input": "a" * 64}}), encoding="utf-8")
        self.assertIn(FIRST, self.check(1))
        reviews.write_text(json.dumps({FIRST: {"removed": "a" * 64}}), encoding="utf-8")
        self.check(0)
        self.assertEqual((self.data()["deleted"], self.data()["not_paired"]), ([FIRST], {}))
        self.assertEqual(self.data()["removed"], [FIRST])
        # The list may not keep an entry for a program that is gone.
        self.current.write_text(f"{EXTRA}\n{FIRST}\n", encoding="utf-8")
        self.assertIn(FIRST, self.check(1))

    def test_a_reviewed_removal_does_not_cover_a_program_that_is_still_there(self):
        reviews = self.root / gate.REVIEWS
        reviews.parent.mkdir(parents=True)
        reviews.write_text(json.dumps({EXTRA: {"removed": "a" * 64}}), encoding="utf-8")
        self.current.write_text(FIRST, encoding="utf-8")
        self.extra.write_bytes(b"")
        self.assertIn(EXTRA, self.check(1))
        self.assertEqual((self.data()["deleted"], self.data()["not_paired"]), ([], {EXTRA: "missing"}))

    def test_deleted_program_without_readable_reviews_is_invalid(self):
        self.current.write_text(EXTRA, encoding="utf-8")
        (self.root / FIRST).unlink()
        self.check(2)
        reviews = self.root / gate.REVIEWS
        reviews.parent.mkdir(parents=True)
        reviews.write_text(json.dumps({FIRST: {"removed": "short"}}), encoding="utf-8")
        self.assertIn("invalid review", self.check(2))

    def test_neither_single_backend_nor_rejection_contract_counts_as_a_pair(self):
        policy = (self.root / FIRST).with_suffix(".xr.backends.json")
        for name, rule in (("single_backend", {"backends": ["vm"]}),
                           ("rejection_contract", {"backends": ["vm"], "aot_reject": "unsupported"})):
            policy.write_text(json.dumps(rule), encoding="utf-8")
            for entries in ([FIRST, EXTRA], [EXTRA]):
                with self.subTest(policy=name, listed=entries):
                    self.current.write_text("\n".join(entries), encoding="utf-8")
                    self.assertIn(name, self.check(1))
                    self.assertEqual(self.data()["not_paired"], {FIRST: name})

    def test_duplicate_entries_missing_list_and_invalid_count_fail_closed(self):
        for path in (self.current, self.ref):
            original = path.read_bytes()
            for content in (f"{FIRST}\n{FIRST} # repeated", "count=999", "tests/../other.xr"):
                path.write_text(content, encoding="utf-8")
                self.check(2)
            path.unlink()
            self.check(2)
            path.write_bytes(original)
        self.ref.write_text("\n".join(f"tests/diff/cases/{n}.xr" for n in range(353)), encoding="utf-8")
        self.assertIn("exceeds", self.check(2))

    def test_duplicate_or_missing_manifest_is_invalid(self):
        self.extra.write_text(FIRST, encoding="utf-8")
        self.assertIn("duplicate differential input", self.check(2))
        self.extra.unlink()
        self.assertIn("missing default", self.check(2))

    def test_no_self_comparison_or_overwrite(self):
        for duplicate in (self.ref, self.current):
            self.assertIn("overwrite", self.check(2, output=duplicate))
        self.ref = self.current
        self.assertIn("own baseline", self.check(2))

    def test_default_reference_is_main_without_a_candidate_fallback(self):
        with patch.object(subprocess, "run", return_value=subprocess.CompletedProcess(
                [], 0, self.ref.read_bytes())) as run:
            self.check(0, baseline=False)
            self.assertEqual(run.call_args.args[0], ["git", "-C", str(self.root), "show", gate.MAIN])
        with patch.object(subprocess, "run", side_effect=FileNotFoundError("git")):
            self.assertIn("fetch origin/main or pass --baseline", self.check(2, baseline=False))


if __name__ == "__main__":
    unittest.main()
