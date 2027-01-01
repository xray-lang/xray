"""The runner of the stated programs must report every way in which a program can differ."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

import run_programs as runner

BINARY = None
HELLO = 'print("hello")\n'
PANIC = "fn quotient(a: i64, b: i64) -> i64 { return a / b }\nprint(quotient(1, 0))\n"
REFUSED = "const text: String = 1\n"
# The task never looks for its cancellation. It runs until the test has read the advice,
# however late a busy machine lets the runtime write it; the minute only ends a hang.
LATE = """import time

fn compute(started: Sender<i64>) {
    const start = time.monotonic()
    _ = started.trySend(1)
    while (time.monotonic() - start < 60000) {}
}

const (tx, rx) = Channel<i64>(1)
var task = go compute(tx)
_ = rx.recv()
task.cancel()
_ = task.awaitResult()
"""


class Programs(unittest.TestCase):
    maxDiff = None

    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name).resolve()
        self.folder = self.root / runner.ROOTS[""] / "group"
        self.folder.mkdir(parents=True)

    def write(self, cases, **programs):
        for name, text in programs.items():
            (self.folder / f"{name}.xr").write_text(text, encoding="utf-8")
        (self.folder / "cases.json").write_text(json.dumps(cases), encoding="utf-8")

    def run_all(self, *options):
        environment = {name: value for name, value in os.environ.items() if name != "XRAY_TEST_KEEP_OUTPUT"}
        result = subprocess.run([sys.executable, "-X", "utf8", runner.__file__, "--binary", BINARY, "--root", self.root,
                                 "--output", self.root / "output", "--jobs", "2", *options],
                                env=environment, capture_output=True, text=True, encoding="utf-8", errors="strict")
        return result.returncode, result.stdout, result.stderr

    def test_a_folder_that_states_the_truth_passes_and_leaves_nothing(self):
        self.write({"hello": {"stdout": "hello\n"}, "other_name": {"source": "hello.xr", "stdout": "hello\n"}},
                   hello=HELLO)
        status, stdout, stderr = self.run_all()
        self.assertEqual((status, stderr), (0, ""), stdout)
        self.assertIn("2 cases, 4 runs, 0 failed", stdout)
        self.assertEqual(list((self.root / "output").iterdir()), [])

    def test_each_wrong_statement_fails_on_both_backends(self):
        self.write({"stdout": {"source": "hello.xr", "stdout": "other\n"},
                    "stderr": {"source": "hello.xr", "stdout": "hello\n", "stderr": "warning\n"},
                    "exit": {"source": "hello.xr", "stdout": "hello\n", "exit": 1},
                    "panic": {"exit": 0},
                    "checks": {"source": "hello.xr", "source_error": ":1:1: error: refused"},
                    "lowers": {"source": "hello.xr", "lowering_error": ":1:1: refused"},
                    "right": {"source": "hello.xr", "stdout": "hello\n"}},
                   hello=HELLO, panic=PANIC)
        status, stdout, stderr = self.run_all()
        self.assertEqual(status, 1)
        self.assertIn("6 failed", stdout)
        for name in ("stdout", "stderr", "exit", "panic"):
            for backend in ("vm", "native"):
                self.assertIn(f"FAIL group/{name}: {backend}\n", stderr)
        for name in ("checks", "lowers"):
            self.assertIn(f"FAIL group/{name}: ", stderr)
        self.assertNotIn("group/right", stderr)

    def test_the_advice_about_a_late_cancellation_is_no_output(self):
        late = self.root / "late.xr"
        late.write_text(LATE, encoding="utf-8")
        with subprocess.Popen([BINARY, "run", late], stderr=subprocess.PIPE) as process:
            advice = process.stderr.readline()
            process.kill()
        self.assertRegex(advice, runner.CANCEL_ADVICE)
        text = json.dumps(advice.decode("utf-8"), ensure_ascii=False)
        self.write({"advice": {"stdout": "done\n"}, "more": {"stdout": "done\n", "stderr": "own\n"}},
                   advice=f'import io\nio.writeStderr({text})\nprint("done")\n',
                   more=f'import io\nio.writeStderr({text})\nio.writeStderr("own\\n")\nprint("done")\n')
        self.assertEqual(self.run_all()[::2], (0, ""))

    def test_rounds_run_by_count_and_by_time(self):
        self.write({"hello": {"stdout": "hello\n"}}, hello=HELLO)
        folder = self.root / runner.ROOTS["diff/"] / runner.CONCURRENCY[0].removeprefix("diff/")
        folder.parent.mkdir(parents=True)
        self.folder.rename(folder)
        for options, enough in ((("--rounds", "5"), lambda runs: runs == 12), (("--minutes", "0"), lambda runs: runs == 2),
                                (("--minutes", "0.05"), lambda runs: runs > 2)):
            status, stdout, stderr = self.run_all(*options)
            self.assertEqual((status, stderr), (0, ""), stdout)
            self.assertTrue(enough(int(re.search(r"1 cases, (\d+) runs, 0 failed", stdout)[1])), stdout)

    def test_the_error_of_a_refused_program_is_exact(self):
        self.write({"refused": {"source_error": ""}}, refused=REFUSED)
        said = subprocess.run([BINARY, "check", self.folder / "refused.xr"], capture_output=True)
        error = said.stderr.decode("utf-8").replace("\r\n", "\n").removeprefix(str(self.folder / "refused.xr"))[:-1]
        self.assertTrue(error.startswith(":1:"), said)
        self.write({"refused": {"source_error": error}})
        self.assertEqual(self.run_all()[0], 0)
        self.write({"refused": {"source_error": error[:-1]}})
        self.assertEqual(self.run_all()[0], 1)

    def test_every_program_belongs_to_a_case(self):
        self.write({"hello": {}}, hello='import { one } from "./part"\n' + HELLO, part="export const one = 1\n")
        self.assertEqual(len(runner.load(self.root, "group")), 1)
        (self.folder / "forgotten.xr").write_text(HELLO, encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "forgotten.xr: no case runs"):
            runner.load(self.root, "group")

    def test_unknown_keys_missing_programs_and_empty_folders_are_refused(self):
        for cases in ({"hello": {"stdot": ""}}, {"missing": {}}, {"hello": {"source": "../hello.xr"}}, {}):
            self.write(cases, hello=HELLO)
            with self.subTest(cases=cases), self.assertRaises(ValueError):
                runner.load(self.root, "group")

    def test_the_shards_hold_every_case_once(self):
        folders = {str(size): [runner.Case(str(size), str(name), Path(), {}) for name in range(size)]
                   for size in (1, 2, 3, 5, 8, 13)}
        parts = [runner.shard(folders, index, 3) for index in range(3)]
        self.assertCountEqual([case.label for part in parts for case in part],
                              [case.label for cases in folders.values() for case in cases])
        self.assertLessEqual(max(map(len, parts)) - min(map(len, parts)), 1)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--binary", type=Path, required=True)
    options, rest = parser.parse_known_args()
    BINARY = options.binary.resolve()
    unittest.main(argv=[sys.argv[0], *rest])
