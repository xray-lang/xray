"""Scheduler evidence uses exact compiler results and preserves each runtime assertion."""
import base64
from collections import Counter
from contextlib import redirect_stdout
import io
import json
import os
from pathlib import Path
import random
import signal
import sys
import tempfile
import unittest
from unittest.mock import patch

from _support import bootstrap_xraytest, load_module

bootstrap_xraytest()
stress = load_module("scheduler_stress_under_test", Path(__file__).resolve().parents[2] / "cli/run_scheduler_stress.py")


class SchedulerStress(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name).resolve()
        self.binary = self.root / "xray"
        self.fixtures = self.root / "tests/fixtures/lir_cli/await_cancel"
        self.fixtures.mkdir(parents=True)
        self.diagnostic = ":2:3: example is not supported by LIR lowering yet"
        self.native_error = ":7:11: native emission unavailable"
        self.specs, self.calls, self.outputs = {}, [], {}
        self.change = lambda name, phase, result, target: result
        self.accept = set()
        self.paranoid = True
        self.abort = 0xC0000409 if os.name == "nt" else -signal.SIGABRT
        self.names = ["ok", "gap", "closed_results", "wide"]
        for name in self.names:
            source = self.fixtures / (name + ".xr")
            source.write_bytes(b"print(42)\n")
            row = {"exit": 0, "stdout": "42\n", "stderr": ""}
            if name == "wide":
                row["native_lowering_error"] = self.native_error
            if name in ("gap", "closed_results"):
                row["set_env"] = {"XRAY_WORKERS": "2"}
                self.specs["test_scheduler_stress/await_cancel/" + name] = {
                    "entry": source.relative_to(self.root).as_posix(),
                    "origin": "entry" if name == "gap" else stress.lir_refusal.CORE_ASSERTIONS, "diagnostic": self.diagnostic}
            self.outputs[name] = row
        (self.fixtures / "cases.json").write_text(json.dumps(self.outputs), encoding="utf-8")
        (self.root / "xlir_source.c").write_bytes(
            b'XR_CHECK(false, "lowering must implement every accepted program");\n')
        (self.root / "xlir_unit.inc.c").write_bytes(
            b'return lower_unsupported(c, "example");\nreturn lower_unsupported(c, "other");\n')
        for stub in (patch.object(stress.lir_refusal, "_LIR", self.root),
                     patch.object(stress.lir_refusal, "additional_refusals", return_value=self.specs),
                     patch.object(stress.proc, "run", side_effect=self.fake)):
            stub.start()
            self.addCleanup(stub.stop)
        self.addCleanup(stress.lir_refusal._calls.cache_clear)
        stress.lir_refusal._calls.cache_clear()

    def refusal(self, name):
        source = self.fixtures / (name + ".xr")
        origin = stress.lir_refusal.CORE_ASSERTIONS if name == "closed_results" else source
        diagnosis = f"{origin}{self.diagnostic}\n".encode()
        if not self.paranoid:
            return 1, b"", diagnosis
        error = (f"compiler defect: Checked program rejected by LIR\nprogram: {source}\n".encode() +
                 diagnosis + b"function: main (1), block: 1, instruction: 0\nsite: xlir_unit.inc.c:1\n"
                 b"[FATAL] src/lir/xlir_source.c:1: Check failed: lowering must implement every accepted program\n")
        return self.abort, b"", error

    def fake(self, argv, *, cwd, env, timeout):
        self.assertGreater(timeout, 0)
        self.assertLessEqual(timeout, 30)
        target = None
        if argv[0] == self.binary:
            source, = [arg for arg in argv if isinstance(arg, Path) and arg.suffix == ".xr"]
            name = source.stem
            phase = "c" if "-c" in argv else "vm" if argv[1] == "run" else argv[1]
            if "-o" in argv:
                target = argv[argv.index("-o") + 1]
        else:
            name, phase = argv[0].read_text(encoding="utf-8"), "native"
        self.calls.append((name, phase, env.get("XRAY_WORKERS"), env.get("XRAY_SCHEDULER_SEED")))
        if phase == "check":
            result = 0, b"", b""
        elif name in ("gap", "closed_results") and name not in self.accept:
            result = self.refusal(name)
        elif name == "wide" and target:
            result = 1, b"", f"{source}{self.native_error}\n".encode()
        elif target:
            target.write_text(name, encoding="utf-8")
            result = 0, b"", b""
        else:
            result = 0, b"42\n", b""
        code, out, err = self.change(name, phase, result, target)
        return stress.proc.ProcResult(tuple(argv), code, out, err, code is None)

    def exercise(self, *args):
        self.calls.clear()
        state = "ON" if self.paranoid else "OFF"
        (self.root / "CMakeCache.txt").write_text(
            f"CMAKE_PROJECT_NAME:STATIC=Xray\nCMAKE_GENERATOR:INTERNAL=Ninja\nXR_XIR_PARANOID:BOOL={state}\n",
            encoding="utf-8")
        with tempfile.TemporaryDirectory(dir=self.root) as output:
            argv = ["stress", "--root", str(self.root), "--binary", str(self.binary),
                    "--fixtures", "await_cancel", "--output", output, "--rounds", "3",
                    "--jobs", "2", "--seed", "1721074029", *args]
            log = io.StringIO()
            with patch.object(sys, "argv", argv), redirect_stdout(log):
                code = stress.main()
            report, = Path(output).glob("*/report.json")
            data = json.loads(report.read_bytes())
            records = [json.loads(s.removeprefix("LIR refusal ")) for s in log.getvalue().splitlines()
                       if s.startswith("LIR refusal ")]
            return code, data, records

    def test_draws_include_both_backends_and_every_round(self):
        for self.paranoid in (True, False):
            code, data, records = self.exercise()
            self.assertEqual((code, data["cases"], data["draws"], data["runs"], data["refusals"]),
                             (0, 4, 24, 9, 15))
            self.assertFalse(data["skipped"] or data["skipped_vm"] or data["mismatches"])
            self.assertEqual(len(records), 2 if self.paranoid else 0)
            if self.paranoid:
                self.assertEqual({r["key"] for r in records}, set(self.specs))
                self.assertIn(stress.lir_refusal.CORE_ASSERTIONS, {r["origin"] for r in records})
            draws = {}
            for label, row in data["evidence"].items():
                name = label.split("/")[1]
                if name != "wide":
                    self.assertEqual(base64.b64decode(row["stderr_base64"]), self.refusal(name)[2])
                for draw in row["draws"]:
                    draws[draw["round"], name, draw["backend"]] = draw["env"]
            expected, rng = [], random.Random(data["master_seed"])
            for i in range(3):
                for name in self.names:
                    for backend in ("native", "vm"):
                        count, seed = rng.choice(data["workers"]), rng.randrange(1, 1 << 31)
                        workers = self.outputs[name].get("set_env", {}).get("XRAY_WORKERS", str(count))
                        if name != "ok" and (backend == "native" or name != "wide"):
                            self.assertEqual(draws[i, name, backend],
                                             {"XRAY_WORKERS": workers, "XRAY_SCHEDULER_SEED": str(seed)})
                        phases = ["build", "c"] if backend == "native" and name != "ok" else [backend]
                        expected.extend((name, phase, workers, str(seed)) for phase in phases)
            self.assertEqual(Counter(expected), Counter(c for c in self.calls if c[3]))
            self.assertEqual(Counter(c[:2] for c in self.calls if not c[3]),
                             Counter([("ok", "build"), ("gap", "check"), ("closed_results", "check"), ("wide", "check")]))

    def test_unknown_or_changed_refusal_cannot_remove_a_draw(self):
        for phase in ("check", "vm", "build", "c"):
            for mode in ("timeout", "site", "context", "exit", "stdout", "sanitizer", "product"):
                if mode == "product" and phase not in ("build", "c"):
                    continue

                def change(name, step, result, target):
                    if phase != step:
                        return result
                    rc, out, err = self.refusal(name)
                    if mode == "product":
                        (target.parent / "partial").write_bytes(b"leak")
                    if mode == "site":
                        err = err.replace(b"inc.c:1", b"inc.c:2")
                    if mode == "context":
                        err = err.replace(b"main (1)", b"main (2)")
                    if mode == "sanitizer":
                        err += b"WARNING: ThreadSanitizer: data race\n"
                    return (None if mode == "timeout" else -11 if mode == "exit" else rc,
                            b"extra" if mode == "stdout" else out, err)

                self.change = change
                with self.subTest(phase=phase, mode=mode):
                    code, data, records = self.exercise("--case", "gap")
                    self.assertEqual((code, data["draws"], len(records)), (1, 6, 0))
                    self.assertTrue(data["mismatches"])
        self.specs.clear()
        self.change = lambda name, phase, result, target: result
        code, data, _ = self.exercise("--case", "gap")
        self.assertEqual((code, data["draws"], data["refusals"]), (1, 6, 0))

    def test_recovery_requires_the_original_runtime_oracle(self):
        self.accept.add("gap")
        code, data, records = self.exercise("--case", "await_cancel/gap")
        self.assertEqual((code, data["runs"], data["refusals"], records), (0, 6, 0, []))
        for phase in ("vm", "native"):
            self.change = lambda name, step, result, target: (0, b"43\n", b"") if step == phase else result
            self.assertEqual(self.exercise("--case", "gap")[0], 1)
        self.change = lambda name, step, result, target: self.refusal(name) if step == "vm" else result
        self.assertEqual(self.exercise("--case", "gap")[0], 1)

    def test_manifest_refusal_keeps_each_draw_without_publishing_twice(self):
        self.specs.pop("test_scheduler_stress/await_cancel/gap")
        self.outputs["gap"]["lowering_error"] = self.diagnostic
        (self.fixtures / "cases.json").write_text(json.dumps(self.outputs), encoding="utf-8")
        for self.paranoid in (True, False):
            code, data, records = self.exercise("--case", "gap")
            self.assertEqual((code, data["draws"], data["refusals"], records), (0, 6, 6, []))
        self.accept.add("gap")
        code, data, records = self.exercise("--case", "await_cancel/gap")
        self.assertEqual((code, data["draws"], data["runs"], records), (0, 6, 6, []))
        self.change = lambda name, step, result, target: (0, b"43\n", b"") if step == "native" else result
        self.assertEqual(self.exercise("--case", "gap")[0], 1)

    def test_backend_selection_and_native_only_error(self):
        for backend in ("vm", "native"):
            code, data, _ = self.exercise("--case", "wide", "--backends", backend)
            self.assertEqual((code, data["draws"], data["refusals"]), (0, 3, 3 if backend == "native" else 0))
        self.change = lambda name, step, result, target: self.refusal(name) if step == "build" else result
        self.assertEqual(self.exercise("--case", "wide")[0], 1)


if __name__ == "__main__":
    unittest.main()
