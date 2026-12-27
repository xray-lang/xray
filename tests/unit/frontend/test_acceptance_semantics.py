"""Check the complete four-execution decision, including raw evidence replay."""
import base64
from copy import deepcopy
from contextlib import redirect_stdout
from io import StringIO
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "scripts"))
import acceptance_corpus as gate
import acceptance_semantics as semantics
from test_acceptance_corpus import observation, program, stage, trace_stage
from test_acceptance_timing import REGEX, regex_output

runner = gate.runner
PID = "tests/fixtures/lir_cli/target_platform/self_pid.xr"
CURRENT = "tests/fixtures/canonical_run/time_now.xr"
BINARY = gate.ROOT / "build" / "xray"
HOST = "win32" if os.name == "nt" else sys.platform
TARGET = {"win32": "windows", "linux": "linux", "darwin": "macos"}[HOST] + "-x86_64"


def item(key):
    return program(key, sha256=gate.sha256(gate.ROOT / key))


def capture(index, key=PID, same=False):
    row = observation(item(key))
    base = gate.ROOT / f"xa-{index}"
    output = base / "link-123" / ("program.exe" if HOST == "win32" else "program")
    source = str(gate.ROOT / key)
    row["check"]["argv"] = [str(BINARY), "check", source]
    row["build"]["argv"] = [str(BINARY), "build", source, "-o", str(output)]
    start = 5_000_000_000
    for offset, engine in enumerate(("vm", "native")):
        argv = [str(BINARY), "run", source] if engine == "vm" else [str(output)]
        record = row[engine]
        pid = index * 10 + offset
        now = start + index * 1_000_000 + offset * 3_000_000
        value = pid if key == PID else now // 1_000_000 + (0 if same else offset)
        if same:
            value = start // 1_000_000 + index + 3
        trace_stage(record, f"{value}\n".encode())
        record.update(argv=argv, observation=dict(
            program=key, stage=engine, tmpdir=str(base / "cwd" / "tmp"), command=argv.copy(),
            platform=HOST, parent_pid=1, pid=pid, start_ns=now, end_ns=now + 1_000_000,
            wall_start_ns=now, wall_end_ns=now + 3_000_000,
            before={"observer_pid": 1}, after={"observer_pid": 1}))
    return row


class HostFixtureReplay(unittest.TestCase):
    key = "tests/fixtures/lir_cli/host_blocking/main_backpressure.xr"

    def setUp(self):
        self.plan = gate.inputs.host_blocking.plan_for(self.key, "linux")
        self.source = dict(item(self.key), exclusive=True, **self.plan.manifest())

    def result(self, index):
        row = capture(index, self.key)
        row.update(exclusive=True, **self.plan.manifest())
        for engine in ("vm", "native"):
            record = row[engine]
            trace_stage(record, self.plan.stdout)
            facts = record.pop("observation")
            record["host_observation"] = dict(
                stage=engine, cwd=str(Path(facts["tmpdir"]).parent), pid=facts["pid"],
                start_ns=facts["start_ns"], settings=self.plan.settings(), events=[],
                pipes={name: "fifo" for name in self.plan.pipes})
        return row

    def replay(self, row, target="linux-x86_64"):
        return gate.validate(dict(programs=[self.source], groups={"source": 1}),
                             [row], gate.ROOT, BINARY, target)

    def test_all_four_launches_need_distinct_evidence(self):
        left, right = self.result(1), self.result(2)
        self.replay(left)
        self.replay(right)
        self.assertEqual(runner.compare([left], [right]), [])
        self.assertTrue(runner.compare([left], [deepcopy(left)]))
        for row in (left, right):
            record = row["vm"]
            trace_stage(record, b"1\n2\n3\n")
            record["status"] = "wrong_output"
            self.replay(row)
        self.assertTrue(runner.compare([left], [right]))

    def test_host_handshake_is_bound_to_the_command_and_raw_output(self):
        for edit in (lambda rec: rec["argv"].append("arg"),
                     lambda rec: rec["host_observation"].update(stage="vm"),
                     lambda rec: rec["host_observation"].update(cwd="elsewhere"),
                     lambda rec: rec["host_observation"].update(pipes={}),
                     lambda rec: rec["host_observation"].update(settings={}),
                     lambda rec: trace_stage(rec, b""),
                     lambda rec: rec.update(first_diagnostic="failure")):
            row = self.result(1)
            edit(row["native"])
            with self.assertRaises(ValueError):
                self.replay(row)

    def test_manifest_must_match_the_target_even_if_both_copies_are_edited(self):
        row = self.result(1)
        with self.assertRaises(ValueError):
            self.replay(row, "windows-x86_64")
        for copy in (self.source, row):
            copy["host_fixture"]["settings"]["XRAY_WORKERS"] = "4"
        with self.assertRaises(ValueError):
            self.replay(row)


def validate(row):
    return gate.validate(dict(programs=[item(row["id"])], groups={"source": 1}),
                         [row], gate.ROOT, BINARY, TARGET)


def comparison(left, right, records=None):
    def load(rows):
        report = dict(compiler=dict(identity=dict(target=TARGET, buildProfile="Release")),
                      recorded_tests=[], lost_tests={},
                      regression=dict(missing=[], unrecorded=[], stale=[], unverified=[], gate=0),
                      scopes=dict(core=dict(summary=runner.summarize(rows))))
        return report, {"core": rows}

    log = StringIO()
    with patch.object(gate, "load", side_effect=[load(left), load(right)]), \
            patch.object(gate, "compare_smoke", return_value=[]), redirect_stdout(log):
        failures = gate.check(Path("old"), Path("new"), records)
    return failures, log.getvalue()


class Semantics(unittest.TestCase):
    def test_reviewed_sources_keep_their_bytes_across_git_checkouts(self):
        for autocrlf in ("true", "false"):
            with self.subTest(autocrlf=autocrlf), tempfile.TemporaryDirectory() as directory:
                root = Path(directory).resolve()
                subprocess.run(["git", "-c", f"core.autocrlf={autocrlf}", "checkout-index",
                                f"--prefix={root.as_posix()}/", "--", *sorted(semantics._RULES)],
                               cwd=gate.ROOT, check=True, timeout=30)
                for key, rule in semantics._RULES.items():
                    self.assertEqual(gate.sha256(root / key), rule.PROGRAMS[key], key)

    def test_observations_finish_alone_before_other_corpus_jobs(self):
        reviewed = [dict(item(k), group="negative" if k.startswith("tests/compile_errors/") else "source")
                    for k in semantics._RULES]
        rows = [program("ordinary.xr"), *reviewed, program("listener.xr", exclusive=True)]
        finished = []

        def measure(root, row, binary, library, timeout, scratch, stages, jobs, checked):
            self.assertEqual(jobs, 2)
            # An older compiler of the same run may not know the overflow option.
            self.assertFalse(checked)
            self.assertEqual((timeout, stages), (30, runner.STAGES))
            return row

        def done(key, row):
            self.assertEqual(key, row["id"])
            finished.append(key)

        with patch.object(runner, "_run", side_effect=measure), \
                patch.object(runner.scheduler, "run_serial", wraps=runner.scheduler.run_serial) as serial:
            results = runner.run_programs(gate.ROOT, rows, Path(sys.executable), jobs=2, on_done=done)
        serial.assert_called_once()
        expected = [row["id"] for row in reviewed]
        self.assertEqual([task.key for task in serial.call_args.args[0]], expected)
        self.assertEqual(finished[:len(expected)], expected)
        self.assertEqual(sorted(finished), sorted(row["id"] for row in rows))
        self.assertEqual(results, sorted(rows, key=lambda r: r["id"]))

    def test_pinned_catalog(self):
        self.assertEqual(len(semantics._RULES), 23)
        programs = []
        for key in semantics._RULES:
            with self.subTest(key=key):
                group = "negative" if key.startswith("tests/compile_errors/") else "source"
                programs.append(dict(item(key), group=group))
                self.assertTrue(semantics.reviewed(programs[-1]))
        semantics.require_inventory(programs)
        for index in range(len(programs)):
            with self.subTest(index=index), self.assertRaisesRegex(ValueError, "missing reviewed"):
                semantics.require_inventory(programs[:index] + programs[index + 1:])
        for field, value in (("args", ["1"]), ("sha256", "f" * 64), ("test", True),
                             ("exclusive", True), ("workers", 1), ("stdin", "input"), ("oracle", {})):
            with self.subTest(field=field):
                other = dict(item(PID), **{field: value})
                self.assertFalse(semantics.reviewed(other))
                with self.assertRaisesRegex(ValueError, "self_pid.xr: input differs from the reviewed program"):
                    semantics.require_inventory([p for p in programs if p["id"] != PID] + [other])

    def test_regex_requires_both_versions_and_both_engines(self):
        for field in ("fixed_ids", "smoke_ids"):
            self.assertFalse(semantics.reviewed(dict(item(REGEX), **{field: ["fixed"]})))
        rows = [capture(1, REGEX), capture(2, REGEX)]
        for i, row in enumerate(rows):
            for j, engine in enumerate(("vm", "native")):
                trace_stage(row[engine], regex_output([10 + i * 2 + j] * 7))
            self.assertEqual(validate(row)["agreement"], 0)
        failures, log = comparison([rows[0]], [rows[1]])
        self.assertEqual(failures, [])
        self.assertIn("reviewed_semantic: 1 -> 1", log)
        self.assertIn("equal: 0 -> 0", log)
        self.assertTrue(comparison([rows[0]], [deepcopy(rows[0])])[0])
        for side in (0, 1):
            for engine in ("vm", "native"):
                with self.subTest(side=side, engine=engine):
                    pair = deepcopy(rows)
                    del pair[side][engine]["stdout_base64"]
                    with self.assertRaises((KeyError, ValueError)):
                        validate(pair[side])
                    pair = deepcopy(rows)
                    trace_stage(pair[side][engine], regex_output([150_000] * 7))
                    with self.assertRaises(ValueError):
                        validate(pair[side])
                    self.assertTrue(comparison([pair[0]], [pair[1]])[0])
        for row in rows:
            row["vm"].update(status="timeout", exit_code=None)
            trace_stage(row["vm"], b"haystack bytes=14070\n")
            self.assertEqual(validate(row)["agreement"], 0)
        failures, _ = comparison([rows[0]], [rows[1]])
        self.assertTrue(any("four independent" in message for message in failures))

    def test_plan_reduce_requires_four_independent_valid_lane_results(self):
        key = "tests/aot/filetests/cgen/parallel_plan_reduce_state_intrinsic.xr"
        self.assertFalse(semantics.reviewed(dict(item(key), workers=1)))
        left, right = capture(1, key), capture(2, key)
        for row, first, last in ((left, b"46\n", b"47\n"),
                                 (right, b"47\n", b"47\n")):
            trace_stage(row["vm"], first)
            trace_stage(row["native"], last)
            validate(row)
        failures, log = comparison([left], [right])
        self.assertEqual(failures, [])
        self.assertIn("equal: 0 -> 1", log)
        self.assertIn("agreement: 1 -> 1", log)
        self.assertTrue(comparison([left], [deepcopy(left)])[0])
        for side in (0, 1):
            for engine in ("vm", "native"):
                rows = deepcopy([left, right])
                trace_stage(rows[side][engine], b"45\n")
                self.assertTrue(comparison([rows[0]], [rows[1]])[0], (side, engine))

    def test_single_run_never_awards_semantic_credit(self):
        left, right = capture(1), capture(2)
        for row in (left, right):
            summary = validate(row)
            self.assertEqual(summary["semantic_pairs"], 1)
            self.assertEqual(summary["agreement"], 0)
            self.assertEqual(summary["equal"], 0)
        errors, log = comparison([left], [right])
        self.assertEqual(errors, [])
        self.assertIn("reviewed_semantic: 1 -> 1", log)
        self.assertIn("agreement: 1 -> 1", log)
        self.assertIn("equal: 0 -> 0", log)
        self.assertTrue(comparison([left], [deepcopy(left)])[0])
        for name in ("vm", "native"):
            old, new = left[name], right[name]
            for field in ("parent_pid", "pid", "start_ns", "end_ns", "wall_start_ns", "wall_end_ns"):
                new["observation"][field] = old["observation"][field]
            trace_stage(new, semantics.raw_streams(old)["stdout"])
        self.assertTrue(comparison([left], [right])[0])

    def test_relabelled_executions_cannot_gain_independence_by_editing_the_end_time(self):
        left, right = capture(1), capture(2)
        for name in ("vm", "native"):
            old, new = left[name], right[name]
            for field in ("pid", "start_ns", "end_ns", "wall_start_ns", "wall_end_ns"):
                new["observation"][field] = old["observation"][field]
            new["observation"]["wall_end_ns"] -= 1
            trace_stage(new, semantics.raw_streams(old)["stdout"])
        validate(left)
        validate(right)
        self.assertTrue(any("independent" in message for message in comparison([left], [right])[0]))

    def test_accidental_equality_cannot_double_count_or_hide_fixed_regression(self):
        left, right = capture(1, CURRENT, same=True), capture(2, CURRENT)
        self.assertEqual(validate(left)["equal"], 1)
        self.assertEqual(validate(right)["equal"], 0)
        errors, log = comparison([left], [right])
        self.assertEqual(errors, [])
        self.assertIn("reviewed_semantic: 0 -> 1", log)
        self.assertIn("agreement: 1 -> 1", log)
        old = observation(program("fixed.xr"))
        new = dict(old, native=stage(b"wrong\n"))
        errors, _ = comparison([left, old], [right, new])
        self.assertIn("core: fixed.xr: native accepted output changed", errors)
        self.assertIn("core: fixed.xr: lost backend agreement", errors)

    def test_all_four_originals_are_mandatory(self):
        for side in range(2):
            for engine in ("vm", "native"):
                for field in ("observation", "stdout_base64", "stderr_base64", "argv"):
                    pair = [capture(1), capture(2)]
                    del pair[side][engine][field]
                    with self.subTest(side=side, engine=engine, field=field), \
                            self.assertRaises((ValueError, KeyError)):
                        validate(pair[side])
                for data, err in ((b"1\n", b""), (b"unobserved\n", b""), (b"", b"error")):
                    pair = [capture(1), capture(2)]
                    trace_stage(pair[side][engine], data, err)
                    with self.assertRaises(ValueError):
                        validate(pair[side])
                    self.assertTrue(runner.compare([pair[0]], [pair[1]]))

    def test_both_versions_failing_does_not_excuse_bad_output_or_a_timeout(self):
        for status, code in (("timeout", None), ("crash", -9), ("sanitizer", 0), ("wrong_output", 0)):
            rows = [capture(1), capture(2)]
            for row in rows:
                row["vm"].update(status=status, exit_code=code)
                if status == "sanitizer":
                    row["vm"]["sanitizer"] = "runtime error"
                if status == "wrong_output":
                    trace_stage(row["vm"], b"1\n")
                self.assertEqual(validate(row)["agreement"], 0)
            errors, _ = comparison([rows[0]], [rows[1]])
            self.assertTrue(any("four independent" in e for e in errors))

    def test_stale_streams_argv_host_and_intervals(self):
        for corrupt in (lambda r: r["vm"].update(stdout_base64=base64.b64encode(b"x").decode()),
                        lambda r: r["vm"].update(seconds=True),
                        lambda r: r["native"]["observation"].update(pid=r["vm"]["observation"]["pid"]),
                        lambda r: r["native"]["observation"].update(wall_start_ns=1),
                        lambda r: r["vm"]["observation"].update(pid=42),
                        lambda r: r["vm"]["observation"].update(start_ns=0),
                        lambda r: r["vm"]["observation"].update(end_ns=5_200_000_000),
                        lambda r: r["vm"]["observation"].update(tmpdir="/forged"),
                        lambda r: r["native"]["observation"].update(stage="vm"),
                        lambda r: r["native"]["observation"].update(platform="unknown"),
                        lambda r: r["native"]["observation"].update(command=["other"]),
                        lambda r: r["native"].update(argv=["other"]),
                        lambda r: r["build"]["argv"].append("--other"),
                        lambda r: r["check"]["argv"].append("--other")):
            row = capture(1)
            corrupt(row)
            with self.assertRaises(ValueError):
                validate(row)

    def test_real_process_identity_and_stream_capture(self):
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory).resolve()
            argv = [sys.executable, "-B", "-c", "import os;os.write(1, ('%d\\n'%os.getpid()).encode())"]
            result = runner._invoke("vm", argv, os.environ.copy(), work, b"", 10,
                                    gate.ROOT / PID, gate.ROOT, PID, jobs=1, reviewed=True)
            self.assertEqual(result["status"], "pass")
            self.assertTrue(semantics.matches(PID, "vm", json.loads(gate.encoded(result))))
            self.assertEqual(result["observation"]["parent_pid"], os.getpid())

    def test_linux_observer_preserves_original_invocation_and_record(self):
        key = "tests/fixtures/lir_cli/target_platform/system_scalar.xr"
        command = [str(BINARY), "run", str(gate.ROOT / key)]
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory).resolve()
            info = {}
            def run(argv, on_started, **kwargs):
                self.assertEqual(argv[-4:], ["--", *command])
                self.assertEqual(argv[0], "/usr/bin/strace")
                self.assertEqual(kwargs["timeout"], 30)
                Path(argv[argv.index("-o") + 1]).write_bytes(b"414 sysinfo(...)\n")
                on_started(777)
                return 0
            with patch.object(sys, "platform", "linux"):
                semantics.observe(key, "vm", command, work / "cwd" / "tmp", info, run, timeout=30)
            self.assertEqual(info["pid"], 777)
            self.assertEqual(info["syscalls"], "414 sysinfo(...)\n")
            self.assertEqual(len(command), 3)


class EarlierVersions(unittest.TestCase):
    """The rules belong to the candidate. The baseline may hold another version of a program."""
    OTHER = observation(program("other.xr"))

    def before(self, **fields):
        return observation(program(PID, sha256="e" * 64)) | fields

    def compare(self, old, new, records=None):
        return comparison([*old, self.OTHER], [new, self.OTHER], records)

    def approve(self, old, new, **fields):
        change, = runner.input_changes([*old, self.OTHER], [new, self.OTHER])
        return {PID: gate.reviews.record(change) | fields}

    def test_a_reviewed_change_is_judged_by_the_run_of_the_new_version(self):
        new = capture(2)
        validate(new)
        # The output of the earlier version may have differed between the backends, or it did not run.
        for old in ([], [self.before()], [self.before(native=stage(b"2\n"))],
                    [self.before(native=stage(status="timeout", code=None))]):
            with self.subTest(old=old):
                failures, log = self.compare(old, new, self.approve(old, new))
                self.assertEqual(failures, [])
                self.assertIn(f"core reviewed inputs: ['{PID}']", log)

    def test_a_change_without_a_review_of_exactly_this_version_is_refused(self):
        new = capture(2)
        later = observation(program(PID, sha256="d" * 64))
        for old, message in (([self.before()], "changed input sha256"), ([], "requires input review")):
            for records in ({}, self.approve(old, later), {PID: {"removed": "e" * 64}}):
                with self.subTest(old=old, records=records):
                    self.assertTrue(any(message in e for e in self.compare(old, new, records)[0]))

    def test_the_new_version_has_to_succeed_even_if_the_earlier_one_did_not(self):
        for status, code in (("timeout", None), ("crash", -9), ("failure", 3), ("wrong_output", 0)):
            for engine in ("vm", "native"):
                new = capture(2)
                new[engine].update(status=status, exit_code=code)
                if status == "wrong_output":
                    trace_stage(new[engine], b"1\n")
                validate(new)
                for old in ([], [self.before(**{engine: stage(status=status, code=code)})]):
                    with self.subTest(status=status, engine=engine, added=not old):
                        errors = self.compare(old, new, self.approve(old, new))[0]
                        self.assertIn(f"core: {PID}: two independent successful executions required", errors)

    def test_a_review_cannot_state_an_exit_for_a_program_with_a_rule(self):
        new = capture(2)
        for engine in ("vm", "native"):
            new[engine].update(status="failure", exit_code=3)
        errors = self.compare([self.before()], new, self.approve([self.before()], new, exit=3))[0]
        self.assertIn(f"core: {PID}: backends do not share the reviewed exit status 3", errors)

    def test_a_candidate_cannot_leave_its_rule_behind(self):
        old, new = capture(1), self.before()
        self.assertIn(f"{PID}: four independent successful executions required",
                      runner.compare([old], [new], self.approve([old], new)))

    def test_an_unchanged_input_never_counts_as_an_earlier_version(self):
        old, new = capture(1), capture(2)
        del old["exclusive"]
        self.assertEqual(runner.input_changes([old], [new]), [])
        self.assertIn(f"{PID}: four independent successful executions required", runner.compare([old], [new]))


if __name__ == "__main__":
    unittest.main()
