"""Unit tests for the backend-diff runner's own logic.

Covers the three things the migration contract requires: argument/env parsing,
command construction, and the ratchet decision. The command-construction test
in particular pins that the case-directory key includes .xr.expected, so a
changed oracle changes the key -- the miss that would otherwise diff a stale
binary against a new expectation and pass by accident.
"""

import contextlib
import io
import os
import sys
import tempfile
import unittest
from pathlib import Path, PureWindowsPath
from unittest import mock

from _support import bootstrap_xraytest, load_module

bootstrap_xraytest()

_RUNNER = Path(__file__).resolve().parents[2] / "diff" / "run_backend_diff.py"


rbd = load_module("rbd_under_test", _RUNNER)


class WorkerCasesTest(unittest.TestCase):
    def setUp(self):
        self.worker = load_module("worker_under_test", _RUNNER.with_name("run_worker_diff.py"))
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)

    def source(self, name, text):
        case = self.root / name
        case.parent.mkdir(parents=True, exist_ok=True)
        case.write_text(text, encoding="utf-8")
        return case

    def test_finds_new_programs_outside_coroutine_directories(self):
        self.source("ordinary.xr", '// go f()\nprint("go", "Task")')
        self.source("_support.xr", "go f()")
        paths = [self.source(f"nested/{i}.xr", text) for i, text in enumerate((
            "go f()", "go(main) f()", "await job", "select { }", "Task.yieldNow()",
            "time.sleep(1)", "rx.recv()", "tx.send(1)", "child.wait()", "parallel.map(a, f)",
            "ch.recvTimeout(5)", "ch.sendTimeout(1, 5)", "import { Plan } from parallel",
            'print("https://example.test"); go f()', 'print("${await job}")',
            'print("${name}")\ngo f()\nprint("done")', 'semaphore.acquire()', 'mutex.lock()',
            "produce(1, rows())", "merge([a, b])", "sys.Thread.spawn(f)", "time.sleepUntil(at)",
            "time.sleepMicros(5)", "import { sleep as pause } from time\npause(1)",
            "import { request as send } from http", "import os\nos.run(program)",
            "import net\nnet.accept(listener)", "yield step(n)",
        ))]
        self.assertEqual(self.worker.discover(self.root), sorted(paths))
        paths.append(self.source("new.xr", "go child()\nTask.yieldNow()"))
        self.assertEqual(self.worker.discover(self.root), sorted(paths))

    def test_only_exact_exception_paths_are_excluded(self):
        other = []
        for name in ("semantics/coro/poll_try_send_safepoint.xr", "liveness/busy_poll_progress.xr",
                     "semantics/stdlib/parallel_calls_keep_to_their_own_body.xr"):
            self.source(name, "go drain()")
            other.append(self.source("other/" + Path(name).name, "go drain()"))
        self.assertEqual(self.worker.discover(self.root), sorted(other))

    def test_two_workers_run_each_exception_and_nothing_else(self):
        names = {
            "liveness/busy_poll_progress.xr",
            "semantics/stdlib/parallel_calls_keep_to_their_own_body.xr",
            "semantics/coro/poll_try_send_safepoint.xr",
            "semantics/coro/poll_try_recv_safepoint.xr",
            "semantics/coro/scope_wait_begins_cancelled.xr",
            "semantics/coro/stored_call_failures.xr",
        }
        self.assertEqual(set(self.worker.MULTI_WORKER), names)
        cases = sorted(rbd.CASE_DIR / name for name in names)
        self.assertTrue(set(cases).isdisjoint(self.worker.discover(rbd.CASE_DIR)))
        for case in cases:
            self.assertTrue(case.is_file(), case)
            self.assertIsNotNone(rbd.read_expected_stdout(case), case)

        def inspect(argv):
            self.assertEqual(os.environ["XRAY_WORKERS"], "2")
            self.assertEqual(os.environ["XRAY_DIFF_BACKENDS"], "vm,aot")
            self.assertFalse(os.environ["XRAY_DIFF_SINGLE_CASE"])
            self.assertEqual(os.environ["XRAY_DIFF_SHARD_TOTAL"], "1")
            self.assertEqual(os.environ["XRAY_DIFF_SHARD_INDEX"], "0")
            self.assertEqual(rbd.collect_cases(os.environ["XRAY_DIFF_CASES_FILE"],
                                               os.environ["XRAY_DIFF_EXTRA_CASES_FILE"]), cases)
            return 1

        env = dict(XRAY_WORKERS="1", XRAY_DIFF_BACKENDS="vm", XRAY_DIFF_SINGLE_CASE="one.xr",
                   XRAY_DIFF_EXTRA_CASES_FILE="extra.txt", XRAY_DIFF_SHARD_TOTAL="2", XRAY_DIFF_SHARD_INDEX="1")
        with mock.patch.dict(os.environ, env), mock.patch.dict(sys.modules, run_backend_diff=rbd), \
                mock.patch.object(rbd, "main", inspect):
            self.assertEqual(self.worker.main(["xray", "--workers", "2"]), 1)

    def test_missing_multi_worker_program_or_expected_output_is_an_error(self):
        with mock.patch.dict(sys.modules, run_backend_diff=rbd), mock.patch.object(rbd, "CASE_DIR", self.root), \
                mock.patch.object(self.worker, "MULTI_WORKER", {"peer.xr": "needs a peer"}):
            with self.assertRaisesRegex(ValueError, "peer.xr"):
                self.worker.main(["xray", "--workers", "2"])
            self.source("peer.xr", "go peer()")
            with self.assertRaisesRegex(ValueError, "peer.xr"):
                self.worker.main(["xray", "--workers", "2"])

    def test_follows_local_imports_without_running_helpers(self):
        self.source("_task.xr", 'import "./_sibling" as s\ngo f()')
        self.source("_sibling.xr", 'import "./_task" as t')
        self.source("child/_indirect.xr", 'import { f } from "../_sibling"')
        self.source("_plain.xr", 'print("go")')
        self.source("ordinary.xr", 'import "./_plain" as p\n// import "./_task" as t')
        caller = self.source("nested.xr", 'import "./child/_indirect" as mod')
        self.assertEqual(self.worker.discover(self.root), [caller])

    def test_comments_are_whitespace_between_import_tokens(self):
        self.source("_task.xr", "Task.yieldNow()")
        a = self.source("a.xr", 'import /* helper */ "./_task" as t\nt.f()')
        b = self.source("b.xr", 'import { f } from // helper\n"./_task"\nf()')
        c = self.source("c.xr", 'import /* /* nested */ " */ "./_task" as t\nt.f()')
        self.source("ordinary.xr", 'print("/*")\n/* /* nested */ import "./_task" as t */')
        self.assertEqual(self.worker.discover(self.root), [a, b, c])

    def test_local_import_uses_index_only_when_the_file_is_absent(self):
        index = self.source("_task/index.xr", "fn f() { Task.yieldNow() }")
        caller = self.source("caller.xr", 'import "./_task" as t\nt.f()')
        self.assertEqual(self.worker.discover(self.root), sorted([index, caller]))
        self.source("_task.xr", "fn f() {}")
        self.assertEqual(self.worker.discover(self.root), [index])

    def test_lane_uses_the_entire_manifest_and_both_backends(self):
        paths = [self.source(f"job{i}.xr", "go f()") for i in range(2)]
        env = dict(XRAY_WORKERS="4", XRAY_DIFF_BACKENDS="vm", XRAY_DIFF_SINGLE_CASE="one.xr",
                   XRAY_DIFF_EXTRA_CASES_FILE="extra.txt", XRAY_DIFF_SHARD_TOTAL="2", XRAY_DIFF_SHARD_INDEX="1")

        def inspect(argv):
            self.assertEqual(os.environ["XRAY_WORKERS"], "1")
            self.assertEqual(os.environ["XRAY_DIFF_BACKENDS"], "vm,aot")
            self.assertFalse(os.environ.get("XRAY_DIFF_SINGLE_CASE"))
            self.assertEqual(os.environ.get("XRAY_DIFF_SHARD_TOTAL", "1"), "1")
            self.assertEqual(os.environ.get("XRAY_DIFF_SHARD_INDEX", "0"), "0")
            self.assertEqual(rbd.collect_cases(os.environ["XRAY_DIFF_CASES_FILE"],
                                               os.environ["XRAY_DIFF_EXTRA_CASES_FILE"]), paths)
            return 1

        with mock.patch.dict(os.environ, env), mock.patch.dict(sys.modules, run_backend_diff=rbd), \
                mock.patch.object(rbd, "CASE_DIR", self.root), mock.patch.object(rbd, "main", inspect), \
                mock.patch.object(self.worker, "MULTI_WORKER", {}):
            self.assertEqual(self.worker.main(["xray", "--workers", "1"]), 1)

    def test_vm_only_policy_cannot_replace_a_comparison(self):
        self.source("job.xr", "go f()")
        self.source("job.xr.backends.json", '{"backends":["vm"],"aot_reject":"not supported"}')
        with mock.patch.dict(os.environ), mock.patch.dict(sys.modules, run_backend_diff=rbd), \
                mock.patch.object(rbd, "CASE_DIR", self.root), mock.patch.object(rbd, "main", return_value=0), \
                mock.patch.object(self.worker, "MULTI_WORKER", {}), self.assertRaisesRegex(ValueError, "job.xr"):
            self.worker.main(["xray", "--workers", "1"])

    def test_regression_programs_are_in_the_lane(self):
        cases = {case.relative_to(rbd.CASE_DIR).as_posix()
                 for case in self.worker.discover(rbd.CASE_DIR)}
        self.assertIn("semantics/coro/scope_error_before_cancellation.xr", cases)
        self.assertIn("semantics/stdlib/condvar_cancelled_wait.xr", cases)
        self.assertIn("liveness/busy_poll_progress_single_worker.xr", cases)


class PathIdentityTest(unittest.TestCase):
    def test_windows_path_uses_manifest_separator(self):
        self.assertEqual(
            rbd.canonical_path_text(
                PureWindowsPath("tests", "diff", "cases", "nested", "case.xr")
            ),
            "tests/diff/cases/nested/case.xr",
        )

    def test_repository_relative_case_name_is_manifest_canonical(self):
        case = rbd.PROJECT_DIR / "tests" / "diff" / "cases" / "case.xr"
        self.assertEqual(rbd.rel_path(case), "tests/diff/cases/case.xr")


class JobConfigTest(unittest.TestCase):
    def test_explicit_job_count_is_not_auto(self):
        jobs, auto = rbd.configure_jobs("4")
        self.assertEqual(jobs, 4)
        self.assertFalse(auto)

    def test_auto_is_capped_and_flagged(self):
        jobs, auto = rbd.configure_jobs("auto")
        self.assertTrue(auto)
        self.assertLessEqual(jobs, 16)
        self.assertGreaterEqual(jobs, 1)

    def test_garbage_falls_back_to_serial(self):
        jobs, auto = rbd.configure_jobs("not-a-number")
        self.assertEqual(jobs, 1)

    def test_auto_jobs_honor_cold_and_hot_caps(self):
        env = {
            "XRAY_DIFF_COLD_MAX_AUTO_JOBS": "4",
            "XRAY_DIFF_HOT_MAX_AUTO_JOBS": "8",
        }
        with mock.patch.dict(os.environ, env, clear=True):
            self.assertEqual(rbd.cap_auto_jobs_for_cache_state(16, True, "cold"), 4)
            self.assertEqual(rbd.cap_auto_jobs_for_cache_state(16, True, "hot"), 8)

    def test_explicit_jobs_ignore_cache_state_caps(self):
        with mock.patch.dict(
            os.environ, {"XRAY_DIFF_COLD_MAX_AUTO_JOBS": "4"}, clear=True
        ):
            self.assertEqual(rbd.cap_auto_jobs_for_cache_state(12, False, "cold"), 12)


class ShardValidationTest(unittest.TestCase):
    def test_valid_shard(self):
        self.assertEqual(rbd.validate_shard("4", "2"), (4, 2))

    def test_index_past_total_rejected(self):
        with self.assertRaises(ValueError):
            rbd.validate_shard("4", "4")

    def test_non_numeric_rejected(self):
        with self.assertRaises(ValueError):
            rbd.validate_shard("x", "0")


class CaseKeyTest(unittest.TestCase):
    def setUp(self):
        import tempfile

        self.tmp = tempfile.mkdtemp(prefix="xt_bd.")
        self.dir = Path(self.tmp)

    def tearDown(self):
        import shutil

        shutil.rmtree(self.tmp, ignore_errors=True)

    def _case_dir_key(self):
        from xraytest import cache

        return cache.dir_key(self.dir, rbd.CASE_DIR_GLOBS)

    def test_expected_oracle_is_part_of_the_key(self):
        # The load-bearing invariant: change .xr.expected, the key must change,
        # or a cached binary would be diffed against a new oracle and pass.
        (self.dir / "c.xr").write_text("print(1)\n", encoding="utf-8")
        (self.dir / "c.xr.expected").write_text("1\n", encoding="utf-8")
        before = self._case_dir_key()
        (self.dir / "c.xr.expected").write_text("2\n", encoding="utf-8")
        after = self._case_dir_key()
        self.assertNotEqual(before, after)

    def test_args_sidecar_is_part_of_the_key(self):
        (self.dir / "c.xr").write_text("print(1)\n", encoding="utf-8")
        (self.dir / "c.args").write_text("--foo\n", encoding="utf-8")
        before = self._case_dir_key()
        (self.dir / "c.args").write_text("--bar\n", encoding="utf-8")
        self.assertNotEqual(before, self._case_dir_key())

    def test_cache_name_is_bounded_and_readable(self):
        name = rbd.case_cache_name("some/dir/a_very_long_case_name_that_exceeds.xr", "key")
        self.assertLessEqual(len(name), 32 + 1 + 24)
        self.assertTrue(name.startswith("a_very_long_case_name"))


class SidecarTest(unittest.TestCase):
    def setUp(self):
        import tempfile

        self.tmp = tempfile.mkdtemp(prefix="xt_bd_sc.")
        self.dir = Path(self.tmp)
        self.case = self.dir / "c.xr"
        self.case.write_text(
            "// anchor: my-anchor\n// diff-backends: vm\n// diff-aot-reject: historical\nprint(1)\n",
            encoding="utf-8",
        )

    def tearDown(self):
        import shutil

        shutil.rmtree(self.tmp, ignore_errors=True)

    def test_reads_anchor_directive(self):
        self.assertEqual(rbd.read_first_directive(self.case, "// anchor: ", 1), "my-anchor")

    def test_frozen_comments_do_not_set_backend_policy(self):
        policy = rbd.backend_cases.read_policy(self.case)
        self.assertEqual(policy.backends, ())
        self.assertEqual(policy.aot_reject, "")

    def test_backend_sidecar_controls_comparison_and_rejection(self):
        sidecar = self.case.with_suffix(".xr.backends.json")
        sidecar.write_text('{"backends": ["vm"], "aot_reject": "current diagnostic"}', encoding="utf-8")
        policy = rbd.backend_cases.read_policy(self.case)
        self.assertEqual(policy.backends, ("vm",))
        self.assertEqual(policy.aot_reject, "current diagnostic")

    def test_backend_sidecar_rejects_an_inconsistent_contract(self):
        sidecar = self.case.with_suffix(".xr.backends.json")
        sidecar.write_text('{"backends": ["vm", "aot"], "aot_reject": "invalid"}', encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "requires a VM-only policy"):
            rbd.backend_cases.read_policy(self.case)

    def test_posix_case_is_skipped_on_windows_only(self):
        sidecar = self.case.with_suffix(".xr.backends.json")
        sidecar.write_text('{"posix": 1}', encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "posix must be true or false"):
            rbd.backend_cases.read_policy(self.case)
        sidecar.write_text('{"posix": true}', encoding="utf-8")
        self.assertEqual(rbd.backend_cases.read_policy(self.case), rbd.backend_cases.BackendPolicy(posix=True))
        config = mock.Mock(backends=[], required_cases=())
        for windows, status in ((True, "needs POSIX"), (False, "need >=2 backends")):
            with mock.patch.object(rbd.platform, "IS_WINDOWS", windows):
                result = rbd.run_case(config, 1, self.case)
            self.assertEqual(result.status, "skip")
            self.assertIn(status, result.output)

    def test_args_first_line_split(self):
        (self.dir / "c.args").write_text("--a --b c\n", encoding="utf-8")
        self.assertEqual(rbd.read_args(self.case), ["--a", "--b", "c"])

    def test_missing_stdin_is_empty_bytes(self):
        self.assertEqual(rbd.read_stdin(self.case), b"")

    def test_expected_sidecar_read_as_bytes(self):
        Path(str(self.case) + ".expected").write_bytes(b"out\n")
        self.assertEqual(rbd.read_expected_stdout(self.case), b"out\n")

    def test_invalid_utf8_build_log_is_safe_for_windows_console(self):
        text = rbd.decode_build_log(b"diagnostic: \xff\n")
        self.assertEqual(text, "diagnostic: \\xff\n")
        text.encode("gbk", "strict")

    def test_unavailable_console_code_point_is_escaped(self):
        self.assertEqual(
            rbd.console_safe_text("diagnostic: \ufde8", "gbk"),
            "diagnostic: \\ufde8",
        )


class RunnerCommandTest(unittest.TestCase):
    """The runner invokes the product CLI, not a private option set.

    The commands below are the whole contract with the CLI. If either grows an
    option the product does not accept, the full lane refuses every case and
    still exits green; `tests/diff/check_diff_cli_contract.py` is the end-to-end
    guard, and these assertions state the same intent at unit level.
    """

    def _config(self, root: Path) -> rbd.RunnerConfig:
        return rbd.RunnerConfig(
            xray=Path(sys.executable),
            backends=["vm", "aot"],
            jobs=1,
            aot_bin_cache=root / "binaries",
            diff_stderr=False,
            case_timeout=30,
        )

    def _compare(self, vm=0, native=0, build=0, timeout=(), reject=False):
        with tempfile.TemporaryDirectory(prefix="xt_diff_outcome.") as tmp:
            root = Path(tmp)
            case = root / "case.xr"
            case.write_bytes(b"// synthetic\n")
            if reject:
                case.with_suffix(".xr.backends.json").write_bytes(
                    b'{"backends": ["vm"], "aot_reject": "diagnostic"}'
                )

            def fake_run(argv, **kwargs):
                if "build" in argv:
                    if not build and "build" not in timeout:
                        Path(argv[argv.index("-o") + 1]).write_bytes(b"binary")
                    return rbd.proc.ProcResult(tuple(argv), build, b"", b"diagnostic", "build" in timeout)
                form = "vm" if "run" in argv else "aot"
                code = vm if form == "vm" else native
                return rbd.proc.ProcResult(tuple(argv), code, b"", b"", form in timeout)

            with mock.patch.object(rbd.proc, "run", side_effect=fake_run):
                return rbd.run_case(self._config(root), 0, case)

    def test_exit_codes_are_program_data(self):
        for vm, native, expected in ((200, 200, "pass"), (200, 0, "fail"),
                                     (0, 200, "fail"), (124, 124, "pass")):
            with self.subTest(vm=vm, native=native):
                result = self._compare(vm, native)
                self.assertEqual(result.status, expected)
                self.assertEqual(result.refusal_build_logs, {})

    def test_timeout_is_never_a_program_exit_or_refusal(self):
        for timeout in (("vm", "aot"), ("vm",), ("aot",), ("build",)):
            with self.subTest(timeout=timeout):
                result = self._compare(124, 124, timeout=timeout)
                self.assertEqual(result.status, "error")
                self.assertIn("timed out", result.output)
                self.assertEqual(result.refusal_build_logs, {})

    def test_completed_build_failure_preserves_evidence(self):
        result = self._compare(build=1)
        self.assertEqual(result.status, "refused")
        self.assertEqual(result.refusal_build_logs, {"aot": b"diagnostic"})

    def test_cache_lock_failure_is_not_a_build_refusal(self):
        with mock.patch.object(rbd.cache.DirLock, "acquire", return_value=False):
            self.assertEqual(self._compare().status, "error")

    def test_rejection_contract_requires_completed_processes(self):
        self.assertEqual(self._compare(build=1, reject=True).status, "pass")
        for side in ("vm", "build"):
            with self.subTest(side=side):
                result = self._compare(build=1, timeout=(side,), reject=True)
                self.assertEqual(result.status, "error")

    def test_incomplete_measurement_cannot_clear_or_use_a_baseline(self):
        with tempfile.TemporaryDirectory(prefix="xt_diff_ratchet.") as tmp:
            root = Path(tmp)
            case = root / "case.xr"
            case.write_bytes(b"// synthetic\n")
            env = {"XRAY_DIFF_JOBS": "1", "XRAY_DIFF_BASELINE": str(root / "known.txt")}
            timeout = rbd.proc.ProcResult((), 1, b"", b"", True)
            entry = (rbd.rel_path(case) + "\n").encode()
            with mock.patch.dict(os.environ, env, clear=True), \
                    mock.patch.object(rbd, "collect_cases", return_value=[case]), \
                    mock.patch.object(rbd.proc, "run", return_value=timeout), \
                    mock.patch.object(rbd, "diff_stable_cache_dir", return_value=root):
                for baseline in ("known.txt", "known_not_comparable.txt", ""):
                    with self.subTest(baseline=baseline), contextlib.redirect_stdout(io.StringIO()) as log:
                        for name in ("known.txt", "known_not_comparable.txt"):
                            (root / name).write_bytes(entry if name == baseline else b"")
                        self.assertEqual(rbd.main(["runner", sys.executable]), 1)
                        self.assertNotIn("delete these entries", log.getvalue())
                        self.assertIn("ERROR (vm:", log.getvalue())

    def test_vm_command_is_the_checked_run(self):
        with tempfile.TemporaryDirectory(prefix="xt_backend_diff_command_vm.") as tmp:
            root = Path(tmp)
            case = root / "case.xr"
            case.write_text("print(1)\n", encoding="utf-8")
            result = rbd.proc.ProcResult((), 0, b"1\n", b"", False)
            with mock.patch.object(rbd.proc, "run", return_value=result) as run:
                backend = rbd.run_backend(self._config(root), "vm", case, [], b"")

        self.assertEqual(backend.rc, 0)
        self.assertEqual(
            run.call_args.args[0],
            [Path(sys.executable), "run", "--overflow-checks=panic", case],
        )

    def test_a_case_about_wrapping_runs_without_overflow_checks(self):
        with tempfile.TemporaryDirectory(prefix="xt_backend_diff_command_wrap.") as tmp:
            root = Path(tmp)
            case = root / "case.xr"
            case.write_text("print(1)\n// overflow-checks: off\n", encoding="utf-8")
            result = rbd.proc.ProcResult((), 0, b"1\n", b"", False)
            with mock.patch.object(rbd.proc, "run", return_value=result) as run:
                rbd.run_backend(self._config(root), "vm", case, [], b"")

        self.assertEqual(
            run.call_args.args[0],
            [Path(sys.executable), "run", "--overflow-checks=off", case],
        )

    def test_vm_command_passes_program_arguments_after_the_case(self):
        with tempfile.TemporaryDirectory(prefix="xt_backend_diff_command_args.") as tmp:
            root = Path(tmp)
            case = root / "case.xr"
            case.write_text("print(1)\n", encoding="utf-8")
            result = rbd.proc.ProcResult((), 0, b"1\n", b"", False)
            with mock.patch.object(rbd.proc, "run", return_value=result) as run:
                rbd.run_backend(self._config(root), "vm", case, ["a", "b"], b"")

        self.assertEqual(
            run.call_args.args[0],
            [Path(sys.executable), "run", "--overflow-checks=panic", case, "a", "b"],
        )

    def test_aot_build_command_is_the_checked_build(self):
        with tempfile.TemporaryDirectory(prefix="xt_backend_diff_command_aot.") as tmp:
            root = Path(tmp)
            case = root / "case.xr"
            case.write_text("print(1)\n", encoding="utf-8")
            calls = []

            def fake_run(argv, **kwargs):
                calls.append((list(argv), kwargs))
                output = Path(argv[argv.index("-o") + 1])
                output.write_bytes(b"binary")
                return rbd.proc.ProcResult(tuple(argv), 0, b"", b"", False)

            config = self._config(root)
            with mock.patch.object(rbd.proc, "run", side_effect=fake_run):
                binary, _ = rbd.build_case_binary(config, "aot", case, "case.xr", "case-key")

        self.assertIsNotNone(binary)
        self.assertEqual(
            calls[0][0],
            [
                Path(sys.executable),
                "build",
                "--native",
                "--overflow-checks=panic",
                case,
                "-o",
                calls[0][0][-1],
            ],
        )


class RatchetWiringTest(unittest.TestCase):
    """The runner delegates to xraytest.ratchet; verify the wiring, including
    the partial-run suppression of the now-passing check."""

    def test_new_failure_flagged(self):
        from xraytest import ratchet

        v = ratchet.evaluate(failed={"x.xr"}, baseline=set())
        self.assertEqual(v.new_failures, ["x.xr"])
        self.assertFalse(v.ok)

    def test_partial_run_never_reports_now_passing(self):
        # Mirrors main()'s partial-run call: unseen baseline entries are fed as
        # skipped, so none can be declared fixed.
        from xraytest import ratchet

        baseline = {"a.xr", "b.xr", "c.xr"}
        failed = {"a.xr"}
        v = ratchet.evaluate(failed=failed, baseline=baseline, skipped=baseline - failed)
        self.assertEqual(v.now_passing, [])
        self.assertTrue(v.ok)


class EntryIdentityTest(unittest.TestCase):
    def test_missing_xray_binary_fails_closed(self):
        with tempfile.TemporaryDirectory(prefix="xt_backend_diff.") as tmp:
            missing = Path(tmp) / "missing-xray"
            output = io.StringIO()

            with mock.patch.dict(os.environ, {}, clear=True):
                with contextlib.redirect_stdout(output):
                    status = rbd.main(["run_backend_diff.py", str(missing)])

            self.assertEqual(status, 1)
            self.assertIn("FAIL: xray binary not executable", output.getvalue())
            self.assertIn("0 passed, 1 failed, 0 skipped", output.getvalue())

    def test_missing_case_directory_fails_closed(self):
        with tempfile.TemporaryDirectory(prefix="xt_backend_diff.") as tmp:
            missing_cases = Path(tmp) / "missing-cases"
            output = io.StringIO()

            with mock.patch.object(rbd, "CASE_DIR", missing_cases):
                with mock.patch.dict(os.environ, {}, clear=True):
                    with contextlib.redirect_stdout(output):
                        status = rbd.main(["run_backend_diff.py", sys.executable])

            self.assertEqual(status, 1)
            self.assertIn(
                "governed backend-diff case directory is missing",
                output.getvalue(),
            )

    def test_zero_runnable_cases_fail_closed(self):
        with tempfile.TemporaryDirectory(prefix="xt_backend_diff.") as tmp:
            output = io.StringIO()

            with mock.patch.object(rbd, "CASE_DIR", Path(tmp)):
                with mock.patch.object(rbd, "collect_cases", return_value=[]):
                    with mock.patch.dict(os.environ, {}, clear=True):
                        with contextlib.redirect_stdout(output):
                            status = rbd.main(
                                ["run_backend_diff.py", sys.executable]
                            )

            self.assertEqual(status, 1)
            self.assertIn(
                "backend-diff discovered no runnable cases",
                output.getvalue(),
            )


if __name__ == "__main__":
    unittest.main()
