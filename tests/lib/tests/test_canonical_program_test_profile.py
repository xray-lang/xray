import importlib.util
import re
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[3]
SPEC = importlib.util.spec_from_file_location(
    "canonical_program_test_profile",
    ROOT / "scripts" / "canonical_program_test_profile.py",
)
assert SPEC and SPEC.loader
profile = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(profile)


class ExactInventoryEvidenceTests(unittest.TestCase):
    def test_regex_is_exact(self) -> None:
        names = ("alpha", "beta.gamma", "delta+1")
        pattern = re.compile(profile.ctest_regex(names))
        for name in names:
            self.assertIsNotNone(pattern.fullmatch(name))
            self.assertIsNone(pattern.fullmatch(name + "_shadow"))
            self.assertIsNone(pattern.fullmatch("prefix_" + name))
        self.assertIsNone(pattern.fullmatch("betaXgamma"))

    def test_ctest_listing_parser_ignores_noise(self) -> None:
        output = """Test project C:/work/build
          Test #12: alpha
        missing executable warning
          Test #104: beta
        Total Tests: 2
        """
        self.assertEqual(profile.listed_ctest_names(output), ("alpha", "beta"))

    def test_missing_names_reports_every_absent_name_in_order(self) -> None:
        self.assertEqual(profile.missing_names(("alpha", "beta"), {"alpha", "beta", "x"}), ())
        self.assertEqual(
            profile.missing_names(("gamma", "alpha", "beta"), {"alpha"}),
            ("beta", "gamma"),
        )

    def test_execution_report_reads_exact_testcase_names(self) -> None:
        with tempfile.TemporaryDirectory(prefix="xr-exact-junit-") as directory:
            report = Path(directory) / "ctest.xml"
            report.write_text(
                "<testsuite tests='2'>"
                "<testcase name='alpha' status='run'/>"
                "<testcase name='beta'><failure/></testcase>"
                "</testsuite>",
                encoding="utf-8",
            )
            self.assertEqual(profile.executed_ctest_names(report), ("alpha", "beta"))

    def test_execution_report_rejects_missing_malformed_and_unnamed_evidence(self) -> None:
        with tempfile.TemporaryDirectory(prefix="xr-exact-junit-") as directory:
            report = Path(directory) / "ctest.xml"
            with self.assertRaisesRegex(profile.InventoryError, "missing"):
                profile.executed_ctest_names(report)
            report.write_text("<testsuite>", encoding="utf-8")
            with self.assertRaisesRegex(profile.InventoryError, "malformed"):
                profile.executed_ctest_names(report)
            report.write_text("<testsuite><testcase/></testsuite>", encoding="utf-8")
            with self.assertRaisesRegex(profile.InventoryError, "unnamed"):
                profile.executed_ctest_names(report)

    def test_execution_report_rejects_skipped_and_duplicate_tests(self) -> None:
        reports = {
            "non-executed": (
                "<testsuite><testcase name='alpha' status='notrun'/></testsuite>"
            ),
            "duplicate": (
                "<testsuite><testcase name='alpha'/><testcase name='alpha'/></testsuite>"
            ),
        }
        with tempfile.TemporaryDirectory(prefix="xr-exact-junit-") as directory:
            report = Path(directory) / "ctest.xml"
            for message, contents in reports.items():
                with self.subTest(message=message):
                    report.write_text(contents, encoding="utf-8")
                    with self.assertRaisesRegex(profile.InventoryError, message):
                        profile.executed_ctest_names(report)

    def test_namespaced_junit_testcases_are_read(self) -> None:
        with tempfile.TemporaryDirectory(prefix="xr-exact-junit-") as directory:
            report = Path(directory) / "ctest.xml"
            report.write_text(
                "<s:testsuite xmlns:s='urn:example'>"
                "<s:testcase name='alpha'/>"
                "</s:testsuite>",
                encoding="utf-8",
            )
            self.assertEqual(profile.executed_ctest_names(report), ("alpha",))


if __name__ == "__main__":
    unittest.main()
