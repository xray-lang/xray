"""Output folders of a test run: a pass removes them, anything else keeps them."""

import io
import json
import os
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr
from pathlib import Path
from unittest.mock import patch

from _support import bootstrap_xraytest, load_module

bootstrap_xraytest()
from xraytest import artifacts  # noqa: E402

KEEP = "XRAY_TEST_KEEP_OUTPUT"


class AttemptFolderTest(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        # A runner names the folder that the system resolves it to.
        self.parent = Path(scratch.name).resolve()
        environment = patch.dict(os.environ)
        environment.start()
        self.addCleanup(environment.stop)
        os.environ.pop(KEEP, None)

    def attempt(self, finish):
        """Write one nested file per folder, then end the run with `finish`."""
        folders = []

        def main():
            for prefix in ("first-", "second-"):
                folder = artifacts.attempt_folder(prefix, self.parent)
                (folder / "case").mkdir()
                (folder / "case/product.o").write_bytes(b"object")
                folders.append(folder)
            return finish()

        log = io.StringIO()
        status = None
        with redirect_stderr(log):
            try:
                status = artifacts.run_attempt(main)
            except BaseException as error:  # noqa: BLE001 - the outcome is the subject
                status = error
        return status, folders, log.getvalue()

    def assert_kept(self, folders, log):
        for folder in folders:
            self.assertEqual((folder / "case/product.o").read_bytes(), b"object")
            self.assertIn(f"test output kept in {folder}\n", log)

    def test_parallel_call_failures_preserve_both_folders_and_source_variants(self):
        runner = load_module("call_runner", Path(__file__).resolve().parents[2] / "cli/run_lir_invoke_try_assert.py")
        fixtures = self.parent / "fixtures"
        fixtures.mkdir()
        rows = {"second": {"source": "b.xr"}, "first": {"source": "a.xr"},
                "again": {"source": "a.xr"}, "last": {"source": "c.xr"}}
        (fixtures / "cases.json").write_text(json.dumps(rows), encoding="utf-8")
        for name in ("a.xr", "b.xr", "c.xr"):
            (fixtures / name).write_text("print(1)", encoding="utf-8")

        def fail(root, binary, compiler, work, environment, variants, paranoid, sources):
            names = [name for path, cases in sources for name, case in cases]
            (work / "case").mkdir()
            (work / "case/product.o").write_bytes(b"object")
            (work / "names").write_text(",".join(names), encoding="utf-8")
            return [("rejected", names[0])]

        args = ["runner", "--root", str(self.parent), "--binary", "unused", "--jobs", "2",
                "--fixtures", "fixtures", "--output", str(self.parent)]
        log = io.StringIO()
        with patch.object(sys, "argv", args), patch.object(runner, "run_sources", fail), redirect_stderr(log):
            with self.assertRaisesRegex(SystemExit, "2 error call checks failed"):
                artifacts.run_attempt(runner.main)
        folders = sorted(self.parent.glob("try-assert-*"))
        self.assert_kept(folders, log.getvalue())
        self.assertCountEqual([p.joinpath("names").read_text(encoding="utf-8") for p in folders],
                              ["first,again,last", "second"])
        self.assertLess(log.getvalue().index("'first'"), log.getvalue().index("'second'"))

        def interrupt(*params):
            result = fail(*params)
            if result[0][1] == "first":
                raise OSError("worker write failed")
            return result

        log = io.StringIO()
        with patch.object(sys, "argv", args), patch.object(runner, "run_sources", interrupt), redirect_stderr(log):
            with self.assertRaisesRegex(OSError, "worker write failed"):
                artifacts.run_attempt(runner.main)
        self.assertIn("'second'", log.getvalue())
        extra = set(self.parent.glob("try-assert-*")) - set(folders)
        self.assertEqual(len(extra), 2)
        self.assert_kept(extra, log.getvalue())

    def test_a_pass_removes_every_folder_of_the_run_and_nothing_else(self):
        other = self.parent / "first-of-another-run"
        other.mkdir()
        for passed in (None, 0):
            status, folders, log = self.attempt(lambda: passed)
            self.assertEqual((status, log), (passed, ""))
            self.assertEqual(len(folders), 2)
            self.assertEqual(list(self.parent.iterdir()), [other])

    def test_a_clean_exit_is_a_pass(self):
        status, _, log = self.attempt(lambda: sys.exit(0))
        self.assertIsInstance(status, SystemExit)
        self.assertEqual((list(self.parent.iterdir()), log), ([], ""))

    def test_a_failure_keeps_and_names_its_folders(self):
        def broken_check():
            raise AssertionError("wrong output")

        for finish in (lambda: 1, lambda: sys.exit(2), lambda: sys.exit("3 checks failed"), broken_check):
            _, folders, log = self.attempt(finish)
            self.assert_kept(folders, log)

    def test_a_failure_does_not_keep_the_folders_of_a_later_pass(self):
        _, failed, _ = self.attempt(lambda: 1)
        self.attempt(lambda: 0)
        self.assertEqual(sorted(self.parent.iterdir()), sorted(failed))

    def test_the_switch_keeps_the_folders_of_a_pass(self):
        os.environ[KEEP] = "1"
        status, folders, log = self.attempt(lambda: 0)
        self.assertEqual(status, 0)
        self.assert_kept(folders, log)

    def test_a_relative_parent_survives_a_change_of_directory(self):
        script = ("import os, sys\n"
                  f"sys.path.insert(0, {str(Path(artifacts.__file__).resolve().parents[1])!r})\n"
                  "from xraytest.artifacts import attempt_folder, run_attempt\n"
                  "def main():\n"
                  "    attempt_folder('run-', 'output')\n"
                  "    os.chdir('elsewhere')\n"
                  "raise SystemExit(run_attempt(main))\n")
        for name in ("output", "elsewhere"):
            (self.parent / name).mkdir()
        subprocess.run([sys.executable, "-c", script], cwd=self.parent, check=True, timeout=60)
        self.assertEqual(list((self.parent / "output").iterdir()), [])


if __name__ == "__main__":
    unittest.main()
