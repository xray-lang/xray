"""The table of known failures must match a run in both directions."""

from pathlib import Path
import tempfile
import unittest

from _support import bootstrap_xraytest

bootstrap_xraytest()
from xraytest import quarantine  # noqa: E402

REST = "A | 2026-12-22 | some-entry | why"


def rows(*lines):
    return quarantine.parse("# comment\n\n" + "\n".join(lines))


def differences(entries, results, *, registered=None, host="macos", build="release"):
    results = {name: value if isinstance(value, tuple) else (value, "") for name, value in results.items()}
    return quarantine.compare(entries, results, registered or set(results), host, build)


class TableTest(unittest.TestCase):
    def test_invalid_lines_are_refused(self):
        for line, what in (("a | all | defect | A | 2026-12-22 | some-entry", "expected"),
                           (f"a | mars | defect | {REST}", "where"), (f"a | all | flaky | {REST}", "kind"),
                           ("a | all | defect | Z | 2026-12-22 | some-entry | why", "lane"),
                           ("a | all | defect | A | 2026-13-01 | some-entry | why", "date"),
                           ("a | all | defect | A | 2026-12-22 | Some Entry | why", "ledger"),
                           (f"a:: | all | defect | {REST}", "test")):
            with self.subTest(line=line), self.assertRaisesRegex(quarantine.QuarantineError, what):
                rows(line)

    def test_an_entry_is_listed_once(self):
        with self.assertRaisesRegex(quarantine.QuarantineError, "listed twice"):
            rows(f"a | macos | defect | {REST}", f"a | linux | defect | {REST}")
        with self.assertRaisesRegex(quarantine.QuarantineError, "as a whole"):
            rows(f"a::test_x | all | defect | {REST}", f"a | all | defect | {REST}")


class CompareTest(unittest.TestCase):
    def test_both_directions_fail(self):
        entries = rows(f"a | all | defect | {REST}", f"b | all | defect | {REST}")
        self.assertEqual(differences(entries, {"a": "fail", "b": "fail", "c": "run"}), [])
        self.assertEqual(differences(entries, {"a": "run", "b": "fail", "c": "fail"}),
                         ["now passes: a", "new failure: c"])

    def test_a_test_that_did_not_run_says_nothing(self):
        entries = rows(f"a | all | defect | {REST}")
        self.assertEqual(differences(entries, {"a": "skip"}), [])
        self.assertEqual(differences(entries, {"b": "run"}, registered={"a", "b"}), [])

    def test_an_unregistered_entry_fails(self):
        entries = rows(f"a | all | defect | {REST}")
        self.assertEqual(differences(entries, {"b": "run"}), ["not registered: a"])

    def test_a_nondeterministic_test_may_do_either(self):
        entries = rows(f"a | all | nondeterministic | {REST}")
        self.assertEqual(differences(entries, {"a": "run"}), [])
        self.assertEqual(differences(entries, {"a": "fail"}), [])

    def test_a_sanitizer_report_is_never_known(self):
        entries = rows(f"a | all | defect | {REST}")
        report = "SUMMARY: AddressSanitizer: heap-use-after-free x.c:1\n"
        self.assertEqual(differences(entries, {"a": ("fail", report)}), ["sanitizer report: a"])

    def test_an_entry_covers_only_its_host_and_build(self):
        entries = rows(f"a | linux+asan | defect | {REST}")
        self.assertEqual(differences(entries, {"a": "fail"}, host="linux", build="asan"), [])
        self.assertEqual(differences(entries, {"a": "fail"}, host="linux"), ["new failure: a"])
        self.assertEqual(differences(entries, {"a": "fail"}, build="asan"), ["new failure: a"])
        self.assertEqual(differences(entries, {"a": "run"}), [])

    def test_cases_of_one_suite_match_exactly(self):
        entries = rows(f"s::test_x | all | defect | {REST}", f"s::test_y | all | defect | {REST}")
        output = "FAIL: test_x (__main__.S.test_x) (backend='vm')\nERROR: test_y (__main__.S.test_y)\n"
        self.assertEqual(differences(entries, {"s": ("fail", output)}), [])
        self.assertEqual(differences(entries, {"s": ("fail", output.replace("test_y", "test_z"))}),
                         ["new failure: s::test_z", "now passes: s::test_y"])
        self.assertEqual(differences(entries, {"s": "run"}), ["now passes: s::test_x", "now passes: s::test_y"])
        self.assertEqual(differences(entries, {"s": ("fail", "Traceback\n")}), ["failed outside its cases: s"])


class ReportTest(unittest.TestCase):
    def test_outcomes_of_a_ctest_report(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder, "r.xml")
            path.write_text('<testsuite><testcase name="a" status="run"/>'
                            '<testcase name="b" status="fail"><failure/><system-out>text</system-out></testcase>'
                            '<testcase name="c" status="notrun"><skipped/></testcase>'
                            '<testcase name="d" status="notrun"><skipped message="Unable to find executable"/>'
                            '</testcase></testsuite>', encoding="utf-8")
            self.assertEqual(quarantine.read_junit(path),
                             {"a": ("run", ""), "b": ("fail", "text"), "c": ("skip", ""), "d": ("fail", "")})
            path.write_text("<testsuite/>", encoding="utf-8")
            with self.assertRaisesRegex(quarantine.QuarantineError, "no results"):
                quarantine.read_junit(path)


if __name__ == "__main__":
    unittest.main()
