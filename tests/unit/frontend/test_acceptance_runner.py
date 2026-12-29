"""Exercise the acceptance runner without depending on a working native compiler."""
from __future__ import annotations

import copy
import hashlib
import io
import json
from pathlib import Path, PurePosixPath, PureWindowsPath
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "scripts"))
import acceptance_runner as runner
import acceptance_usage as usage


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


class Acceptance(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        (self.root / "stdlib").mkdir()
        self.compiler = self.root / "compiler"
        self.compiler.touch()
        self.source = self.root / "one.xr"
        self.source.write_bytes(b'print(1)\n')
        self.row = dict(id="one.xr", path="one.xr", text=None, group="source", test=False,
                        sha256=digest(self.source.read_bytes()), args=[], stdin=None, stdin_sha256=digest(b""))
        self.results = {}
        self.invoked = []
        self.inputs = {}
        self.emit = True
        self.entry = {"path": str(self.source), "cases": [{"name": "real", "status": "passed"}]}

    def launch(self, argv, *, cwd, env, timeout, stdin, stdout, stderr):
        stage = argv[1] if Path(argv[0]) == self.compiler else "native"
        self.assertLessEqual(timeout, 30)
        self.assertTrue(cwd.is_relative_to(self.root) and cwd != self.root)
        self.assertEqual(Path(env["TMP"]), cwd / "tmp")
        self.assertEqual(Path(env["XRAY_STDLIB_PATH"]), self.root / "stdlib")
        (cwd / "same-name").touch(exist_ok=False)
        self.invoked.append(stage)
        self.inputs[stage] = (cwd, argv, stdin.read())
        if stage == "test":
            self.assertIn("--report", argv)
            Path(argv[-1]).write_text(json.dumps({"schema": 1, "files": [self.entry]}), encoding="utf-8")
        status, out, err = self.results.get(stage, (0, b"", b""))
        if isinstance(status, Exception):
            raise status
        if stage == "build" and not status and self.emit:
            self.assertEqual(argv[-2], "-o")
            Path(argv[-1]).touch(exist_ok=False)
        stdout.write(out)
        stderr.write(err)
        return status

    def measure(self, rows=None, **kwargs):
        with patch.object(runner, "run_child", side_effect=self.launch):
            return runner.run_programs(self.root, rows or [self.row], self.compiler, scratch=self.root, **kwargs)

    def test_matching_input_and_cwd_with_distinct_stages(self):
        data = b"a\0b\n"
        (self.root / "one.stdin").write_bytes(data)
        self.row.update(stdin="one.stdin", stdin_sha256=digest(data), args=["a b", "-c"])
        self.results["build"] = (0, b"compiler messages", b"")
        self.results["run"] = self.results["native"] = (0, b"\xff\n", b"no newline")
        rows = self.measure()
        self.assertEqual(self.invoked, ["check", "run", "build", "native"])
        self.assertEqual(self.inputs["run"][1][3:], ["a b", "-c"])
        self.assertEqual(self.inputs["native"][1][1:], ["a b", "-c"])
        self.assertEqual(self.inputs["native"][1][0], self.inputs["build"][1][-1])
        self.assertEqual(self.inputs["run"][0], self.inputs["native"][0])
        self.assertEqual(self.inputs["run"][2], self.inputs["native"][2])
        self.assertEqual(self.inputs["run"][2], data)
        self.assertEqual(rows[0]["native"]["stdout_sha256"], digest(b"\xff\n"))
        self.assertEqual(runner.summarize(rows)["equal"], 1)
        self.assertEqual(runner.compare(rows, rows), [])

    def test_failure_and_missing_binary_never_count_as_a_run(self):
        self.results["run"] = (subprocess.TimeoutExpired("vm", 2), b"", b"")
        self.emit = False
        row, = self.measure()
        self.assertEqual(row["vm"]["status"], "timeout")
        self.assertEqual(row["build"]["status"], "host_error")
        self.assertEqual(row["native"]["status"], "not_run")
        self.assertEqual(self.invoked, ["check", "run", "build"])
        self.assertEqual(runner.summarize([row])["equal"], 0)
        self.results["build"] = (1, b"", b"host compiler discovery failed (status=3)")
        self.assertEqual(self.measure()[0]["build"]["status"], "host_error")

    def test_imported_diagnostic_keeps_the_same_location_on_both_hosts(self):
        detail = r":6:9: error: E0353: do not replace a\b in this message"
        key = "tests/entry.xr"
        for root in (PureWindowsPath("D:/work tree"), PurePosixPath("/work tree")):
            source = root / key
            dependency = root / "tests" / "lib" / "name.xr"
            self.assertEqual(runner._first(f"{dependency}{detail}\nother", source, root, key),
                             "tests/lib/name.xr" + detail)
            self.assertEqual(runner._first(f"{source}{detail}", source, root, "sample.xr"),
                             "sample.xr" + detail)
        outside = r"D:\other\tests\lib\name.xr"
        root = PureWindowsPath("D:/work tree")
        self.assertEqual(runner._first(outside + detail, root / key, root, key), outside + detail)

    def test_shared_refusal_checks_complete_diagnostic(self):
        message = f"{self.source}:1:8: error: E0331: invalid value\nmore\n".encode()
        self.results = {k: (1, b"", message) for k in ("check", "run", "build")}
        baseline = self.measure()
        self.assertEqual(runner.summarize(baseline)["rejected"], 1)
        self.assertEqual(baseline[0]["check"]["first_diagnostic"], "one.xr:1:8: error: E0331: invalid value")
        self.results["run"] = (1, b"", message.replace(b"invalid", b"unknown"))
        new = self.measure()
        self.assertEqual(runner.summarize(new)["rejected"], 0)
        self.assertTrue(any("diagnostic" in msg for msg in runner.compare(baseline, new)))

    def test_lowering_diagnostic_starting_with_error_is_not_a_frontend_refusal(self):
        for stage in ("vm", "build"):
            prefix = "one.xr:2:4: "
            note = "error enum field other than a scalar or String is not supported by LIR lowering yet"
            self.assertEqual(runner._classify(stage, 1, prefix + note), "failure")
            for message in ("error: invalid expression", "error[E0331]: invalid expression"):
                self.assertEqual(runner._classify(stage, 1, prefix + message), "rejected")

    def test_exception_needs_an_independent_oracle(self):
        panic = b"[Uncaught Panic] E0420: division by zero\n"
        self.results["run"] = self.results["native"] = (1, b"", panic)
        rows = self.measure()
        self.assertEqual(runner.summarize(rows)["nonzero"], 1)
        self.assertEqual(runner.summarize(rows)["equal"], 0)
        self.row["oracle"] = dict(exit=1, stdout_sha256=digest(b""), stderr_sha256=digest(panic))
        expected = self.measure()
        self.assertEqual(runner.summarize(expected)["equal"], 1)
        self.assertEqual(expected[0]["vm"]["status"], "expected_exception")
        self.results["native"] = (1, b"", panic + b"unexpected")
        self.assertTrue(runner.compare(expected, self.measure()))

    def test_sanitizer_report_is_not_success_even_if_the_process_recovered(self):
        message = b"before\nsource.c:3:12: runtime error: null pointer passed to argument 1\n"
        self.results["run"] = self.results["native"] = (0, b"", message)
        rows = self.measure()
        self.assertEqual(rows[0]["vm"]["status"], "sanitizer")
        self.assertEqual(rows[0]["native"]["status"], "sanitizer")
        self.assertEqual(runner.summarize(rows)["equal"], 0)

    def test_no_replacement_or_compensation(self):
        second = dict(self.row, id="readme", path=None, text="print(1)\n")
        baseline = self.measure([second, self.row])
        self.assertEqual([r["id"] for r in baseline], ["one.xr", "readme"])
        self.assertTrue(runner.compare(baseline, baseline[1:]))
        changed = copy.deepcopy(baseline)
        changed[0]["sha256"] = digest(b"replacement")
        self.assertTrue(runner.compare(baseline, changed))
        changed = copy.deepcopy(baseline)
        changed[0]["native"]["stdout_sha256"] = digest(b"changed")
        self.assertTrue(runner.compare(baseline, changed))
        with self.assertRaises(ValueError):
            runner.compare(baseline, baseline * 2)

    def test_per_file_report_and_case_loss(self):
        self.row.update(group="regression", test=True)
        rows = self.measure()
        self.assertEqual(runner.regression_report(rows), {"schema": 1, "files": [self.entry]})
        self.assertEqual(self.invoked[-1], "test")
        self.entry["cases"] = []
        self.assertTrue(runner.compare(rows, self.measure()))
        self.entry["path"] = str(self.root / "wrong.xr")
        with self.assertRaises(ValueError):
            runner.regression_report(self.measure())

    def test_standalone_gate_uses_the_same_test_stage_for_a_file_with_no_tests(self):
        self.row.update(group="regression", test=False)
        self.entry.update(tests=0, cases=[])
        self.results["test"] = (1, b"", b"")
        full = self.measure()
        self.invoked.clear()
        with patch.object(runner, "run_child", side_effect=self.launch), \
                patch.object(tempfile, "tempdir", str(self.root)):
            focused = runner.run_regression_tests(self.root, [self.row], self.compiler)
        self.assertEqual(self.invoked, ["test"])
        self.assertEqual(focused[0]["test"]["exit_code"], 1)
        self.assertEqual(runner.regression_report(full), runner.regression_report(focused))

    def test_integrity_and_resource_bounds(self):
        with self.assertRaises(ValueError):
            self.measure(jobs=1000)
        with self.assertRaises(ValueError):
            self.measure(timeout=31)
        with self.assertRaises(RuntimeError):
            self.measure([dict(self.row, path="../outside.xr")])
        with self.assertRaises(RuntimeError):
            self.measure([dict(self.row, sha256=digest(b"changed"))])
        self.assertFalse(self.invoked)

    def test_only_the_vm_run_of_a_listed_program_gets_more_time(self):
        limits = {}

        def launch(argv, *, timeout, **kwargs):
            status = self.launch(argv, timeout=min(timeout, 30), **kwargs)
            limits[self.invoked[-1]] = timeout
            return status

        for listed, seconds in (({}, 30), ({"other.xr": 90}, 30), ({"one.xr": 90}, 90)):
            with self.subTest(listed=listed), patch.object(runner, "run_child", side_effect=launch), \
                    patch.object(runner.semantics.timing, "VM_SECONDS", listed):
                runner.run_programs(self.root, [self.row], self.compiler, scratch=self.root)
                self.assertEqual(limits, dict(check=30, run=seconds, build=30, native=30))

    def test_serial_timeout_has_separate_usage_and_unchanged_streams(self):
        self.results["run"] = (subprocess.TimeoutExpired("run", 30), b"", b"")
        samples = [dict(usage_usec=100 + 91 * i, nr_periods=9 + 3 * i, nr_throttled=4 + 2 * i,
                        throttled_usec=77 + 61 * i, child_user_us=29 * i, child_system_us=8 * i)
                   for i in range(8)]
        log = io.StringIO()
        with patch.object(usage, "start", side_effect=samples[::2]) as start, \
                patch.object(usage, "snapshot", side_effect=samples[1::2]), patch.object(sys, "stderr", log):
            result, = self.measure(jobs=1)
        self.assertEqual([call.args for call in start.call_args_list], [(1,)] * 4)
        self.assertEqual(result["vm"]["status"], "timeout")
        self.assertEqual(result["vm"]["stderr_sha256"], digest(b""))
        self.assertNotIn("usage_usec", result["vm"])
        rows = [json.loads(line.removeprefix("XRAY_USAGE ")) for line in log.getvalue().splitlines()]
        row, = [row for row in rows if row["stage"] == "vm"]
        self.assertAlmostEqual(row.pop("wall_ns") / 1e9, result["vm"]["seconds"])
        self.assertEqual(row, dict(key="one.xr", stage="vm", status="timeout", child_user_us=29,
                                   child_system_us=8, usage_usec=91, nr_periods=3, nr_throttled=2,
                                   throttled_usec=61))

    def test_cpu_deltas_require_serial_execution_and_monotonic_counters(self):
        with patch.object(usage, "snapshot", return_value={"usage_usec": 2}) as read:
            self.assertIsNone(usage.start(2))
            self.assertIsNone(usage.interval(None))
            read.assert_not_called()
            with self.assertRaisesRegex(ValueError, "decreased"):
                usage.interval({"usage_usec": 3})

    def test_effective_container_limits_and_cpu_counters(self):
        stat = self.root / "cpu.stat"
        stat.write_text("usage_usec 98\nnr_periods 5\nnr_throttled 0\nthrottled_usec 0\n", encoding="ascii")
        resource = SimpleNamespace(RUSAGE_CHILDREN=-1,
                                   getrusage=lambda who: SimpleNamespace(ru_utime=0.125, ru_stime=0.25))
        limits = {"cpu.max": "400000 100000", "memory.max": str(8 * 1024**3),
                  "memory.swap.max": "0", "pids.max": "256"}
        for name, value in limits.items():
            (self.root / name).write_text(value, encoding="ascii")
        with patch.dict(sys.modules, resource=resource), patch.object(usage, "STAT", stat), \
                patch.object(sys, "stdout", io.StringIO()) as log:
            usage.check_limits()
            initial = json.loads(log.getvalue().removeprefix("XRAY_LIMITS "))
            self.assertEqual(initial["limits"], limits)
            self.assertEqual(initial["initial"]["child_user_us"], 125000)
            self.assertEqual(initial["initial"]["child_system_us"], 250000)
            self.assertEqual(initial["initial"]["nr_throttled"], 0)
            for name, value in limits.items():
                (self.root / name).write_text("200000 100000" if name == "cpu.max" else "1", encoding="ascii")
                with self.assertRaisesRegex(ValueError, "limits"):
                    usage.check_limits()
                (self.root / name).write_text(value, encoding="ascii")
            stat.write_text("usage_usec 98\n", encoding="ascii")
            with self.assertRaises(KeyError):
                usage.check_limits()

    def test_fast_watched_emission_is_distinct_from_native_build(self):
        self.results["build"] = (1, b"", b"some error")
        key = "bench/native/coro/call_abi/product_stored.xr"
        with patch.object(runner, "run_child", side_effect=self.launch), \
                patch.object(usage, "interval", return_value={"usage_usec": 100}), \
                patch.object(sys, "stderr", io.StringIO()) as log:
            command = [self.compiler, "build", "-c", self.source, "-o", self.root / "one.c"]
            env = {"XRAY_STDLIB_PATH": str(self.root / "stdlib")}
            result = runner._invoke("build", command, env, self.root, b"", 30, self.source, self.root, key, 1)
        row = json.loads(log.getvalue().removeprefix("XRAY_USAGE "))
        self.assertEqual((row["key"], row["stage"], row["status"]), (key, "emit", result["status"]))


if __name__ == "__main__":
    unittest.main()
