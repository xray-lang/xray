"""Check that the CI shards hold every registered test once."""

from contextlib import ExitStack, redirect_stdout
from io import StringIO
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
import verify_current_build as verify


class Shards(unittest.TestCase):
    def test_shards_are_disjoint_and_complete(self):
        names = [f"test_{index}" for index in range(23)] + sorted(verify.NESTED_BUILDS)
        for count in (1, 2, 5, 30):
            shards = [verify.shard_tests(names, index, count) for index in range(1, count + 1)]
            self.assertEqual(sorted(name for shard in shards for name in shard),
                             sorted(set(names) - verify.NESTED_BUILDS))
            self.assertLessEqual(max(map(len, shards)) - min(map(len, shards)), 1)

    def test_only_unexpected_failures_are_printed(self):
        case = '<testcase name="{0}" time="1.5"><failure/><system-out>output of {0}</system-out></testcase>'
        with tempfile.TemporaryDirectory(prefix="xray_verify_") as folder:
            junit = Path(folder) / "current.xml"
            junit.write_text("<testsuite>" + "".join(map(case.format, ("known", "new", "suite")))
                             + '<testcase name="fixed"/></testsuite>', encoding="utf-8")
            printed = StringIO()
            with redirect_stdout(printed):
                verify.report_failures(junit, ["new failure: new", "new failure: suite::case", "now passes: fixed"])
        self.assertIn("Failed test: new (1.50 s)\n  output of new", printed.getvalue())
        self.assertIn("output of suite", printed.getvalue())
        self.assertNotIn("known", printed.getvalue())
        self.assertNotIn("fixed", printed.getvalue())


class TestDrivers(unittest.TestCase):
    def verify_shard(self, tests, cases, shard="1/1", table="", exit_code=0):
        with tempfile.TemporaryDirectory(prefix="xray_verify_") as folder:
            root = Path(folder)
            (root / "CMakeCache.txt").write_text(
                "CMAKE_PROJECT_NAME:STATIC=Xray\nCMAKE_GENERATOR:INTERNAL=Ninja\nXR_XIR_PARANOID:BOOL=OFF\n",
                encoding="utf-8")
            known = root / "quarantine.txt"
            known.write_text(table, encoding="utf-8")

            def run(command, *, stdout, stderr, check):
                if "--version" in command:
                    stdout.write(b'{"commit":"abc","dirty":false}')
                elif "--show-only=json-v1" in command:
                    stdout.write(json.dumps({"tests": tests}).encode())
                else:
                    self.assertIsNotNone(cases, "a missing command should stop execution after listing")
                    report = Path(command[command.index("--output-junit") + 1])
                    report.write_text(f"<testsuite>{cases}</testsuite>", encoding="utf-8")
                    return verify.subprocess.CompletedProcess(command, exit_code)
                return verify.subprocess.CompletedProcess(command, 0)

            args = ["verify", "--build", folder, "--evidence", folder, "--shard", shard]
            with ExitStack() as patches, redirect_stdout(StringIO()):
                patches.enter_context(mock.patch.object(sys, "argv", args))
                patches.enter_context(mock.patch.object(verify.subprocess, "check_output", return_value="abc"))
                patches.enter_context(mock.patch.object(verify.subprocess, "run", side_effect=run))
                patches.enter_context(mock.patch.object(verify.check_quarantine, "TABLE", known))
                verify.main()

    def test_missing_commands_stop_the_selected_shard_before_execution(self):
        for row in ({"name": "missing"}, {"name": "missing", "command": []},
                    {"name": "missing", "command": [""]}):
            with self.subTest(row=row), self.assertRaisesRegex(RuntimeError, ": missing$"):
                self.verify_shard([row, {"name": "other"}], None, shard="1/2")

    def test_disappearing_driver_is_not_a_host_skip_or_a_known_failure(self):
        tests = [{"name": "driver", "command": ["driver.exe"],
                  "properties": [{"name": "SKIP_RETURN_CODE", "value": 77}]}]
        cases = ('<testcase name="driver" status="notrun">'
                 '<skipped message="Unable to find executable"/></testcase>')
        for table in ("", "driver | all | defect | A | 2026-12-22 | some-entry | known failure"):
            with self.subTest(table=table), self.assertRaisesRegex(RuntimeError, ": driver$"):
                self.verify_shard(tests, cases, table=table, exit_code=8)

    def test_disabled_and_out_of_shard_tests_do_not_need_drivers(self):
        tests = [{"name": "disabled", "properties": [{"name": "DISABLED", "value": True}]},
                 {"name": "excluded"}, {"name": "known", "command": ["driver"]},
                 {"name": "other"}, {"name": "skipped", "command": ["tool"]},
                 *({"name": name} for name in verify.NESTED_BUILDS)]
        cases = ('<testcase name="disabled" status="disabled"/>'
                 '<testcase name="known" status="fail"><failure/></testcase>'
                 '<testcase name="skipped" status="notrun"><skipped message="SKIP_RETURN_CODE=77"/></testcase>')
        table = "known | all | defect | A | 2026-12-22 | some-entry | known failure"
        self.verify_shard(tests, cases, shard="1/2", table=table, exit_code=8)


if __name__ == "__main__":
    unittest.main()
