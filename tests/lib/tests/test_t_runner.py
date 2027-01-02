"""The test runner: what it selects and builds, and who judges a run."""

import io
import os
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from unittest import mock

from _support import bootstrap_xraytest

bootstrap_xraytest()

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "scripts"))
import sanitize  # noqa: E402
import t as runner  # noqa: E402

TESTS = ("test_vm", "programs_1", "programs_2")


class RunnerTest(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory(prefix="xr-t-runner-")
        self.addCleanup(self.folder.cleanup)
        self.table = Path(self.folder.name, "quarantine.txt")
        self.build = Path(self.folder.name, "build")
        self.build.mkdir()
        (self.build / "CMakeCache.txt").write_text("", encoding="utf-8")

    def start(self, *arguments, failing=(), known="", not_run=(), changed=(), build_error=None,
              prebuilt=False, tool=runner):
        """Run on a tree whose tests fail as stated: exit code, built targets, output."""
        self.table.write_text(known, encoding="utf-8")
        tree = mock.Mock(build=self.build, inventory=dict.fromkeys(TESTS), ctest="ctest")
        tree.refresh.return_value = tree.resolve_all.return_value = tree
        tree.build_targets.side_effect = lambda names: [f"targets of {name}" for name in names]
        selected = []

        def listed(_tree, options):
            wanted = options[options.index("-R") + 1].strip("^()$").split("|") if "-R" in options else [""]
            selected[:] = [name for name in TESTS if any(part in name for part in wanted)]
            return list(selected)

        def ctest(command):
            cases = "".join(f'<testcase name="{name}" status="run">{"<failure/>" * (name in failing)}</testcase>'
                            for name in selected if name not in not_run)
            Path(command[command.index("--output-junit") + 1]).write_text(f"<testsuite>{cases}</testsuite>", encoding="utf-8")
            return 8 if set(selected) & set(failing) else 0

        output = io.StringIO()
        # The outer run may use a prebuilt tree while this simulated run must build its targets.
        env = {"XR_BUILD_DIR": str(self.build), "XR_BUILD_LOCK_TIMEOUT": "0", "XR_NO_BUILD": "1" if prebuilt else "0"}
        with mock.patch.dict(os.environ, env), \
                mock.patch.object(runner.Tree, "open", return_value=tree), \
                mock.patch.object(runner, "listed", listed), \
                mock.patch.object(runner.affected_tests, "report", return_value=list(changed)) as report, \
                mock.patch.object(runner, "build", side_effect=build_error) as build, \
                mock.patch.object(runner.proc, "run_passthrough", ctest), \
                mock.patch.object(runner.check_quarantine, "TABLE", self.table), \
                mock.patch.object(runner.msvc, "activate"), \
                redirect_stdout(output), redirect_stderr(output):
            code = tool.main(list(arguments))
        self.base = report.call_args.args[1] if report.called else None
        return code, [call.args[1] for call in build.call_args_list], output.getvalue()

    def test_a_complete_run_builds_everything_and_the_table_judges_it(self):
        known = "programs_1 | all | defect | A | 2026-12-01 | known | reason\n"
        for failing, not_run, code, text in ((("programs_1",), (), 0, "3 of 3 tests passed"),
                                             (("programs_1", "test_vm"), (), 1, "new failure: test_vm"),
                                             ((), (), 1, "now passes: programs_1"),
                                             (("programs_1",), ("test_vm",), 1, "did not run: test_vm")):
            with self.subTest(text=text):
                result = self.start(failing=failing, not_run=not_run, known=known)
                self.assertEqual(result[:2], (code, [["all"]]))
                self.assertIn(text, result[2])

    def test_a_selection_builds_its_targets_and_the_same_table_judges_it(self):
        known = "programs_1 | all | defect | A | 2026-12-01 | known | reason\n"
        self.assertEqual(self.start("-R", "vm", known=known)[:2], (0, [["targets of test_vm"]]))
        self.assertEqual(self.start("-R", "vm", failing=("test_vm",))[0], 1)
        self.assertEqual(self.start("-R", "programs_1", failing=("programs_1",), known=known)[0], 0)
        self.assertEqual(self.start("-R", "nothing")[:2], (2, []))

    def test_a_prebuilt_tree_still_reports_failures_and_missing_tests(self):
        self.assertEqual(self.start(prebuilt=True)[:2], (0, []))
        code, built, output = self.start(prebuilt=True, failing=("test_vm",), not_run=("programs_2",))
        self.assertEqual((code, built), (1, []))
        self.assertIn("new failure: test_vm", output)
        self.assertIn("did not run: programs_2", output)

    def test_the_tests_that_a_change_can_affect(self):
        code, built, output = self.start("affected", changed=("programs_1", "programs_2"), failing=("test_vm",))
        self.assertEqual((code, built), (0, [["targets of programs_1", "targets of programs_2"]]))
        self.assertIn("2 of 3 tests passed", output)
        self.assertEqual(self.base, "origin/main")
        code, built, output = self.start("affected", "HEAD~2")
        self.assertEqual((code, built, self.base), (0, [], "HEAD~2"))
        self.assertIn("reaches no test", output)

    def test_nothing_runs_without_a_build_or_in_a_busy_tree(self):
        code, _, output = self.start(build_error=runner.Failure("build failed"))
        self.assertEqual(code, 2)
        self.assertIn("build failed", output)
        with runner.buildlock.BuildTreeLock(self.build, 0):
            code, built, output = self.start()
        self.assertEqual((code, built), (2, []))
        self.assertIn("timed out waiting", output)

    def test_a_sanitizer_configures_its_tree_and_chooses_its_tests(self):
        for host, kind, selection in (("linux", "leak", ["-R", "^test_"]),
                                      ("darwin", "thread", ["-L", "^(concurrency|native-runtime)$"]),
                                      ("win32", "address", [])):
            with self.subTest(kind=kind), mock.patch.object(sanitize.sys, "platform", host), \
                    mock.patch.object(sanitize, "configure") as configure, \
                    mock.patch.object(runner, "run", return_value=0) as run:
                self.assertEqual(self.start(kind, tool=sanitize)[0], 0)
                self.assertEqual(configure.call_args.args, (sanitize.KINDS[kind], self.build))
                self.assertEqual(run.call_args.args, (self.build, selection))
                self.assertEqual(self.start(kind, "-R", "vm", tool=sanitize)[0], 0)
                self.assertEqual(run.call_args.args, (self.build, ["-R", "vm"]))
        with mock.patch.object(sanitize.sys, "platform", "win32"):
            code, built, output = self.start("thread", tool=sanitize)
        self.assertEqual((code, built), (2, []))
        self.assertIn("no thread sanitizer on win32", output)


if __name__ == "__main__":
    unittest.main()
