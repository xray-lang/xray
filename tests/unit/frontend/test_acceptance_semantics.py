"""Check the complete four-execution decision, including raw evidence replay."""
import base64
from copy import deepcopy
from contextlib import redirect_stdout
from io import StringIO
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "scripts"))
import acceptance_corpus as gate
import acceptance_semantics as semantics
from test_acceptance_corpus import observation, program, stage, trace_stage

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


def validate(row):
    return gate.validate(dict(programs=[item(row["id"])], groups={"source": 1}),
                         [row], gate.ROOT, BINARY, TARGET)


def comparison(left, right):
    def load(rows):
        report = dict(compiler=dict(identity=dict(target=TARGET, buildProfile="Release")),
                      recorded_tests=[], regression=dict(missing=[], unrecorded=[], gate=0),
                      scopes=dict(core=dict(summary=runner.summarize(rows))))
        return report, {"core": rows}

    log = StringIO()
    with patch.object(gate, "load", side_effect=[load(left), load(right)]), \
            patch.object(gate, "compare_smoke", return_value=[]), redirect_stdout(log):
        failures = gate.check(Path("old"), Path("new"))
    return failures, log.getvalue()


class Semantics(unittest.TestCase):
    def test_pinned_catalog(self):
        self.assertEqual(len(semantics._RULES), 18)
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
            with self.subTest(field=field), self.assertRaises(ValueError):
                semantics.reviewed(dict(item(PID), **{field: value}))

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
                                    gate.ROOT / PID, gate.ROOT, PID, reviewed=True)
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


if __name__ == "__main__":
    unittest.main()
