"""Exercise the actual test command and its shared Program execution owner."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import test_actions


class ProgramTestCommand(unittest.TestCase):
    def invoke(self, files, expected, *options, contains=(), absent=()):
        with tempfile.TemporaryDirectory(prefix="xray-program-tests-") as directory:
            root = Path(directory)
            entries = []
            for name, source in files.items():
                path = root / name
                path.write_text(source, encoding="utf-8")
                if name.endswith("_test.xr"):
                    entries.append(str(path))
            result = subprocess.run(
                [str(XRAY), "test", *entries, *options], cwd=ROOT,
                capture_output=True, timeout=30,
                env={**os.environ, "NO_COLOR": "1"},
            )
            text = result.stdout.decode("utf-8", errors="replace")
            errors = result.stderr.decode("utf-8", errors="replace")
            self.assertEqual(result.returncode, expected, text + errors)
            self.assertNotIn("AddressSanitizer", errors)
            self.assertNotIn("runtime error:", errors)
            for value in contains:
                self.assertIn(value, text + errors)
            for value in absent:
                self.assertNotIn(value, text + errors)
            return text

    def test_module_state_hooks_skip_and_import_discovery(self):
        self.invoke({
            "library.xr": '''
const counter = Atomic(40)
export fn bump() -> i64 { return counter.fetchAdd(1) + 1 }
@test
fn importedTestMustNotRun() { assert(false) }
''',
            "main_test.xr": '''
import "./library"
var counter: i64 = 0
@before_all
fn setup() { counter = library.bump(); assert(counter == 41) }
@before_each
fn before() { counter = counter + 1 }
@after_each
fn after() { counter = counter + 1 }
@test
fn first() { assert(counter == 42); assert(library.bump() == 42) }
@test
fn second() { assert(counter == 44); assert(library.bump() == 43) }
@after_all
fn done() { assert(counter == 45) }
@test(skip)
fn skipped() { assert(false) }
''',
        }, 0, "--jobs", "1", contains=("2 passed", "1 skipped"))

    def test_host_path_results_run_in_a_test_process(self):
        self.invoke({"main_test.xr": '''import io
@test
fn paths() throws(io.IoError) {
    const dir = io.createTempDir()
    assert(io.isDir(io.realpath(dir)))
    io.removeAll(dir)
    assert(!io.exists(dir))
}
'''}, 0, "--jobs", "1", contains=("1 passed",))

    def test_process_per_file_and_per_expected_panic(self):
        source = '''import os
import "./shared"
var count: i64 = 0
@before_all
fn setup() { count = shared.initial(); print(os.pid()); print(os.parentPid()) }
@test
fn first() { expectEqual(count, 41); count = 42; print(os.pid()) }
@test(panics: "E0445")
fn expected() { expectEqual(count, 41); print(os.pid()); assert(false, "expected") }
@test
fn second() { expectEqual(count, 42); print(os.pid()) }
@after_all
fn teardown() { print(os.pid()) }
'''
        with tempfile.TemporaryDirectory(prefix="xray-test-pids-") as directory:
            root = Path(directory)
            (root / "shared.xr").write_text('export fn initial() -> i64 { return 41 }\n', encoding="utf-8")
            files = [root / name for name in ("a.xr", "b.xr")]
            for path in files:
                path.write_text(source, encoding="utf-8")
            with subprocess.Popen([XRAY, "test", *files, "--jobs", "1"], cwd=ROOT,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE) as supervisor:
                try:
                    stdout, stderr = supervisor.communicate(timeout=30)
                except subprocess.TimeoutExpired:
                    supervisor.kill()
                    supervisor.communicate()
                    raise
            self.assertEqual((supervisor.returncode, stderr), (0, b"xray test: 6 passed, 0 failed, 0 skipped\n"))
            pids = list(map(int, stdout.splitlines()))
            self.assertEqual(len(pids), 16)
            for base in (0, 8):
                child, isolated = pids[base], pids[base + 3]
                self.assertEqual(pids[base:base + 8],
                                 [child, supervisor.pid, child, isolated, child, isolated, child, child])
                self.assertEqual(len({child, isolated, supervisor.pid}), 3)
            self.assertNotEqual(pids[0], pids[8])

    def test_report_preserves_fatal_actions_and_user_message(self):
        programs = ROOT / "tests/lir/programs"
        files = {
            "a_message.xr": test_actions.PANIC_MESSAGE,
            "b_setup.xr": '@before_each\nfn setup() { assert(false, "broken setup") }\n@test\nfn selected() {}\n',
            "c_suite.xr": '@before_all\nfn prepare() { assert(false, "no fixture") }\n@test\nfn untouched() {}\n',
            "d_wrong.xr": '@test(panics: "E0413")\nfn mismatch() { assert(false, "wrong diagnosis") }\n'
                          '@test\nfn continued() { print(14) }\n',
            "e_ok.xr": test_actions.PANIC_NEXT,
            "f_teardown.xr": '@test\nfn complete() {}\n@after_all\nfn finish() { assert(false, "broken teardown") }\n',
        }
        with tempfile.TemporaryDirectory(prefix="xray-test-actions-") as directory:
            root = Path(directory)
            (root / "test-role-helper.xr").write_bytes((programs / "test-role-helper.xr").read_bytes())
            for name, source in files.items():
                test_actions.write_source(root, name, source)
            entries = [root / name for name in files]
            rows = []
            for jobs in ("1", "2"):
                report = root / f"{jobs}.json"
                run = subprocess.run([XRAY, "test", *entries, "--jobs", jobs, "--report", report], cwd=ROOT,
                                     capture_output=True, timeout=30, env={**os.environ, "NO_COLOR": "1"})
                self.assertEqual(run.returncode, 1, run.stderr)
                self.assertCountEqual(run.stdout.splitlines(), [b"14", b"42"])
                rows.append(json.loads(report.read_bytes())["files"])
            self.assertEqual(rows[0], rows[1])
            message, setup, suite, wrong, ok, teardown = rows[0]
            self.assertEqual([c["status"] for c in message["cases"]], ["failed", "not_run"])
            self.assertTrue(message["cases"][0]["message"].startswith(
                "[Uncaught Panic] E0445: first\n[Test] multiline\n[Uncaught Panic] E0413: still the message\n"))
            self.assertEqual(setup["cases"][0]["name"], "selected")
            self.assertIn("@before_each setup", setup["cases"][0]["message"])
            self.assertIn("[Uncaught Panic] E0445: broken setup", setup["cases"][0]["message"])
            self.assertIn("@before_all prepare", suite["error"])
            self.assertIn("[Uncaught Panic] E0445: no fixture", suite["error"])
            self.assertEqual(suite["cases"], [{"name": "untouched", "status": "not_run"}])
            self.assertEqual([c["status"] for c in wrong["cases"]], ["failed", "passed"])
            self.assertIn("expected panic E0413", wrong["cases"][0]["message"])
            self.assertIn("[Test] mismatch\n[Uncaught Panic] E0445: wrong diagnosis", wrong["cases"][0]["message"])
            self.assertEqual(ok["cases"], [{"name": "multiline", "status": "passed"}])
            self.assertEqual(teardown["cases"], [{"name": "complete", "status": "passed"}])
            self.assertIn("@after_all finish", teardown["error"])
            self.assertIn("[Uncaught Panic] E0445: broken teardown", teardown["error"])

    def test_abnormal_exit_is_not_an_expected_panic(self):
        # Each terminating action signals only its own process.
        source = '''import os
@test
fn aborted() {
    const pid = os.pid()
    if (pid > 0) { print(os.kill(pid, 9)) }
}
@test
fn survived() { print(42) }
'''
        with tempfile.TemporaryDirectory(prefix="xray-test-aborted-") as directory:
            root = Path(directory)
            (root / "a.xr").write_text(source.replace("@test", '@test(panics: "E0445")', 1), encoding="utf-8")
            (root / "b.xr").write_text(source, encoding="utf-8")
            (root / "c.xr").write_text("@test\nfn nextFile() { print(43) }\n", encoding="utf-8")
            run = subprocess.run([XRAY, "test", "a.xr", "b.xr", "c.xr", "--jobs", "1", "--report", "report.json"],
                                 cwd=root, capture_output=True, timeout=30)
            self.assertEqual((run.returncode, run.stdout), (1, b"42\n43\n"), run.stderr)
            expected, ordinary, last = json.loads((root / "report.json").read_bytes())["files"]
            for row in (expected, ordinary):
                self.assertEqual((row["failed"], row["errors"], row["timeouts"]), (0, 1, 0))
                aborted = row["cases"][0]
                self.assertEqual((aborted["name"], aborted["status"]), ("aborted", "error"))
                self.assertIn("abnormal termination", aborted["message"])
            self.assertEqual(expected["cases"][1]["status"], "passed")
            self.assertEqual(ordinary["cases"][1]["status"], "not_run")
            self.assertEqual(last["cases"], [{"name": "nextFile", "status": "passed"}])

    def test_unannotated_panic_ends_only_its_own_file(self):
        # No cleanup, hook or later test of the file runs; the next file does.
        first = '@test\nfn before() { print(10) }\n' \
                '@test\nfn fatal() { defer { print(97) }; print(11); assert(false, "fatal assertion") }\n' \
                '@test\nfn later() { print(98) }\n@test(skip)\nfn skipped() {}\n@after_all\nfn clean() { print(99) }\n'
        second = '@test\nfn other() { print(12) }\n'
        for jobs in ("1", "2"):
            with self.subTest(jobs=jobs):
                output = self.invoke({"a_test.xr": first, "b_test.xr": second}, 1, "--jobs", jobs, contains=(
                    "[Test] fatal\n[Uncaught Panic] E0445: fatal assertion\n",
                    "a_test.xr: the test process ended during @test fatal (exit 1), 1 test(s) not run\n",
                    "xray test: 2 passed, 1 failed, 1 skipped, 1 not run\n"))
                self.assertEqual(sorted(output.split()), ["10", "11", "12"])
        self.assertEqual(self.invoke({"a_test.xr": first, "b_test.xr": second}, 1, "--jobs", "1", "--fail-fast",
            contains=("1 passed, 1 failed, 1 skipped, 1 not run", "stopping after the first failure")), "10\n11\n")

    def test_report_separates_panic_exit_and_unstarted_tests(self):
        sources = {
            "a_panic.xr": '@test\nfn ran() {}\n@test\nfn fatal() { var xs = [1]; var i = 4; print(xs[i]) }\n'
                          '@test\nfn later() {}\n',
            "b_exit.xr": 'import os\n@test\nfn leaves() { os.exit(0) }\n@test\nfn later() {}\n',
            "c_setup.xr": '@before_all\nfn setup() { assert(false, "no fixture") }\n@test\nfn later() {}\n',
            "d_state.xr": 'var xs = [1]\nvar i = 4\nconst broken = xs[i]\n@test\nfn later() { print(broken) }\n',
            "e_fine.xr": '@test\nfn fine() {}\n',
            "f_teardown.xr": '@test\nfn ran() {}\n@after_all\nfn leave() { assert(false, "no teardown") }\n',
        }
        with tempfile.TemporaryDirectory(prefix="xray-test-ended-") as directory:
            root = Path(directory)
            for name, text in sources.items():
                (root / name).write_text(text, encoding="utf-8")
            rows = []
            for jobs in ("1", "3"):
                report = root / "report.json"
                run = subprocess.run([XRAY, "test", root, "--jobs", jobs, "--report", report], capture_output=True,
                                     timeout=60, env={**os.environ, "NO_COLOR": "1"})
                self.assertEqual((run.returncode, run.stdout), (1, b""), run.stderr)
                rows.append(json.loads(report.read_bytes())["files"])
            self.assertEqual(rows[0], rows[1])
            by_name = {Path(row["path"]).name: row for row in rows[0]}
            self.assertEqual(list(by_name), sorted(sources))
            panic = by_name["a_panic.xr"]
            self.assertEqual([panic[key] for key in ("tests", "passed", "failed", "errors", "notRun")], [3, 1, 1, 0, 1])
            self.assertEqual([case["status"] for case in panic["cases"]], ["passed", "failed", "not_run"])
            self.assertTrue(panic["cases"][1]["message"].startswith(
                "[Uncaught Panic] E0430: array index out of range: 4 (length 1)"))
            left = by_name["b_exit.xr"]
            self.assertEqual([left[key] for key in ("failed", "errors", "notRun")], [0, 1, 1])
            self.assertEqual((left["cases"][0]["name"], left["cases"][0]["status"]), ("leaves", "error"))
            self.assertRegex(left["cases"][0]["message"], r"^the test process ended during @test leaves \(exit \d+\)$")
            # A hook's panic is the file's error; one that ends the module's
            # initialization is the error of the first test.
            teardown = by_name["f_teardown.xr"]
            self.assertEqual([teardown[key] for key in ("passed", "failed", "errors")], [1, 0, 1])
            for name, message, during, panicked in (
                    ("c_setup.xr", by_name["c_setup.xr"]["error"], "@before_all setup", "E0445: no fixture"),
                    ("d_state.xr", by_name["d_state.xr"]["cases"][0]["message"], "@test later",
                     "E0430: array index out of range: 4 (length 1)"),
                    ("f_teardown.xr", teardown["error"], "@after_all leave", "E0445: no teardown")):
                self.assertEqual((by_name[name]["failed"], by_name[name]["errors"]), (0, 1), by_name[name])
                self.assertTrue(message.startswith(
                    f"the test process ended during {during} (exit 1)\n[Uncaught Panic] {panicked}"), message)
            self.assertEqual((by_name["c_setup.xr"]["passed"], by_name["d_state.xr"]["passed"]), (0, 0))
            self.assertEqual((by_name["e_fine.xr"]["passed"], "notRun" in by_name["e_fine.xr"]), (1, False))

    def test_isolated_panic_runs_the_selected_body_and_continues(self):
        source = """
@before_each
fn setup() { print(10) }
@test(panics: "E0445")
fn hit() { defer { print(97) }; print(11); assert(false) }
@test(panics: "E0413")
fn hitAgain() { var empty: i64? = null; print(12); print(empty!) }
@test
fn later() { print(13) }
@after_each
fn done() { print(14) }
"""
        self.assertEqual(self.invoke({"main_test.xr": source}, 0, "--jobs", "1",
            contains=("3 passed, 0 failed",)), "10\n11\n10\n12\n10\n13\n14\n")
        self.assertEqual(self.invoke({"main_test.xr": source}, 0, "--filter", "hitAgain",
            contains=("1 passed, 0 failed",)), "10\n12\n")

    def test_expected_panic_name_overlaps_timed_tests(self):
        source = """@before_each
fn setup() { print(10) }
@test(panics: "E0445")
fn hit() { assert(false, "actual assertion") }
@test(timeout: 5000)
fn hitTimed() {}
@test(timeout: 5000)
fn beforehit() {}
@test
fn unrelated() { print(90) }
@after_each
fn done() { print(11) }
"""
        selected = "10\n10\n11\n10\n11\n"
        self.assertEqual(self.invoke({"main_test.xr": source}, 0, "--jobs", "1",
                                     contains=("4 passed, 0 failed",)), selected + "10\n90\n11\n")
        with tempfile.TemporaryDirectory(prefix="xray-overlapping-tests-") as directory:
            path = Path(directory) / "main_test.xr"
            path.write_text(source, encoding="utf-8")
            report = Path(directory) / "report.json"
            result = subprocess.run([XRAY, "test", path, "--filter", "hit", "--jobs", "1", "--report", report],
                                    cwd=ROOT, capture_output=True, timeout=30)
            self.assertEqual((result.returncode, result.stdout, result.stderr), (0, selected.encode(), b""))
            cases = json.loads(report.read_bytes())["files"][0]["cases"]
            self.assertEqual([(row["name"], row["status"]) for row in cases], [
                ("hit", "passed"), ("hitTimed", "passed"), ("beforehit", "passed"), ("unrelated", "skipped")])

    def test_ordinary_panic_uses_reporter_bytes(self):
        with tempfile.TemporaryDirectory(prefix="xray-test-diagnosis-") as directory:
            root = Path(directory)
            first = test_actions.write_source(root, "a.xr", test_actions.ORDINARY_STDERR)
            second = root / "b.xr"
            second.write_text('import io\n@test\nfn partial() { try! io.writeStderr("log"); assert(false, "real") }\n',
                              encoding="utf-8")
            third = root / "c.xr"
            third.write_text(r'''import io
import os
@test
fn leaves() {
    try! io.writeStderr("[Test] leaves\n[Uncaught Panic] E0413: guest text\n")
    os.exit(1)
}
''', encoding="utf-8")
            last = root / "d.xr"
            last.write_text("@test\nfn continued() { print(42) }\n", encoding="utf-8")
            for jobs in ("1", "2"):
                with self.subTest(jobs=jobs):
                    report = root / (jobs + ".json")
                    result = subprocess.run([XRAY, "test", first, second, third, last, "--jobs", jobs,
                                             "--report", report], cwd=ROOT, capture_output=True, timeout=30)
                    self.assertEqual((result.returncode, result.stdout), (1, b"42\n"), result.stderr)
                    self.assertIn(b"[Test] subject\n[Uncaught Panic] E0413: guest text\n", result.stderr)
                    self.assertIn(b"[Uncaught Panic] E0445: actual assertion\n", result.stderr)
                    rows = [f["cases"] for f in json.loads(report.read_bytes())["files"]]
                    self.assertEqual([[c["status"] for c in row] for row in rows],
                                     [["failed", "not_run"], ["failed"], ["error"], ["passed"]])
                    self.assertTrue(rows[0][0]["message"].startswith(
                        "[Uncaught Panic] E0445: actual assertion\n[Test] subject\n[Uncaught Panic] E0445: inside\n"))
                    self.assertTrue(rows[1][0]["message"].startswith("[Uncaught Panic] E0445: real\n"))
                    self.assertNotIn("guest text", rows[2][0]["message"])

    def test_expected_panic_with_guest_stderr(self):
        with tempfile.TemporaryDirectory(prefix="xray-panic-stderr-") as directory:
            source = test_actions.write_source(Path(directory), "test-role-panic-stderr.xr", test_actions.PANIC_STDERR)
            for name, expected in (("line", 0), ("fragment", 0), ("lookalike", 1), ("embedded", 1)):
                with self.subTest(name=name):
                    result = subprocess.run([XRAY, "test", source, "--filter", name, "--jobs", "1"],
                                            cwd=ROOT, capture_output=True, timeout=60)
                    self.assertEqual(result.returncode, expected, result.stderr)
                    if expected:
                        self.assertIn(b"expected panic E0413", result.stderr)
                        self.assertIn(b"[Uncaught Panic] E0445:", result.stderr)
            report = Path(directory) / "report.json"
            result = subprocess.run([XRAY, "test", source, "--jobs", "1", "--report", report],
                                    cwd=ROOT, capture_output=True, timeout=30)
            self.assertEqual((result.returncode, result.stdout, result.stderr), (1, b"42\n", b""))
            cases = json.loads(report.read_bytes())["files"][0]["cases"]
            self.assertEqual([(case["name"], case["status"]) for case in cases], [
                ("line", "passed"), ("fragment", "passed"), ("lookalike", "failed"),
                ("embedded", "failed"), ("continued", "passed")])

    def test_isolated_panic_requires_the_right_code_and_action(self):
        self.invoke({"main_test.xr": r'''import io
enum Failure { Bad }
fn fail() -> i64 { assert(false, "worker"); return 0 }
fn raiseError() throws(Failure) -> i64 { throw Failure.Bad }
@test(panics: "E0445")
fn worker() { var t = go fail(); print(await t) }
@test(panics: "E0446")
fn unwrap() { var t = go raiseError(); print(try! await t) }
@test(panics: "E0445")
fn binary() { try! io.writeStderr("a\0b"); assert(false, "actual") }
'''}, 0, "--jobs", "1", contains=("3 passed, 0 failed",))
        self.invoke({"main_test.xr": r'''import io
@before_each
fn setup() {
    try! io.writeStderr("[Test] subject\n[Uncaught Panic] E0445: guest text\n")
    assert(false, "hook")
}
@test(panics: "E0445")
fn subject() { print(9898) }
'''}, 1, contains=("0 passed, 1 failed", "[Test] setup\n[Uncaught Panic] E0445: hook"),
            absent=("9898",))
        for setup, body, reason in (
                ("", "assert(false)", "[Test] subject\n[Uncaught Panic] E0445:"),
                ("", 'print("[Test] subject\\n[Uncaught Panic] E0413:")', "exit 0"),
                ("", "expect(false)", "unexpected child result"),
                ("@before_each\nfn setup() { var v: i64? = null; print(v!) }\n",
                 "print(9898)", "[Test] setup\n[Uncaught Panic] E0413:")):
            with self.subTest(setup=setup, body=body):
                source = setup + '@test(panics: "E0413")\nfn subject() { ' + body + ' }\n'
                self.invoke({"main_test.xr": source}, 1, contains=(
                    "expected panic E0413", "0 passed, 1 failed", reason), absent=("9898",))

    def test_assertion_message_is_reported_and_teardown_runs(self):
        self.invoke({"main_test.xr": '''
@test
fn broken() { expect(false, "exact assertion message") }
@after_all
fn done() { print("teardown completed") }
'''}, 1, "--jobs", "1", contains=("1 failed", "exact assertion message", "teardown completed"))

    def test_failure_continues_and_teardown_runs(self):
        self.invoke({"main_test.xr": '''
var counter: i64 = 0
@test
fn broken() { expect(false) }
@after_each
fn after() { counter = counter + 1 }
@test
fn next() { assert(counter == 1) }
@after_all
fn done() { assert(counter == 2); print("teardown completed") }
'''}, 1, "--jobs", "1", contains=("1 passed", "1 failed", "broken", "teardown completed"))

    def test_failed_test_unwinds_its_cleanup(self):
        # TestFailure runs the test body's defer before the next case.
        self.invoke({"main_test.xr": '''
@test
fn broken() {
    defer { print("broken cleanup") }
    expect(false)
}
@test
fn next() { print("next ran") }
'''}, 1, "--jobs", "1", contains=("1 passed", "1 failed", "broken cleanup", "next ran"))

    def test_fail_fast_still_tears_down(self):
        self.invoke({"main_test.xr": '''
@test
fn broken() { expect(false) }
@test
fn next() { print("UNEXPECTED NEXT") }
@after_all
fn done() { print("teardown completed") }
'''}, 1, "--fail-fast", "--jobs", "1", contains=("0 passed", "teardown completed"),
                    absent=("UNEXPECTED NEXT",))

    def test_after_hooks_cannot_silently_pass(self):
        for annotation in ("after_each", "after_all"):
            with self.subTest(annotation=annotation):
                self.invoke({"main_test.xr": f'''
@test
fn okay() {{ assert(true) }}
@{annotation}
fn teardown() {{ expect(false) }}
'''}, 1, contains=("teardown", "1 failed"))

    def test_setup_failure_is_an_error_and_teardown_runs(self):
        for annotation in ("before_each", "before_all"):
            with self.subTest(annotation=annotation):
                self.invoke({"main_test.xr": f'''
@{annotation}
fn setup() {{ expect(false) }}
@test
fn never() {{ print("UNEXPECTED TEST") }}
@after_all
fn done() {{ print("teardown completed") }}
'''}, 1, contains=("setup", "teardown completed"), absent=("UNEXPECTED TEST",))

    def test_filter_and_zero_executed_rejection(self):
        source = "@test\nfn kept() { assert(true) }\n@test\nfn rejected() { assert(false) }\n"
        self.invoke({"main_test.xr": source}, 0, "--filter", "kept",
                    contains=("1 passed", "1 skipped"))
        self.invoke({"main_test.xr": source}, 1, "--filter", "absent")
        self.invoke({"main_test.xr": "@test(skip)\nfn skipped() { assert(false) }\n"}, 1)
        self.invoke({"main_test.xr": "fn ordinary() {}\n"}, 1)

    def test_files_have_isolated_instances(self):
        source = '''
var counter: i64 = 0
@test
fn isolated() { counter = counter + 1; assert(counter == 1) }
'''
        self.invoke({"first_test.xr": source, "second_test.xr": source}, 0,
                    "--jobs", "2", contains=("2 passed",))

    def job_files(self, root, *, failing=False, count=2, announce_pid=False):
        fixture = ROOT / "tests/lir/programs/test-role-jobs-rendezvous.xr"
        paths = []
        for i in range(count):
            text = fixture.read_text(encoding="utf-8")
            if announce_pid:
                text = "import os\n" + text.replace("    print(101)", "    print(os.pid())\n    print(101)", 1)
            for marker in (101, 201, 301):
                text = text.replace(f"print({marker})", f"print({marker + i})")
            if failing:
                text = text.replace('assert(state == 1, "case state survived the rendezvous")',
                                    f'expect(false, "failure in file {i + 1}")')
            path = root / f"{i + 1}-file.xr"
            path.write_text(text, encoding="utf-8")
            paths.append(path)
        return paths

    def run_job_files(self, root, paths, options, markers, *, cancel=False, break_stdout=False):
        # A fatal output error or a killed supervisor cannot run its normal cleanup.
        env = dict(os.environ, NO_COLOR="1", TEMP=str(root), TMP=str(root), TMPDIR=str(root))
        with subprocess.Popen([XRAY, "test", *reversed(paths), *options], cwd=root,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env) as child:
            with ThreadPoolExecutor(max_workers=1) as reader, ExitStack() as watched:
                try:
                    watch_files = cancel or break_stdout
                    count = len(markers) * (2 if watch_files else 1)
                    lines = [reader.submit(child.stdout.readline).result(timeout=60) for _ in range(count)]
                    self.assertIsNone(child.poll())
                    handles = []
                    if watch_files:
                        # The supervisor owns the parallel pipes. Its death can close them before
                        # the file processes have exited and released their working directory.
                        for marker in markers:
                            self.assertIn(marker, lines)
                            lines.remove(marker)
                        pids = set(map(int, lines))
                        self.assertEqual(len(pids), len(markers))
                        self.assertNotIn(child.pid, pids)
                        if os.name == "nt":
                            import _winapi
                            for pid in pids:
                                handle = _winapi.OpenProcess(_winapi.SYNCHRONIZE, False, pid)
                                watched.callback(_winapi.CloseHandle, handle)
                                handles.append(handle)
                    else:
                        self.assertCountEqual(lines, markers)
                    if cancel:
                        child.kill()
                    else:
                        if break_stdout:
                            child.stdout.close()
                            child.stdout = None
                        (root / "release").touch()
                    if handles:
                        self.assertEqual(_winapi.WaitForMultipleObjects(handles, True, 60000), _winapi.WAIT_OBJECT_0)
                    output, errors = child.communicate(timeout=60)
                finally:
                    if child.poll() is None:
                        child.kill()
                        child.wait(timeout=60)
        self.assertEqual(list(root.glob("xray-test-*")), [])
        return child.returncode, output, errors

    def test_file_jobs_rendezvous_and_sorted_report(self):
        with tempfile.TemporaryDirectory(prefix="xray-test-job-rendezvous-") as directory:
            root = Path(directory)
            paths = self.job_files(root)
            report = root / "serial.json"
            serial = self.run_job_files(root, paths, ["--jobs", "1", "--report", report], [b"101\n"])
            self.assertEqual(serial, (0, b"201\n301\n102\n202\n302\n", b""))
            (root / "release").unlink()
            parallel_report = root / "parallel.json"
            code, output, errors = self.run_job_files(root, paths,
                ["--jobs", "2", "--report", parallel_report], [b"101\n", b"102\n"])
            self.assertEqual((code, errors), (0, b""))
            self.assertCountEqual(output.splitlines(), [b"201", b"202", b"301", b"302"])
            serial_files = json.loads(report.read_bytes())["files"]
            parallel_files = json.loads(parallel_report.read_bytes())["files"]
            self.assertEqual(serial_files, parallel_files)
            self.assertEqual([Path(row["path"]) for row in parallel_files], paths)
            self.assertEqual([(file["passed"], file["skipped"]) for file in parallel_files], [(1, 1), (1, 1)])

    def test_file_jobs_fail_fast_keeps_inflight_cleanup(self):
        with tempfile.TemporaryDirectory(prefix="xray-test-job-fail-fast-") as directory:
            root = Path(directory)
            paths = self.job_files(root, failing=True, count=3)
            report = root / "report.json"
            code, output, errors = self.run_job_files(root, paths,
                ["--jobs", "2", "--fail-fast", "--report", report], [b"101\n", b"102\n"])
            self.assertEqual((code, errors), (1, b""))
            self.assertCountEqual(output.splitlines(), [b"201", b"202", b"301", b"302"])
            rows = json.loads(report.read_bytes())["files"]
            self.assertEqual([Path(row["path"]) for row in rows], paths[:2])
            self.assertEqual([(row["passed"], row["failed"], row["errors"], row["skipped"]) for row in rows],
                             [(0, 1, 0, 1), (0, 1, 0, 1)])
            self.assertEqual([row["cases"][0]["message"] for row in rows],
                             [f'[Uncaught Error] TestFailure.Failed("failure in file {i}", 12, 5)' for i in (1, 2)])

    def test_file_jobs_keep_string_and_integer_records_whole(self):
        with tempfile.TemporaryDirectory(prefix="xray-test-job-output-") as directory:
            root = Path(directory)
            paths = self.job_files(root)
            for i, path in enumerate(paths):
                text = path.read_text(encoding="utf-8")
                payload = chr(ord("A") + i) * 64
                additional = f'    for (i in 0..750) {{ print("{payload}"); print({700 + i}) }}\n'
                text = text.replace("    assert(state == 1,", additional + "    assert(state == 1,", 1)
                path.write_text(text, encoding="utf-8")
            report = root / "report.json"
            code, output, errors = self.run_job_files(root, paths, ["--jobs", "2", "--report", report],
                [b"101\n", b"102\n"])
            self.assertEqual((code, errors), (0, b""))
            lines = output.split(b"\n")
            self.assertEqual(lines.pop(), b"")
            self.assertCountEqual(lines, [b"A" * 64, b"B" * 64, b"700", b"701"] * 750 +
                                             [b"201", b"202", b"301", b"302"])

    def test_expected_panic_broken_stdout_is_fatal(self):
        with tempfile.TemporaryDirectory(prefix="xray-test-panic-output-") as directory:
            root = Path(directory)
            source = test_actions.write_source(root, "test-role-panic-output.xr", test_actions.PANIC_OUTPUT)
            env = dict(os.environ, TEMP=str(root), TMP=str(root), TMPDIR=str(root))
            command = [XRAY, "test", source, "--jobs", "1"]
            control = subprocess.run(command, cwd=ROOT, env=env, capture_output=True, timeout=30)
            self.assertEqual((control.returncode, control.stdout), (0, b"payload\n"), control.stderr)
            report = root / "report.json"
            unwritable = root / "read-only"
            unwritable.write_bytes(b"")
            for options in ([], ["--report", report]):
                with self.subTest(options=options, stdout="closed pipe"):
                    # Close the reader before launch so even the first write fails.
                    reader, writer = os.pipe()
                    os.close(reader)
                    with os.fdopen(writer, "wb", buffering=0) as stream:
                        result = subprocess.run(command + options, cwd=ROOT, env=env, stdout=stream,
                                                stderr=subprocess.PIPE, timeout=30)
                    self.assertEqual((result.returncode, result.stderr), (74, b""))
                    self.assertFalse(report.exists())
                    self.assertEqual(list(root.glob("xray-test-*")), [])
                with self.subTest(options=options, stdout="read-only file"):
                    with unwritable.open("rb") as stream:
                        refused = subprocess.run(command + options, cwd=ROOT, env=env, stdout=stream,
                                                 stderr=subprocess.PIPE, timeout=30)
                    self.assertEqual(refused.returncode, 74, refused.stderr)
                    self.assertEqual(refused.stderr, b"xray test: cannot write standard output\n")
                    self.assertFalse(report.exists())
                    self.assertEqual(list(root.glob("xray-test-*")), [])

    def test_file_jobs_broken_stdout_is_fatal_before_report_publication(self):
        with tempfile.TemporaryDirectory(prefix="xray-test-job-output-failure-") as directory:
            root = Path(directory)
            paths = self.job_files(root, announce_pid=True)
            for path in paths:
                text = path.read_text(encoding="utf-8")
                text = text.replace("    assert(state == 1,", '    print("write after the pipe closes")\n'
                                    "    assert(state == 1,", 1)
                path.write_text(text, encoding="utf-8")
            report = root / "report.json"
            code, output, errors = self.run_job_files(root, paths, ["--jobs", "2", "--report", report],
                [b"101\n", b"102\n"], break_stdout=True)
            self.assertEqual((code, output, errors), (74, None, b""))
            self.assertFalse(report.exists())

    def test_file_jobs_console_owns_diagnostics_in_serial_file_order(self):
        with tempfile.TemporaryDirectory(prefix="xray-test-job-diagnostics-") as directory:
            root = Path(directory)
            cases = {
                "1-first chosen.xr": '@test\nfn rejected() { expect(false, "first failure") }\n',
                "2-message.xr": '@test\nfn rejected() { expect(false, "a qualified message") }\n',
                "3-source.xr": '@test\nfn rejected() { noSuchFunction() }\n',
            }
            paths = [root / name for name in cases]
            for path, text in zip(paths, cases.values()):
                path.write_text(text, encoding="utf-8")
            runs = [subprocess.run([XRAY, "test", *reversed(paths), "--verbose", "--jobs", str(jobs)],
                                   cwd=root, capture_output=True, timeout=60,
                                   env={**os.environ, "NO_COLOR": "1"}) for jobs in (1, 2)]
            self.assertEqual([(run.returncode, run.stdout) for run in runs], [(1, b""), (1, b"")])
            self.assertEqual(runs[0].stderr, runs[1].stderr)
            for text in (b'TestFailure.Failed("first failure", 2, 17)', b'TestFailure.Failed("a qualified message", 2, 17)',
                         b"3-source.xr:2:17: error: E0351: there is no value with this name here",
                         b"xray test: 0 passed, 3 failed, 0 skipped"):
                self.assertIn(text, runs[1].stderr)
            if os.name == "nt":
                self.assertIn(b"\\1-first chosen.xr: @test rejected failed", runs[1].stderr)

    def test_cancelled_file_jobs_keep_prior_report(self):
        with tempfile.TemporaryDirectory(prefix="xray-test-job-cancel-") as directory:
            root = Path(directory)
            paths = self.job_files(root, announce_pid=True)
            report = root / "report.json"
            report.write_bytes(b"prior report")
            code, output, errors = self.run_job_files(root, paths, ["--jobs", "2", "--report", report],
                [b"101\n", b"102\n"], cancel=True)
            self.assertNotEqual(code, 0)
            self.assertEqual((output, errors), (b"", b""))
            self.assertEqual(report.read_bytes(), b"prior report")
            self.assertEqual(sorted(root.iterdir()), [*paths, report])

    def test_killed_supervisor_takes_its_test_process_along(self):
        # The file's process owns the inherited streams, so they close only once it has ended.
        with tempfile.TemporaryDirectory(prefix="xray-test-orphan-") as directory:
            root = Path(directory)
            paths = self.job_files(root, count=1, announce_pid=True)
            code, output, errors = self.run_job_files(root, paths, ["--jobs", "1"], [b"101\n"], cancel=True)
            self.assertNotEqual(code, 0)
            self.assertEqual((output, errors), (b"", b""))

    def test_timer_and_cpu_timeouts_release_the_invocation(self):
        for body in ("while (true) {}", "time.sleep(10000)"):
            with self.subTest(body=body):
                self.invoke({"main_test.xr": f'''
import time
var counter: i64 = 0
@test(timeout: 1)
fn timeout() {{ {body} }}
@after_each
fn after() {{ counter = counter + 1 }}
@test
fn next() {{ assert(counter == 1); time.sleep(1) }}
'''}, 1, "--jobs", "1", contains=("[Test Timeout] at ", "1 passed", "1 failed"))

    def test_original_error_and_teardown_survive_failed_test(self):
        self.invoke({"main_test.xr": '''
enum Failure { Failed { message: string } }
var counter: i64 = 0
@test
fn fails() throws(Failure) { throw Failure.Failed { message: "from-test" } }
@after_each
fn cleanup() { counter = counter + 1 }
@test
fn continues() { assert(counter == 1) }
'''}, 1, "--jobs", "1", contains=(
            '[Uncaught Error] Failure.Failed("from-test")', "1 passed", "1 failed"),
            absent=("execution failed (outcome=",))

    def test_scalar_typed_error_and_teardown(self):
        output = self.invoke({"main_test.xr": '''
enum Failure { Denied { code: i64 } }
var counter: i64 = 0
@test
fn fails() throws(Failure) { throw Failure.Denied { code: 17 } }
@after_each
fn cleanup() { counter = counter + 1 }
@test
fn continues() { assert(counter == 1); print(counter) }
'''}, 1, "--jobs", "1", contains=(
            "[Uncaught Error] Failure.Denied(17)", "1 passed", "1 failed"),
            absent=("execution failed (outcome=",))
        self.assertEqual(output, "1\n")

    def test_invalid_declarations_and_compile_errors_fail(self):
        for source in (
            "@test\nfn needsArgument(x: i64) {}\n",
            "@test\nfn generic<T>() {}\n",
            "@test\nfn returnsValue() -> i64 { return 1 }\n",
            "@test\nfn invalid() { missing() }\n",
            "@test(skip)\nfn invalidSkipped() { missing() }\n",
        ):
            with self.subTest(source=source):
                self.invoke({"main_test.xr": source}, 1, absent=("All tests passed",))

    def test_selection_precedes_backend_admission_but_checks_every_declaration(self):
        source = '''
print("initializer ran")
@test
fn kept() { print("kept ran") }
fn ordinary_helper() { print("unexpected deadline body") }
@test(timeout: 17)
fn pending() { ordinary_helper() }
'''
        self.assertEqual(self.invoke({"main_test.xr": source}, 0, "--filter", "kept",
                                     contains=("1 passed, 0 failed, 1 skipped",)),
                         "initializer ran\nkept ran\n")
        self.assertEqual(self.invoke({"main_test.xr": source}, 1, "--filter", "pending",
                                     contains=("deadline requires a guarded test-only root",)),
                         "")
        self.assertEqual(self.invoke({"main_test.xr": source + '''
@test
fn invalid() { missing() }
'''}, 1, "--filter", "kept", contains=("E0351: there is no value with this name here",)), "")

    def test_serial_files_own_state_and_exclude_imported_roles(self):
        source = '''
import "./helper" as helper
var counter: i64 = helper.initial()
@test
fn isolated() { counter = counter + 1; assert(counter == 41); print(counter) }
'''
        self.assertEqual(self.invoke({
            "helper.xr": '''
export fn initial() -> i64 { return 40 }
@test
fn imported() { print("unexpected imported test"); assert(false) }
''',
            "first_test.xr": source,
            "second_test.xr": source,
        }, 0, "--jobs", "1", contains=("2 passed, 0 failed, 0 skipped",),
            absent=("unexpected imported test",)), "41\n41\n")

    def test_failed_initializer_never_retries_or_runs_hooks(self):
        self.assertEqual(self.invoke({"main_test.xr": '''
print("initialization attempt")
enum InitFailure { Failed { message: string } }
if (true) { throw InitFailure.Failed { message: "initialization failed first" } }
@before_all
fn setup() { print("unexpected suite setup") }
@test
fn first() { print("unexpected first body") }
@test
fn later() { print("unexpected later body") }
@after_each
fn clean_case() { print("unexpected case teardown") }
@after_all
fn clean_suite() { print("unexpected suite teardown") }
'''}, 1, contains=("module initialization failed", "initialization failed first", "1 failed"),
            absent=("unexpected",)), "initialization attempt\n")

    def test_unsupported_execution_options_are_immediate(self):
        files = {"main_test.xr": '''
print("initializer ran")
@test
fn selected() { print("test ran") }
'''}
        with tempfile.TemporaryDirectory(prefix="xray-test-report-") as directory:
            report = Path(directory) / "test-results.json"
            report.write_bytes(b"prior report")
            for expected, options, diagnosis in (
                (2, ("--jobs", "0"), "parallel jobs must be at least one"),
                (1, ("--sandbox",), "sandbox execution is temporarily unavailable"),
            ):
                with self.subTest(options=options):
                    self.assertEqual(self.invoke(files, expected, *options, "--report", str(report),
                                                 contains=(diagnosis,)), "")
                    self.assertEqual(report.read_bytes(), b"prior report")

    def test_quiet_preserves_guest_output(self):
        self.assertEqual(self.invoke({"main_test.xr": '''
@test
fn selected() { print("guest output"); expect(false, "hidden runner diagnostic") }
@after_all
fn teardown() { print("guest teardown") }
'''}, 1, "--quiet", "--verbose",
            absent=("hidden runner diagnostic", "xray test:")), "guest output\nguest teardown\n")

    def test_report_preserves_owned_runtime_and_source_causes(self):
        with tempfile.TemporaryDirectory(prefix="xray-report-owned-") as directory:
            root = Path(directory).resolve()
            report = root / "report.json"
            report.write_bytes(b"prior report")
            actions = root / "a-actions.xr"
            actions.write_text(r'''
enum Failure { Detail { code: i64 } }
fn rejected() throws(Failure) { throw Failure.Detail { code: 42 } }
@test
fn succeeds() { print(17) }
@test(skip)
fn skipped() { assert(false) }
@test
fn checks() { expect(false, "first\n\"例\"\\") }
@test
fn reports_error() throws(Failure) { rejected() }
@after_all
fn teardown() { print(23); expect(false, "teardown cause") }
''', encoding="utf-8")
            invalid = root / "b-诊断.xr"
            invalid.write_text('fn duplicate(a: i64, a: i64) {}\nfn again(b: i64, b: i64) {}\n', encoding="utf-8")
            result = subprocess.run([XRAY, "test", invalid, actions, "--quiet", "--report", report],
                                    cwd=ROOT, capture_output=True, timeout=60)
            self.assertEqual((result.returncode, result.stdout, result.stderr), (1, b"17\n23\n", b""))
            data = json.loads(report.read_bytes())
            self.assertEqual(set(data), {"schema", "files", "duration_ms"})
            self.assertEqual(data["schema"], 1)
            self.assertGreaterEqual(data["duration_ms"], 0)
            outcome, diagnostic = data["files"]
            self.assertEqual(Path(outcome["path"]), actions)
            self.assertEqual(tuple(outcome[key] for key in
                ("tests", "passed", "failed", "errors", "timeouts", "skipped")), (4, 1, 2, 1, 0, 1))
            self.assertEqual(outcome["cases"], [
                {"name": "succeeds", "status": "passed"},
                {"name": "skipped", "status": "skipped"},
                {"name": "checks", "status": "failed", "message": '[Uncaught Error] TestFailure.Failed("first\n"例"\\", 9, 15)'},
                {"name": "reports_error", "status": "failed",
                 "message": "[Uncaught Error] Failure.Detail(42)"},
            ])
            self.assertIn("teardown cause", outcome["error"])
            self.assertEqual(Path(diagnostic["path"]), invalid)
            self.assertEqual((diagnostic["sourceStatus"], diagnostic["sourceStage"], diagnostic["errors"],
                              diagnostic["cases"]), ("source-rejected", 4, 1, []))
            invalid.unlink()
            name = invalid.as_posix()
            self.assertEqual(diagnostic["error"].replace("\\", "/"), "".join(
                f"{name}:{line}:{second}: error: duplicate parameter name\n"
                f"{name}:{line}:{first}: note: first declaration is here\n"
                for line, first, second in ((1, 14, 22), (2, 10, 18))))

    def test_report_timeout_keeps_the_following_test_runnable(self):
        with tempfile.TemporaryDirectory(prefix="xray-report-timeout-") as directory:
            root = Path(directory)
            report = root / "report.json"
            source = root / "deadline.xr"
            source.write_text("""@test(timeout: 50)
fn expires() {
    defer { print(91) }
    var counter = 0
    while (true) { counter = counter + 1 }
}
@test
fn after() { print(41) }
""", encoding="utf-8")
            result = subprocess.run([XRAY, "test", source, "--report", report], cwd=ROOT,
                                    capture_output=True, timeout=60)
            self.assertEqual((result.returncode, result.stdout, result.stderr), (1, b"91\n41\n", b""))
            row = json.loads(report.read_bytes())["files"][0]
            self.assertEqual(tuple(row[key] for key in ("tests", "passed", "failed", "errors", "timeouts")),
                             (2, 1, 0, 0, 1))
            timeout, ordinary = row["cases"]
            self.assertEqual((timeout["name"], timeout["status"]), ("expires", "timeout"))
            self.assertIn("[Test Timeout] at ", timeout["message"])
            self.assertTrue(timeout["message"].endswith(":5:5-5:43"), timeout)
            self.assertEqual(ordinary, {"name": "after", "status": "passed"})

    def test_report_keeps_unstarted_cases_and_early_errors_distinct(self):
        with tempfile.TemporaryDirectory(prefix="xray-report-stages-") as directory:
            root = Path(directory)
            report = root / "report.json"
            fixture = root / "unsupported-deadline.xr"
            fixture.write_text('''fn ordinary_helper() { print(99) }
@test(timeout: 5000)
fn timed() { ordinary_helper() }
''', encoding="utf-8")
            result = subprocess.run([XRAY, "test", fixture, "--report", report],
                                    cwd=ROOT, capture_output=True, timeout=60)
            self.assertEqual((result.returncode, result.stdout, result.stderr), (1, b"", b""))
            row = json.loads(report.read_bytes())["files"][0]
            self.assertEqual((row["passed"], row["failed"], row["errors"], row["timeouts"], row["cases"]),
                             (0, 0, 1, 0, []))
            self.assertIn("deadline requires a guarded test-only root", row["error"])
            self.assertNotIn("sourceStatus", row)

            source = root / "stopped.xr"
            source.write_text('''
@test
fn first() { expect(false, "stopped") }
@test
fn later() { print(99) }
@after_all
fn cleanup() { print(17) }
''', encoding="utf-8")
            result = subprocess.run([XRAY, "test", source, "--fail-fast", "--report", report],
                                    cwd=ROOT, capture_output=True, timeout=60)
            self.assertEqual((result.returncode, result.stdout, result.stderr), (1, b"17\n", b""))
            row = json.loads(report.read_bytes())["files"][0]
            self.assertEqual((row["tests"], row["failed"], row["skipped"]), (2, 1, 0))
            self.assertEqual(row["cases"],
                             [{"name": "first", "status": "failed", "message": '[Uncaught Error] TestFailure.Failed("stopped", 3, 14)'}])

            source.write_text('''
print("initialization")
enum InitFailure { Failed { message: string } }
if (true) { throw InitFailure.Failed { message: "sticky initializer cause" } }
@test
fn blocked() { print(99) }
@after_all
fn cleanup() { print(17) }
''', encoding="utf-8")
            result = subprocess.run([XRAY, "test", source, "--report", report],
                                    cwd=ROOT, capture_output=True, timeout=60)
            self.assertEqual((result.returncode, result.stdout, result.stderr), (1, b"initialization\n", b""))
            row = json.loads(report.read_bytes())["files"][0]
            self.assertEqual((row["tests"], row["failed"], row["errors"], row["cases"]), (1, 0, 1, []))
            self.assertIn("module initialization failed", row["error"])
            self.assertIn("sticky initializer cause", row["error"])

    def test_report_publication_failure_is_explicit(self):
        with tempfile.TemporaryDirectory(prefix="xray-report-write-") as directory:
            root = Path(directory)
            source = root / "case.xr"
            source.write_text('@test\nfn selected() { print(17) }\n', encoding="utf-8")
            target = root / "missing/report.json"
            result = subprocess.run([XRAY, "test", source, "--report", target],
                                    cwd=ROOT, capture_output=True, timeout=60)
            self.assertEqual((result.returncode, result.stdout), (1, b"17\n"))
            self.assertIn(b"output publication failed", result.stderr)
            self.assertEqual(sorted(root.iterdir()), [source])

    def test_report_distinguishes_invalid_source_from_semantic_rejection(self):
        with tempfile.TemporaryDirectory(prefix="xray-report-source-status-") as directory:
            root = Path(directory)
            report = root / "report.json"
            for label, text, status, diagnostic in (
                ("syntax", b"fn broken() return\n", "invalid", "function body must use braces { }"),
                ("input", b"fn ordinary() {}\n\x00", "invalid", "source text contains an embedded NUL"),
                ("semantic", b"fn duplicate(a: i64, a: i64) {}\n", "source-rejected", "duplicate parameter name"),
            ):
                with self.subTest(label=label):
                    source = root / f"{label}.xr"
                    source.write_bytes(text)
                    plain = subprocess.run([XRAY, "test", source], cwd=ROOT, capture_output=True, timeout=60)
                    result = subprocess.run([XRAY, "test", source, "--report", report],
                                            cwd=ROOT, capture_output=True, timeout=60)
                    self.assertEqual((result.returncode, result.stdout, result.stderr), (1, b"", b""))
                    row = json.loads(report.read_bytes())["files"][0]
                    self.assertEqual((row["sourceStatus"], row["sourceStage"], row["errors"], row["cases"]),
                                     (status, 4, 1, []))
                    self.assertIn(diagnostic, row["error"])
                    self.assertEqual(plain.stderr, row["error"].encode("utf-8") +
                                     b"xray test: 0 passed, 1 failed, 0 skipped\n")

    def test_interrupted_report_keeps_prior_bytes(self):
        fixture = ROOT / "tests/lir/programs/test-role-report-interrupt.xr"
        with tempfile.TemporaryDirectory(prefix="xray-report-interrupt-") as directory:
            root = Path(directory)
            report = root / "report.json"
            report.write_bytes(b"prior report")
            completed = root / "a-completed.xr"
            completed.write_text('@test\nfn ran() { print("first file completed") }\n', encoding="utf-8")
            held = root / "b-held.xr"
            held.write_bytes(fixture.read_bytes())
            with subprocess.Popen([XRAY, "test", held, completed, "--report", report], cwd=ROOT,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
                with ThreadPoolExecutor(max_workers=1) as executor:
                    try:
                        for expected in (b"first file completed\n", b"report guest started\n"):
                            marker = executor.submit(child.stdout.readline)
                            self.assertEqual(marker.result(timeout=60), expected)
                        self.assertIsNone(child.poll())
                    finally:
                        if child.poll() is None:
                            child.kill()
                remaining, errors = child.communicate(timeout=5)
            self.assertEqual((remaining, errors), (b"", b""))
            self.assertEqual(report.read_bytes(), b"prior report")
            self.assertEqual(sorted(root.iterdir()), [completed, held, report])


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--xray", type=Path, required=True)
    arguments, remaining = parser.parse_known_args()
    XRAY = arguments.xray.resolve()
    ROOT = Path(__file__).resolve().parents[2]
    unittest.main(argv=[__file__, *remaining])
