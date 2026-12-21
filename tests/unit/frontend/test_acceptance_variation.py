"""Synthetic checks for inventory drift, repeated outputs, and existing fixture oracles."""
from __future__ import annotations

from contextlib import redirect_stdout
from copy import deepcopy
import hashlib
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / name) for name in ("tests/lib", "tests/smoke", "tests/cli", "scripts")]
import acceptance_runner as runner
from xraytest.diagnostics import fixture_stderr
import trace_oracle
import run_xir_checked_time as clocks


def digest(data):
    return hashlib.sha256(data).hexdigest()


def stage(stdout=b"", stderr=b"", *, seconds=0.01):
    return dict(status="pass", exit_code=0, first_diagnostic="", seconds=seconds,
                stdout_bytes=len(stdout), stdout_sha256=digest(stdout),
                stderr_bytes=len(stderr), stderr_sha256=digest(stderr))


def observation(stdout=b"one\n", stderr=b"", seconds=0.01):
    return dict(id="case.xr", path="case.xr", group="source", args=[], stdin=None,
                sha256=digest(b"case"), stdin_sha256=digest(b""), workers=2, has_tests=False,
                check=stage(), build=stage(), vm=stage(stdout, stderr, seconds=seconds),
                native=stage(stdout, stderr, seconds=seconds))


def sample(row, *, binary=b"baseline", environment=b"configuration"):
    raw = json.dumps(row, ensure_ascii=False, sort_keys=True, separators=(",", ":")) + "\n"
    return dict(binary_sha256=digest(binary), environment_sha256=digest(environment), row=row,
                receipt_sha256=digest(raw.encode()))


class AdmissionChanges(unittest.TestCase):
    def test_manifest_and_execution_represent_the_same_input(self):
        actual = observation()
        spec = {k: v for k, v in actual.items() if k not in (*runner.STAGES, "workers", "has_tests")}
        spec.update(test=False, text=None)
        self.assertEqual(runner.input_changes([spec], [actual]), [])
        spec.update(text="changed")
        with self.assertRaises(ValueError):
            runner.input_changes([spec], [actual])

    def test_input_changes_show_both_values_and_block_even_an_equal_result(self):
        old = observation()
        new = dict(old, sha256=digest(b"changed"), args=["--name", "two words"],
                   stdin="data", stdin_sha256=digest(b"two"), workers=3)
        change, = runner.input_changes([old], [new])
        self.assertEqual(change["change"], "changed")
        self.assertEqual(change["before"]["sha256"], old["sha256"])
        self.assertEqual(change["after"]["args"], new["args"])
        self.assertEqual(set(change["fields"]), {"sha256", "args", "stdin", "stdin_sha256", "workers"})
        errors = runner.compare([old], [new])
        self.assertEqual(len(errors), len(change["fields"]))

    def test_rename_preserves_both_endpoints_for_explicit_mapping(self):
        old = observation()
        renamed = dict(old, id="new.xr", path="new.xr")
        changes = runner.input_changes([old], [renamed])
        self.assertEqual([(c["id"], c["change"]) for c in changes],
                         [("case.xr", "removed"), ("new.xr", "added")])
        self.assertEqual(len(runner.compare([old], [renamed])), 2)
        self.assertTrue(runner.compare([old], [old, renamed]))

    def test_new_fixture_needs_both_backends_and_an_independent_oracle(self):
        old = observation()
        new = dict(observation(), id="extra.xr", path="extra.xr", oracle=runner.inputs._oracle(0, b"one\n", b""))
        self.assertEqual(runner.compare([old], [old, new]), [])
        for bad in (dict(new, oracle=None), dict(new, vm=stage(b"two\n")),
                    dict(new, vm=stage(b"two\n"), native=stage(b"two\n"))):
            self.assertTrue(runner.compare([old], [old, bad]))

    def test_repeated_whole_output_remains_visible_without_changing_the_gate(self):
        first = observation(b"a\n", b"alpha\n")
        second = observation(b"b\n", b"beta\n")
        samples = [sample(first), sample(second)]
        candidate = sample(observation(b"b\n", b"beta\n", 0.02), binary=b"candidate")
        evidence = runner.sample_history(samples, candidate)
        self.assertEqual(evidence["distinct"], 2)
        self.assertEqual(evidence["matching_receipts"], [samples[1]["receipt_sha256"]])
        self.assertTrue(runner.compare([first], [candidate["row"]]))
        mixed = sample(observation(b"a\n", b"beta\n"), binary=b"candidate")
        self.assertEqual(runner.sample_history(samples, mixed)["matching_receipts"], [])

    def test_mixed_sources_binaries_and_invalid_runs_cannot_explain_a_result(self):
        base = sample(observation())
        second = sample(observation(b"second\n"))
        candidate = sample(observation(b"third\n"), binary=b"candidate")
        poisoned = deepcopy(second)
        poisoned["row"]["native"]["stdout_bytes"] += 1
        for bad in (base, poisoned, dict(second, binary_sha256=digest(b"other")),
                    dict(second, environment_sha256=digest(b"another environment")),
                    sample(dict(observation(), workers=1))):
            with self.subTest(bad=bad["receipt_sha256"]), self.assertRaises(ValueError):
                runner.sample_history([base, bad], candidate)
        for status in ("timeout", "crash", "wrong_output", "sanitizer", "host_error"):
            row = observation()
            row["native"]["status"] = status
            with self.subTest(status=status), self.assertRaises(ValueError):
                runner.sample_history([base, sample(row)], candidate)
        with self.assertRaises(ValueError):
            runner.sample_history([base], candidate)


class FixtureAuthorities(unittest.TestCase):
    def test_concurrent_traces_require_all_bytes_and_source_identity(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            name = "demos/05-concurrency/shared_data.xr"
            source = root / name
            source.parent.mkdir(parents=True)
            source.write_bytes(b"synthetic source\n")
            case = dict(path=name, mode="run", stdout_traces="traces.json")
            catalog = dict(schema=1, source=name, sourceCanonicalSha256=digest(source.read_bytes()),
                           traces=["one\ntwo\n", "two\none\n"])
            (root / "traces.json").write_text(json.dumps(catalog), encoding="utf-8")
            allowed = trace_oracle.expected_traces(case, root)
            self.assertIn(b"one\ntwo\n", allowed)
            self.assertIn(b"two\none\n", allowed)
            self.assertNotIn(b"one\none\n", allowed)
            self.assertNotIn(b"one\ntwo\nextra\n", allowed)
            self.assertNotIn(b"one\r\ntwo\r\n", allowed)
            source.write_bytes(b"changed source")
            with self.assertRaises(ValueError):
                trace_oracle.expected_traces(case, root)

    def test_only_declared_path_fields_vary_with_the_checkout(self):
        template = "[Uncaught Error] at {source}:4:1\nraw {raw_source}:4:1\n"
        for folder in ("first worktree", "second worktree"):
            path = ROOT / folder / "case.xr"
            wanted = fixture_stderr(template, path)
            oracle = dict(exit=1, stdout_sha256=digest(b""), stderr_sha256=digest(wanted))
            for actual in (wanted, wanted.replace(b":4:1", b":4:2"), wanted + b"\n",
                           fixture_stderr(template, ROOT / "foreign" / "case.xr")):
                record = stage(stderr=actual) | dict(exit_code=1, status="exception")
                runner._apply_oracle(record, oracle)
                self.assertEqual(record["status"], "expected_exception" if actual == wanted else "wrong_output")

    def test_clock_authority_rejects_changed_shape_time_and_boolean(self):
        # Use the original five-line probe and checker. All subprocesses are synthetic.
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder).resolve()
            binary = root / "synthetic"
            binary.write_bytes(b"not a compiler")
            argv = ["probe", "--binary", str(binary), "--root", str(root)]

            def fake(argv, **kwargs):
                if argv[1:2] == ["--version"]:
                    out = b"{}"
                elif argv[1:2] == ["build"]:
                    if "--c-only" in argv:
                        Path(argv[-1]).write_bytes(b"XrXirCallEntry const XrXirProgramSpec xray_app_program")
                    out = b""
                else:
                    if argv[1:2] == ["run"]:
                        self.assertEqual(Path(argv[2]).read_text(encoding="utf-8"), clocks.SOURCE)
                    out = output
                return subprocess.CompletedProcess(argv, 0, out, b"")

            good = b"1700000000000\ntrue\n0\ntrue\ntrue\n"
            with (patch.object(sys, "argv", argv), patch.object(clocks.subprocess, "run", fake),
                  patch.object(clocks, "time", SimpleNamespace(time=lambda: 1700000000)),
                  redirect_stdout(io.StringIO())):
                for output in (good, good.replace(b"000\ntrue", b"123\ntrue", 1)):
                    self.assertEqual(clocks.main(), 0)
                for output in (good.replace(b"1700", b"1701"), good.replace(b"true", b"false", 1),
                               good + b"extra\n", good.replace(b"\n0\n", b"\n86400001\n")):
                    with self.subTest(output=output), self.assertRaises(AssertionError):
                        clocks.main()


if __name__ == "__main__":
    unittest.main()
