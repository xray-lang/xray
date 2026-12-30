"""Verify the public corpus update cannot erase a recorded regression."""
from __future__ import annotations

from contextlib import redirect_stdout
from io import StringIO
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "scripts"))
import check_regression_corpus as gate


class RegressionCorpusRatchet(unittest.TestCase):
    def setUp(self) -> None:
        temporary = tempfile.TemporaryDirectory(prefix="xray_corpus_ratchet_test_")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.corpus = self.root / "corpus"
        self.corpus.mkdir()
        self.baseline = self.corpus / "xir_passing.txt"
        self.original = b"# Preserve this historical evidence verbatim.\r\n\r\ncase.xr::stable\r\n"
        self.baseline.write_bytes(self.original)

    def observations(self, files: list[dict]) -> tuple[dict, list[dict]]:
        programs = []
        rows = []
        for file in files:
            name = Path(file["path"]).relative_to(self.root).as_posix()
            program = dict(id=name, path=name, group="regression", sha256="source", args=[], stdin_sha256="empty")
            programs.append(program)
            failed = "error" in file or any(case["status"] not in {"passed", "skipped"} for case in file["cases"])
            rows.append(dict(program, test={"status": "failure" if failed else "pass", "file": file}))
        return {"programs": programs}, rows

    def invoke(self, files: list[dict], update: bool) -> tuple[int, str]:
        argv = ["check_regression_corpus.py", "--xray", str(self.root / "xray"),
                "--baseline", str(self.baseline)]
        if update:
            argv.append("--update")
        output = StringIO()
        with mock.patch.object(gate, "CORPUS", self.corpus), mock.patch.object(gate, "REPO_ROOT", self.root), \
                mock.patch.object(gate, "run_corpus", return_value=self.observations(files)), redirect_stdout(output):
            status = gate.main(argv)
        return status, output.getvalue()

    def entry(self, name: str, cases: list[dict], error: str | None = None) -> dict:
        result = {"path": str(self.corpus / name), "tests": len(cases), "cases": cases}
        if error is not None:
            result["error"] = error
        return result

    def test_update_refuses_failed_skipped_missing_and_uncompiled_recorded_tests(self) -> None:
        newly_passing = self.entry("new.xr", [{"name": "new", "status": "passed"}])
        cases = (
            (self.entry("case.xr", [{"name": "stable", "status": "failed", "message": "wrong value"}]),
             "wrong value"),
            (self.entry("case.xr", [{"name": "stable", "status": "skipped"}]), "not executed"),
            (None, "not executed"),
            (self.entry("case.xr", [], "source check failed"), "source check failed"),
        )
        for recorded_file, reason in cases:
            with self.subTest(reason=reason, recorded_file=recorded_file):
                self.baseline.write_bytes(self.original)
                files = [newly_passing] + ([recorded_file] if recorded_file is not None else [])
                status, output = self.invoke(files, update=True)
                self.assertEqual(status, 1)
                self.assertIn("refusing --update", output)
                self.assertIn(f"case.xr::stable: {reason}", output)
                self.assertEqual(self.baseline.read_bytes(), self.original)

    def test_update_adds_new_passes_and_keeps_failing_files_in_the_denominator(self) -> None:
        files = [self.entry("case.xr", [{"name": "stable", "status": "passed"},
                                         {"name": "new", "status": "passed"}]),
                 self.entry("unimplemented.xr", [], "unsupported syntax")]
        status, output = self.invoke(files, update=True)
        self.assertEqual(status, 0)
        self.assertIn("corpus: 2 files, 2 tests pass, 1 fail or error", output)
        self.assertEqual(gate.read_baseline(self.baseline), ["case.xr::new", "case.xr::stable"])
        updated = self.baseline.read_bytes()
        status, output = self.invoke(files, update=False)
        self.assertEqual(status, 0)
        self.assertIn("regression corpus matches its baseline", output)
        self.assertEqual(self.baseline.read_bytes(), updated)

    def test_verification_rejects_unrecorded_passes_without_writing(self) -> None:
        files = [self.entry("case.xr", [{"name": "stable", "status": "passed"},
                                         {"name": "new", "status": "passed"}])]
        status, output = self.invoke(files, update=False)
        self.assertEqual(status, 1)
        self.assertIn("test(s) pass but are not recorded", output)
        self.assertEqual(self.baseline.read_bytes(), self.original)

    def test_interrupted_file_preserves_the_failure_and_the_unstarted_case(self):
        reason = "[Uncaught Panic] E0446: try! failed: IoError.PermissionDenied"
        entry = self.entry("case.xr", [{"name": "stable", "status": "passed"},
                                      {"name": "symlink", "status": "failed", "message": reason},
                                      {"name": "later", "status": "not_run"}])
        entry.update(tests=3, passed=1, failed=1, errors=0, timeouts=0, skipped=0, notRun=1)
        baseline = self.original + b"case.xr::symlink\r\ncase.xr::later\r\n"
        self.baseline.write_bytes(baseline)
        core, rows = self.observations([entry])
        report = self.root / "report.json"
        output = StringIO()
        with mock.patch.object(gate, "CORPUS", self.corpus), mock.patch.object(gate, "REPO_ROOT", self.root), \
                redirect_stdout(output):
            self.assertEqual(gate.check_results(core, rows, baseline=self.baseline, report=report, update=True), 1)
        text = output.getvalue()
        self.assertEqual(text.count(f"case.xr::symlink: {reason}"), 1)
        self.assertIn("case.xr::later: not_run", text)
        self.assertLess(text.index("case.xr::symlink:"), text.index("case.xr::later:"))
        self.assertIn("1 fail or error, 1 not run", text)
        self.assertIn("refusing --update", text)
        self.assertEqual(self.baseline.read_bytes(), baseline)
        self.assertEqual(json.loads(report.read_bytes())["files"], [entry])

    def test_unrecorded_or_file_failure_explains_all_unstarted_tests_once(self):
        pending = [{"name": name, "status": "not_run"} for name in ("stable", "later")]
        baseline = self.original + b"case.xr::later\r\n"
        self.baseline.write_bytes(baseline)
        for failed in (False, True):
            with self.subTest(failed=failed):
                active = [{"name": "new", "status": "failed", "message": "panic"}] if failed else []
                entry = self.entry("case.xr", active + pending, None if failed else "setup failed")
                entry.update(tests=len(entry["cases"]), passed=0, failed=len(active), errors=1 - len(active),
                             timeouts=0, skipped=0, notRun=2)
                status, text = self.invoke([entry], update=True)
                self.assertEqual(status, 1)
                cause = "case.xr::new: panic" if failed else "case.xr::<file>: setup failed"
                self.assertEqual(text.count(cause), 1)
                for name in ("stable", "later"):
                    self.assertLess(text.index(cause), text.index(f"case.xr::{name}: not_run"))
                self.assertEqual(self.baseline.read_bytes(), baseline)

    def test_before_all_error_explains_each_case_without_an_extra_failure(self):
        reason = "hook @before_all 'setup': [Uncaught Error] Failure.Bad"
        entry = self.entry("case.xr", [{"name": "stable", "status": "error"},
                                      {"name": "other", "status": "error"}], reason)
        entry.update(passed=0, failed=0, errors=2, timeouts=0, skipped=0)
        status, text = self.invoke([entry], update=True)
        self.assertEqual(status, 1)
        self.assertIn("case.xr::stable: " + reason, text)
        self.assertIn("2 fail or error", text)
        self.assertIn("refusing --update", text)
        self.assertEqual(self.baseline.read_bytes(), self.original)

    def test_unstarted_lost_test_is_neither_missing_nor_verified(self):
        lost = self.corpus / gate.LOST
        original = b"gone.xr::blocked | old defect\r\n"
        lost.write_bytes(original)
        stable = self.entry("case.xr", [{"name": "stable", "status": "passed"}])
        for failed in (False, True):
            active = [{"name": "new", "status": "error", "message": "panic"}] if failed else []
            entry = self.entry("gone.xr", active + [{"name": "blocked", "status": "not_run"}],
                               None if failed else "setup failed")
            entry.update(tests=len(entry["cases"]), passed=0, failed=0, errors=1, timeouts=0, skipped=0, notRun=1)
            for update in (False, True):
                with self.subTest(failed=failed, update=update):
                    status, text = self.invoke([stable, entry], update=update)
                    self.assertEqual(status, 1)
                    self.assertNotIn("no longer exist", text)
                    self.assertNotIn("still fail", text)
                    self.assertIn("gone.xr::blocked: not_run", text)
                    self.assertIn("gone.xr::new: panic" if failed else "gone.xr::<file>: setup failed", text)
                    self.assertEqual(lost.read_bytes(), original)
                    self.assertEqual(self.baseline.read_bytes(), self.original)

    def test_interruption_cannot_create_or_replace_an_invalid_baseline(self):
        entry = self.entry("case.xr", [{"name": "stable", "status": "not_run"}], "session failed")
        entry.update(tests=1, passed=0, failed=0, errors=1, timeouts=0, skipped=0, notRun=1)
        for contents in (None, b"# no results\n", b"case.xr::stable\n" * 2):
            self.baseline.unlink(missing_ok=True)
            if contents is not None:
                self.baseline.write_bytes(contents)
            for update in (False, True):
                with self.subTest(contents=contents, update=update):
                    status, output = self.invoke([entry], update)
                    self.assertEqual(status, 1)
                    self.assertIn("missing, empty or duplicate regression baseline", output)
                    self.assertEqual(self.baseline.read_bytes() if self.baseline.exists() else None, contents)

    def test_file_error_does_not_hide_a_lost_test_missing_from_a_complete_plan(self):
        (self.corpus / gate.LOST).write_text("gone.xr::blocked | old defect\n", encoding="utf-8")
        stable = self.entry("case.xr", [{"name": "stable", "status": "passed"}])
        for name in ("other", "blocked"):
            cases = [{"name": name, "status": "skipped"}, {"name": "later", "status": "not_run"}]
            entry = self.entry("gone.xr", cases, "hook interrupted")
            entry.update(tests=2, passed=0, failed=0, skipped=1, timeouts=0, errors=1, notRun=1)
            with self.subTest(name=name):
                status, output = self.invoke([stable, entry], update=False)
                self.assertEqual(status, 1)
                self.assertIn("gone.xr::blocked", output)
                self.assertNotIn("still fail", output)

    def test_unstarted_cases_require_an_interruption_and_exact_counts(self):
        entry = self.entry("case.xr", [{"name": "stable", "status": "not_run"}], "session failed")
        entry.update(tests=1, passed=0, failed=0, errors=1, timeouts=0, skipped=0, notRun=1)
        for invalid in (dict(entry, notRun=0), dict(entry, tests=2), dict(entry, error="", errors=0)):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                gate.collect({"schema": 1, "files": [invalid]}, corpus=self.corpus)

    def test_an_interrupted_plan_cannot_resume_after_an_unstarted_test(self):
        cases = [{"name": "active", "status": "failed"}, {"name": "later", "status": "not_run"},
                 {"name": "ignored", "status": "skipped"}, {"name": "stable", "status": "passed"}]
        entry = self.entry("case.xr", cases)
        entry.update(passed=1, failed=1, skipped=1, timeouts=0, errors=0, notRun=1)
        status, output = self.invoke([entry], update=False)
        self.assertEqual(status, 1)
        self.assertIn("invalid report", output)
        cases.insert(0, cases.pop())
        self.assertEqual(self.invoke([entry], update=False)[0], 0)

    def test_file_errors_are_bounded_by_teardown_and_process_exit(self):
        entry = self.entry("case.xr", [{"name": "stable", "status": "passed"}], "teardown failed")
        for errors in (1, 2, 3, 9999):
            with self.subTest(errors=errors):
                status, output = self.invoke([dict(entry, errors=errors)], update=False)
                self.assertEqual(status, int(errors > 2), output)

    def test_report_cannot_replace_either_baseline(self):
        lost = self.corpus / gate.LOST
        lost.write_bytes(b"# no lost tests\n")
        core, rows = self.observations([self.entry("case.xr", [{"name": "stable", "status": "passed"}])])
        for path in (lost, self.baseline):
            original = path.read_bytes()
            with self.subTest(path=path), mock.patch.object(gate, "CORPUS", self.corpus), \
                    mock.patch.object(gate, "REPO_ROOT", self.root), redirect_stdout(StringIO()):
                self.assertEqual(gate.check_results(core, rows, baseline=self.baseline, report=path), 1)
                self.assertEqual(path.read_bytes(), original)

    def test_partial_or_contradictory_observations_do_not_match_a_stable_pass(self):
        stable = self.entry("case.xr", [{"name": "stable", "status": "passed"}])
        failed = dict(stable, cases=stable["cases"] + [{"name": "active", "status": "failed"}])
        for file, status in ((dict(stable, tests=2, errors=1, error="interrupted"), "failure"),
                             (dict(stable, tests=0, error="interrupted"), "failure"),
                             (dict(stable, failed=1), "pass"), (failed, "pass"), (stable, "failure")):
            core, rows = self.observations([file])
            rows[0]["test"]["status"] = status
            with self.subTest(file=file, status=status), mock.patch.object(gate, "CORPUS", self.corpus), \
                    mock.patch.object(gate, "REPO_ROOT", self.root), redirect_stdout(StringIO()):
                self.assertEqual(gate.check_results(core, rows, baseline=self.baseline, update=True), 1)
                self.assertEqual(self.baseline.read_bytes(), self.original)

    def test_lost_tests_must_exist_and_return_to_the_baseline_when_they_pass(self) -> None:
        lost = self.corpus / gate.LOST
        header = "# Lost tests.\n"
        lost.write_text(header + "gone.xr::case | refused\nfile.xr::case | refused\n", encoding="utf-8")
        stable = self.entry("case.xr", [{"name": "stable", "status": "passed"}])
        failing = [stable, self.entry("gone.xr", [{"name": "case", "status": "failed", "message": "x"}]),
                   self.entry("file.xr", [], "refused")]
        self.assertEqual(self.invoke(failing, update=False)[0], 0)
        self.assertEqual(self.invoke(failing[:2], update=False)[0], 1)
        fixed = [stable, self.entry("gone.xr", [{"name": "case", "status": "passed"}]), failing[2]]
        self.assertEqual(self.invoke(fixed, update=False)[0], 1)
        self.assertEqual(self.invoke(fixed, update=True)[0], 0)
        self.assertEqual(lost.read_text(encoding="utf-8"), header + "file.xr::case | refused\n")
        self.assertEqual(gate.read_baseline(self.baseline), ["case.xr::stable", "gone.xr::case"])
        self.assertEqual(self.invoke(fixed, update=False)[0], 0)
        for text in ("case.xr::stable | refused\n", "file.xr::case\n", "file.xr::case | a\n" * 2):
            lost.write_text(text, encoding="utf-8")
            self.assertEqual(self.invoke(fixed, update=False)[0], 1, text)

    def test_full_results_and_public_report_preserve_zero_test_files(self):
        entries = [self.entry("case.xr", [{"name": "stable", "status": "passed"}]),
                   self.entry("none.xr", []), self.entry("broken.xr", [], "source error")]
        core, rows = self.observations(entries)
        rows[1]["test"]["status"] = "failure"
        rows.append({"group": "negative"})
        report = self.root / "report.json"
        report.write_text("stale", encoding="utf-8")
        with mock.patch.object(gate, "CORPUS", self.corpus), mock.patch.object(gate, "REPO_ROOT", self.root), \
                redirect_stdout(StringIO()), \
                mock.patch.object(gate, "run_corpus", side_effect=AssertionError("unexpected second test run")):
            self.assertEqual(gate.check_results(core, rows, baseline=self.baseline, report=report), 0)
            self.assertEqual(json.loads(report.read_bytes()), {"schema": 1, "files": entries})
            self.assertEqual(gate.collect(report),
                             ({"case.xr::stable"}, {"broken.xr::<file>": "source error"}, set(), 3))

    def test_every_file_without_a_result_is_named_with_its_cause(self):
        core, rows = self.observations([self.entry(name, [{"name": "stable", "status": "passed"}])
                                        for name in ("first.xr", "second.xr", "third.xr")])
        rows[0]["test"].update(status="sanitizer", sanitizer="SUMMARY: MemorySanitizer: use of a value in read_line")
        rows[2]["test"].update(status="timeout", first_diagnostic="")
        output = StringIO()
        with redirect_stdout(output):
            self.assertEqual(1, gate.check_results(core, rows, root=self.root, baseline=self.baseline))
        text = output.getvalue()
        self.assertIn("2 of 3 files have no usable result", text)
        self.assertRegex(text, r"first\.xr: invalid test observation \(sanitizer\): .*in read_line")
        self.assertRegex(text, r"third\.xr: invalid test observation \(timeout\): no diagnostic")
        self.assertNotIn("second.xr", text)

    def test_incomplete_or_stale_observations_never_update_baseline(self):
        core, rows = self.observations([self.entry("case.xr", [{"name": "stable", "status": "passed"}]),
                                       self.entry("none.xr", [])])
        report = self.root / "report.json"
        with mock.patch.object(gate, "CORPUS", self.corpus), mock.patch.object(gate, "REPO_ROOT", self.root), \
                redirect_stdout(StringIO()):
            self.assertEqual(gate.check_results(core, rows, baseline=self.baseline, report=report), 0)
            for invalid in (rows[:1], rows * 2, [rows[0], dict(rows[1], sha256="changed")],
                            [rows[0], dict(rows[1], test={"status": "timeout"})],
                            [rows[0], dict(rows[1], test={"status": "pass", "file": None})],
                            [dict(rows[0], test=rows[1]["test"]), dict(rows[1], test=rows[0]["test"])]):
                with self.subTest(invalid=invalid):
                    self.assertEqual(gate.check_results(core, invalid, baseline=self.baseline,
                                                        report=report, update=True), 1)
                    self.assertEqual(self.baseline.read_bytes(), self.original)

    def test_file_identity_and_coverage_include_import_only_fixtures(self):
        case = {"name": "stable", "status": "passed"}
        files = [self.entry("case.xr", [case]), self.entry("modules/helper.xr", [case])]
        expected = {Path(entry["path"]) for entry in files}
        with mock.patch.object(gate, "CORPUS", self.corpus):
            self.assertEqual(gate.collect({"schema": 1, "files": files}, expected),
                             ({"case.xr::stable"}, {}, set(), 1))
            for invalid in (files[:-1], files * 2, [self.entry("case.xr", [case, case]), files[1]],
                            [self.entry("case.xr", [dict(case, status="unknown")]), files[1]],
                            [dict(files[0], tests=2), files[1]]):
                with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                    gate.collect({"schema": 1, "files": invalid}, expected)


if __name__ == "__main__":
    unittest.main()
