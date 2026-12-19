"""Negative controls for Task 362 §6.9. Run from the scripts directory."""
import json
from pathlib import Path
import tempfile
import unittest

import task362_regression as gate


def suite(cases=None, status="run", **extra):
    return {"status": status, "cases": cases or {}, **extra}


def observed(stderr, **extra):
    return {"status": "pass", "exit": 1, "stdout": gate.digest(b""),
            "stderr": {"text": stderr, "sha256": gate.digest(stderr.encode())}, **extra}


class RegressionTests(unittest.TestCase):
    def test_inventory(self):
        required = ["test_lir_cli_array", "lir_vm_output", "task190_layout_backend_diff", "compile_error_tests"]

        def inventory(names):
            return gate.inventory(json.dumps({"tests": [{"name": n} for n in names]}))

        self.assertEqual(set(inventory(required + ["irrelevant"])), set(required))
        with self.assertRaises(ValueError):
            inventory(required[1:])
        with self.assertRaises(ValueError):
            inventory(required * 2)

    def test_compile_error_cases(self):
        text = """Running compile error tests... (2 cases, 1 parallel)
Category: binding
  ✓ first.xr - correctly rejected
Category: syntax
  ✗ second.xr - should have failed but succeeded
Total:  2
"""
        cases = gate.compile_cases(text)
        self.assertEqual(cases["binding/first.xr"]["status"], "pass")
        self.assertEqual(cases["syntax/second.xr"]["status"], "fail")
        for invalid in (text.split("Total")[0], text.replace("2 cases", "1 cases"),
                        text.replace("syntax", "binding").replace("second", "first")):
            with self.assertRaises(ValueError):
                gate.compile_cases(invalid)

    def test_backend_detail(self):
        text = """  tests/foo.xr    PASS (VM run + AOT rejection)
  tests/bar.xr  REFUSED (aot did not build)
=== Results: 1 passed, 0 failed, 1 refused, 0 skipped ===
"""
        cases = gate.diff_cases(text)
        self.assertEqual(cases["tests/foo.xr"]["status"], "aot-rejection")
        self.assertEqual(cases["tests/bar.xr"]["status"], "refused")
        with self.assertRaises(ValueError):
            gate.diff_cases(text.replace("1 refused", "0 refused"))
        with self.assertRaises(ValueError):
            gate.diff_cases(text.replace("bar.xr", "foo.xr"))

    def test_liveness_all_inputs(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            cases = root / "tests/diff/cases/liveness"
            cases.mkdir(parents=True)
            for name in ("deadlock", "other"):
                (cases / (name + ".xr")).write_text("print(0)", encoding="utf-8")
            text = "  deadlock    FAIL (vm: exit 1, expected 71)\n  other    PASS\n"
            self.assertEqual(gate.liveness_cases(root, text)["deadlock"]["status"], "fail")
            for bad in (text.splitlines()[0], text * 2):
                with self.assertRaises(ValueError):
                    gate.liveness_cases(root, bad)

    def test_red_diagnostic_change_stays_visible(self):
        old = "  a.xr  REFUSED (aot did not build)\n      bad token\n"
        old += "=== Results: 0 passed, 0 failed, 1 refused, 0 skipped ===\n"
        new = old.replace("bad token", "other failure")
        data = gate.comparison({"diff": suite(gate.diff_cases(old))}, {"diff": suite(gate.diff_cases(new))})
        self.assertEqual(data["case_counts"], {"review": 1})
        self.assertFalse(data["passed"])

    def test_registered_subset(self):
        cases = {"a": {}, "b": {}, "c": {}}
        self.assertEqual(gate.registered_cases(cases, []), cases)
        self.assertEqual(list(gate.registered_cases(cases, ["--case", "a", "--case", "c"])), ["a", "c"])
        for bad in (["--case"], ["--case", "d"], ["--case", "b", "--case", "b"]):
            with self.assertRaises((ValueError, KeyError)):
                gate.registered_cases(cases, bad)

    def test_array_journal_preserves_rejections(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            src = root / "tests/fixtures/lir_cli/array_lower"
            src.mkdir(parents=True)
            (src / "sample.xr").write_bytes(b"print(1)\n")
            work = root / "trial"
            work.mkdir()
            stages = (("check", 1), ("run", 1), ("build-c", 1), ("build", 1))
            records = []
            for stage, code in stages:
                name = "sample-" + stage
                (work / (name + ".stderr")).write_bytes(b"rejected\n")
                (work / (name + ".stdout")).write_bytes(b"")
                records.append(json.dumps({"name": name, "exit": code, "expected_exit": 1}))
            journal = work / "result.jsonl"
            journal.write_text("\n".join(records), encoding="utf-8")
            rows = gate.array_cases(root, root)
            self.assertEqual(set(rows), {"sample-" + key for key in ("check", "vm", "c", "build")})
            self.assertTrue(all(row["status"] == "rejected" for row in rows.values()))
            journal.write_text("\n".join(records + [records[-1]]), encoding="utf-8")
            with self.assertRaises(ValueError):
                gate.array_cases(root, root)

    def test_incomplete_or_red_evidence(self):
        base = {"cli": suite()}
        for bad in ({}, {"cli": suite(status=gate.MISSING)}, {"cli": suite(status="notrun")},
                    {"cli": suite(status="fail")}, {"cli": suite(error="partial sidecar")}):
            self.assertFalse(gate.comparison(base, bad)["passed"])
        self.assertFalse(gate.comparison({"cli": suite(status="fail")}, base)["passed"])
        self.assertTrue(gate.comparison(base, {**base, "more": suite()})["passed"])

    def test_unchanged_failures_and_skips_remain_visible(self):
        for status in ("fail", "refused", "skip", "misplaced", "runtime"):
            data = {"suite": suite({"fixture": {"status": status}})}
            report = gate.comparison(data, data)
            self.assertFalse(report["passed"])
            self.assertEqual(report["case_counts"], {"red": 1})
            with tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                gate.table(root, report)
                self.assertIn(f"suite\tfixture\t{status}\t{status}\tred", (root / "by-name.tsv").read_text(encoding="utf-8"))

    def test_trusted_rejection(self):
        def compare(status, program, successful=True):
            old = {"x": suite({"example-vm": {"status": status, "program": "same"}})}
            new = {"x": suite({"example-vm": {"status": "pass", "program": program}},
                              "run" if successful else "fail")}
            return gate.comparison(old, new)["passed"]

        self.assertTrue(compare("rejected", "same"))
        self.assertTrue(compare("aot-rejection", "same"))
        for status in ("refused", "skip", "fail"):
            self.assertFalse(compare(status, "same"))
        self.assertFalse(compare("rejected", "other"))
        self.assertFalse(compare("rejected", "same", False))

    def test_relocated_rejection_requires_one_identical_program_per_backend(self):
        case = {"program": "abc", "status": "pass"}
        old = {"old": suite({"refusal-vm": dict(case, status="rejected")})}
        new = {"new": suite({"accepted-vm": case})}
        result = gate.comparison(old, new)
        self.assertTrue(result["passed"])
        self.assertEqual(result["suites"]["old"]["cases"]["refusal-vm"]["destination"], ("new", "accepted-vm"))
        for negative in ({"accepted-native": case}, {"accepted-vm": dict(case, program="new")},
                         {"first-vm": case, "second-vm": case}):
            self.assertFalse(gate.comparison(old, {"new": suite(negative)})["passed"])

    def test_d5_does_not_waive_other_diagnostics(self):
        suite_name = "test_lir_cli_module_state"
        key = "module_state_unpublished-vm-0"
        previous = "XR_RUN_6002: value operation rejected (status 1) at "
        path = "{source}/tests/fixtures/lir_cli/module_state_unpublished.xr:1:20-1:20\n"
        old = observed(previous + path)
        new = observed("[Uncaught Panic] E0505: module value read before its initializer ran\n")
        for sep in ("/", "\\", r"\x5c"):
            self.assertEqual(gate.classify(suite_name, key, observed(previous + path.replace("/", sep)), new, True), "D5")
        for bad in (dict(new, exit=0), dict(new, stdout="different"), observed(new["stderr"]["text"] + "extra")):
            self.assertEqual(gate.classify(suite_name, key, old, bad, True), "review")
        self.assertEqual(gate.classify(suite_name, key, observed(previous + path.replace("module", "bad")), new, True),
                         "review")
        self.assertEqual(gate.classify(suite_name, "unrelated", old, new, True), "review")
        missing = observed("XR_RUN_6021: this execution has no receiving binding")
        self.assertEqual(gate.classify("test_lir_cli_process_exit", "test-owner", observed(previous.removesuffix(" at ")),
                                       missing, True), "D5")

    def test_vm_and_array_d5_sites_require_the_original_program(self):
        previous = "XR_RUN_6002: value operation rejected (status 1) at "
        current = "[Uncaught Panic] E0505: module value read before its initializer ran\n"
        case = "early-reader"
        old = observed(previous + "{work}/early-reader.xr:3:16-3:16\n", program="original")
        new = observed(current, program="original")
        self.assertEqual(gate.classify("lir_vm_source", case, old, new, True), "D5")
        self.assertEqual(gate.classify("lir_vm_source", case, old, dict(new, program="other"), True), "review")
        path = "{source}/tests/fixtures/lir_cli/array_lower/panic_unpublished.xr:1:6-1:6\n"
        for suffix in ("-vm-1", "-native-0-1"):
            label = "panic_unpublished" + suffix
            old = observed(previous + path, program="original")
            self.assertEqual(gate.classify("test_lir_cli_array_native", label, old, new, True), "D5")
            self.assertEqual(gate.classify("test_lir_cli_array_native", label, old, dict(new, program="other"),
                                           True), "review")

    def test_partial_capture_never_authorizes_pass(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            names = ["test_lir_cli_array", "lir_vm_source", "backend_diff", "compile_error_tests"]
            registry = json.dumps({"tests": [{"name": n} for n in names]}).encode()
            xml = b'<testsuite><testcase name="backend_diff" status="run"/></testsuite>'
            (root / "registry.json").write_bytes(registry)
            (root / "tests.xml").write_bytes(xml)
            data = {n: suite(status="run" if n == "backend_diff" else gate.MISSING) for n in names}
            gate.save(root / "capture.json",
                      {"junit": gate.digest(xml), "registry": gate.digest(registry), "tests": data})
            self.assertEqual(gate.load(root)["tests"], data)
            self.assertFalse(gate.comparison(data, data)["passed"])
            (root / "tests.xml").write_bytes(xml + b" ")
            with self.assertRaises(ValueError):
                gate.load(root)

    def test_raw_output_and_hashes(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            work = root / "unique"
            work.mkdir()
            (work / "case.stderr").write_bytes((str(root / "guest.xr") + ":1:2\n").encode())
            (work / "case.stdout").write_bytes(b"\xff\r\n")
            row = gate.guest(work, root, "case", {"exit": 1})
            self.assertTrue(row["stderr"]["text"].startswith("{source}"))
            self.assertEqual(row["stdout"], gate.digest(b"\xff\r\n"))
            with self.assertRaises(ValueError):
                gate.guest(work, root, "case", {"exit": 1, "timed_out": True})


if __name__ == "__main__":
    unittest.main()
