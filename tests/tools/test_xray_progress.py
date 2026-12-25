"""Exercise immutable smoke identities and paired repairs."""

from copy import deepcopy
import hashlib
import json
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
import xray_progress as progress

ROOT = Path(__file__).resolve().parents[2]


class MetricsTests(unittest.TestCase):
    def setUp(self):
        self.baseline = json.loads((ROOT / "tests/smoke/original-baseline.json").read_text(encoding="utf-8"))
        self.cases = deepcopy(progress.present(self.baseline["cases"]))
        self.cases.append({"id": "demos/new.xr", "path": "demos/new.xr", "mode": "run", "expect": "pass"})
        self.results = []
        for row in self.cases:
            stages = ["build", "run"] if row["mode"] == "build-run" else [row["mode"]]
            self.results.append({"id": row["id"], "status": row["expect"], "executed": True,
                                 "commands": [{"stage": stage, "exit_code": 0, "timed_out": False}
                                              for stage in stages]})

    def metrics(self):
        return progress.fixed_metrics(self.baseline, self.cases, self.results)

    def test_added_demo_does_not_repair_an_original_failure(self):
        value = self.metrics()
        self.assertEqual((value["original_pass"], value["original_total"]), (3, 57))
        self.assertEqual(value["original_failed_demo_repaired"], 0)

    def test_fixed_total_accounts_for_each_original_output(self):
        value = self.metrics()
        observed = (value["original_bytes_equal"] + len(value["original_bytes_different_ids"])
                    + len(value["original_bytes_unavailable_ids"]))
        self.assertEqual(value["original_total"], observed)
        self.baseline["cases"].pop()
        with self.assertRaisesRegex(ValueError, "59 unique cases"):
            self.metrics()

    def test_vm_only_or_unexecuted_native_does_not_count_as_repaired(self):
        name = "demos/04-functional/functional.xr"
        next(row for row in self.cases if row["id"] == name)["expect"] = "pass"
        next(row for row in self.results if row["id"] == name)["status"] = "pass"
        self.assertEqual(self.metrics()["original_failed_demo_repaired"], 0)
        self.cases.append({"id": "native:" + name, "path": name, "mode": "build-run", "expect": "pass"})
        native = {"id": "native:" + name, "status": "pass", "executed": False,
                  "commands": [{"stage": stage, "exit_code": 0, "timed_out": False}
                               for stage in ("build", "run")]}
        self.results.append(native)
        self.assertEqual(self.metrics()["original_failed_demo_repaired"], 0)
        native["executed"] = True
        self.assertEqual(self.metrics()["repaired_demo_ids"], [name])
        self.cases[-1]["path"] = "demos/new.xr"
        self.assertEqual(self.metrics()["original_failed_demo_repaired"], 0)
        self.cases[-1]["path"] = name
        native["commands"][1]["timed_out"] = True
        self.assertEqual(self.metrics()["original_failed_demo_repaired"], 0)

    def test_removed_or_replaced_original_is_rejected(self):
        for edit in ("remove", "replace"):
            with self.subTest(edit=edit):
                cases = deepcopy(self.cases)
                if edit == "remove":
                    cases.pop(0)
                elif edit == "replace":
                    cases[0]["path"] = "new-demo.xr"
                with self.assertRaises(ValueError):
                    progress.fixed_metrics(self.baseline, cases, self.results)

    def test_a_removed_program_keeps_its_row_and_leaves_the_counts(self):
        name = "stdlib/math/math.xr"
        row = next(row for row in self.baseline["cases"] if row["id"] == name)
        before = self.metrics()
        row["removed"] = "its functions moved into the language"
        with self.assertRaisesRegex(ValueError, "still run"):
            self.metrics()
        self.cases = [case for case in self.cases if case["id"] != name]
        self.results = [result for result in self.results if result["id"] != name]
        after = self.metrics()
        self.assertEqual(after["original_total"], before["original_total"] - 1)
        self.assertEqual(after["original_failed_demo_total"], 20)
        for reason in ("", " ", None, True):
            row["removed"] = reason
            with self.subTest(reason=reason), self.assertRaisesRegex(ValueError, "name the reason"):
                self.metrics()

    def test_paired_bytes_count_original_native_entries_and_require_run_evidence(self):
        name = "demos/01-basics/hello.xr"
        native = "native:" + name
        next(case for case in self.cases if case["id"] == native)["expect"] = "pass"
        rows = {item["id"]: item for item in self.results}
        rows[native]["status"] = "pass"
        self.assertEqual(self.metrics()["original_bytes_equal"], 0)
        for key in (name, native):
            rows[key]["commands"][-1].update(stdout_sha256="a" * 64, stderr_sha256=hashlib.sha256(b"").hexdigest())
        value = self.metrics()
        self.assertEqual((value["original_paired_pass"], value["original_bytes_equal"]), (2, 2))
        self.assertEqual(len(value["original_bytes_unavailable_ids"]), 55)
        rows[native]["commands"][-1]["stderr_sha256"] = "b" * 64
        self.assertEqual(self.metrics()["original_bytes_equal"], 0)
        rows[native]["commands"][0]["timed_out"] = True
        self.assertEqual(self.metrics()["original_paired_pass"], 0)

    def test_concurrency_compares_default_output_and_requires_both_extra_runs(self):
        name = "demos/05-concurrency/channels.xr"
        case = next(case for case in self.cases if case["id"] == name)
        case["expect"] = "pass"
        self.cases.append(dict(case, id="native:" + name, mode="build-run"))
        vm = next(row for row in self.results if row["id"] == name)
        vm.update(status="pass", byte_receipt={"stage": "single-worker", "workers": 1, "status": "pass"})
        vm["commands"][0].update(stdout_sha256="a" * 64, stderr_sha256=hashlib.sha256(b"").hexdigest())
        vm["commands"].append(dict(vm["commands"][0], stage="single-worker"))
        native = deepcopy(vm)
        native["id"] = "native:" + name
        native["commands"][0]["stdout_sha256"] = "b" * 64
        native["commands"].insert(0, {"stage": "build", "exit_code": 0, "timed_out": False})
        self.results.append(native)
        value = self.metrics()
        self.assertEqual(value["repaired_demo_ids"], [name])
        self.assertEqual(value["original_bytes_different_ids"], [name])
        self.assertEqual(value["original_bytes_equal"], 0)
        for row in (vm, native):
            row["byte_receipt"]["status"] = "fail"
            self.assertEqual(self.metrics()["original_paired_pass"], 0)
            row["byte_receipt"]["status"] = "pass"
            command = row["commands"].pop()
            self.assertEqual(self.metrics()["repaired_demo_ids"], [])
            row["commands"].append(command)
        native["commands"].pop(1)
        self.assertEqual(self.metrics()["original_paired_pass"], 0)

    def test_current_architecture_verdict_does_not_change_the_original_denominator(self):
        name = "demos/01-basics/hello.xr"
        next(row for row in self.cases if row["id"] == name)["expect"] = "gap"
        next(row for row in self.results if row["id"] == name)["status"] = "gap"
        self.assertEqual(self.metrics()["original_total"], 57)
        self.assertEqual(self.metrics()["original_pass"],2)

    def test_testing_initializer_only_or_unexecuted_suite_cannot_repair_original_demo(self):
        name = "demos/07-advanced/testing.xr"
        case = next(row for row in self.cases if row["id"] == name)
        case["expect"] = "pass"
        result = next(row for row in self.results if row["id"] == name)
        result["status"] = "pass"
        native = dict(case, id="native:" + name, mode="build-run")
        self.cases.append(native)
        native_result = {"id": native["id"], "status": "pass", "executed": True,
                         "commands": [{"stage": stage, "exit_code": 0, "timed_out": False} for stage in ("build", "run")]}
        self.results.append(native_result)
        self.assertEqual(self.metrics()["original_failed_demo_repaired"], 0)
        self.assertEqual(self.metrics()["original_pass"], 3)
        case["suite"] = native["suite"] = {"schema": 1, "catalog": "testing-catalog.json"}
        catalog = json.loads((ROOT / "tests/smoke/expected/testing-catalog.json").read_text(encoding="utf-8"))
        catalog["sourceSha256"] = catalog.pop("sourceCanonicalSha256")
        for index, entry in enumerate(catalog["entries"]):
            entry["function"] = index + 100
        for row, engine in ((result, "vm"), (native_result, "native")):
            row["suite"] = {"status": "pass", "executed": True, "engine": engine, "catalog": deepcopy(catalog),
                            "generated_c_sha256": "1" * 64, "matches_vm": engine == "native"}
            row["commands"].append({"stage": "suite-" + engine, "exit_code": 0, "timed_out": False})
        self.assertEqual(self.metrics()["original_failed_demo_repaired"], 0)
        native_result["commands"].insert(-1, {"stage": "suite-compile", "exit_code": 0, "timed_out": False})
        self.assertEqual(self.metrics()["repaired_demo_ids"], [name])
        native_result["commands"][-2]["exit_code"] = 1
        self.assertEqual(self.metrics()["original_failed_demo_repaired"], 0)
        native_result["commands"][-2]["exit_code"] = 0
        native_result["suite"]["executed"] = False
        self.assertEqual(self.metrics()["original_failed_demo_repaired"], 0)
        native_result["suite"]["executed"] = True
        native_result["suite"]["catalog"]["entries"][0]["function"] = 99
        self.assertEqual(self.metrics()["original_failed_demo_repaired"], 0)
        native_result["suite"]["catalog"] = deepcopy(catalog)
        native_result["suite"]["catalog"]["entries"][0]["role"] = 2
        self.assertEqual(self.metrics()["original_failed_demo_repaired"], 0)


if __name__ == "__main__":
    unittest.main()
