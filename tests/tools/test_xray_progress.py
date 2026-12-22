"""Exercise immutable smoke identities, paired repairs and real Git deletions."""

from copy import deepcopy
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
import xray_progress as progress
import merge_slice
import xray_l1

ROOT = Path(__file__).resolve().parents[2]


class MetricsTests(unittest.TestCase):
    def setUp(self):
        self.baseline = json.loads((ROOT / "tests/smoke/original-baseline.json").read_text(encoding="utf-8"))
        self.cases = deepcopy(self.baseline["cases"])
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
        self.assertEqual((value["original_pass"], value["original_total"]), (3, 59))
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
        self.assertEqual(len(value["original_bytes_unavailable_ids"]), 57)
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
        self.assertEqual(self.metrics()["original_total"], 59)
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

    def test_r4_weekly_requires_both_product_gain_and_legacy_reduction(self):
        old = {"stage": "R4", "week_ending": "2026-10-31", "legacy": {"c_h_lines": 100},
               "metrics": {"original_failed_demo_repaired": 0, "repaired_demo_ids": []}}
        new = {"stage": "R4", "week_ending": "2026-11-07", "legacy": {"c_h_lines": 99},
               "metrics": {"original_failed_demo_repaired": 1, "repaired_demo_ids": ["original"]}}
        progress.weekly_progress(old, new)
        for field in ("legacy", "metrics", "week_ending"):
            with self.subTest(field=field):
                bad = deepcopy(new)
                bad[field] = old[field]
                with self.assertRaises(ValueError):
                    progress.weekly_progress(old, bad)
        done = deepcopy(new)
        done["legacy"]["c_h_lines"] = 0
        done["metrics"] = {"original_failed_demo_repaired": 20, "repaired_demo_ids": [str(i) for i in range(20)]}
        later = deepcopy(done)
        later["week_ending"] = "2026-11-14"
        progress.weekly_progress(done, later)
        later["legacy"]["c_h_lines"] = 1
        with self.assertRaises(ValueError):
            progress.weekly_progress(done, later)

    def test_r3_freezes_growth_but_keeps_weekly_original_demo_gain(self):
        old = {"stage": "R3", "week_ending": "2026-10-31", "legacy": {"c_h_lines": 100},
               "metrics": {"original_failed_demo_repaired": 0, "repaired_demo_ids": []}}
        new = {"stage": "R3", "week_ending": "2026-11-07", "legacy": {"c_h_lines": 100},
               "metrics": {"original_failed_demo_repaired": 1, "repaired_demo_ids": ["original"]}}
        progress.weekly_progress(old, new)
        new["legacy"]["c_h_lines"] = 99
        progress.weekly_progress(old, new)
        for lines in (100, 99):
            bad = deepcopy(new)
            bad["legacy"]["c_h_lines"] = lines
            bad["metrics"] = deepcopy(old["metrics"])
            with self.assertRaises(ValueError):
                progress.weekly_progress(old, bad)
        new["legacy"]["c_h_lines"] = 101
        with self.assertRaises(ValueError):
            progress.weekly_progress(old, new)

    def test_weekly_stage_is_explicit_and_cannot_go_backwards(self):
        old = {"stage": "R3", "week_ending": "2026-10-31", "legacy": {"c_h_lines": 100},
               "metrics": {"original_failed_demo_repaired": 0, "repaired_demo_ids": []}}
        new = {"stage": "R4", "week_ending": "2026-11-07", "legacy": {"c_h_lines": 99},
               "metrics": {"original_failed_demo_repaired": 1, "repaired_demo_ids": ["original"]}}
        progress.weekly_progress(old, new)
        for previous_stage, stage in ((None, "R3"), ("R3", None), ("R3", "R2"), ("R4", "R3")):
            previous, current = deepcopy(old), deepcopy(new)
            previous["stage"], current["stage"] = previous_stage, stage
            with self.assertRaises(ValueError):
                progress.weekly_progress(previous, current)
        new["legacy"]["c_h_lines"] = 100
        with self.assertRaises(ValueError):
            progress.weekly_progress(old, new)

    def test_manifest_cannot_drop_smoke_from_usability_policy(self):
        plan = json.loads((ROOT / "scripts/l1-v0.json").read_text(encoding="utf-8"))
        xray_l1.manifest(json.dumps(plan).encode())
        plan["tests"].remove("smoke")
        with self.assertRaises(ValueError):
            xray_l1.manifest(json.dumps(plan).encode())

    def test_document_check_rejects_completed_source_left_unchecked(self):
        with tempfile.TemporaryDirectory(prefix="xray-checklist-") as directory:
            docs = Path(directory)
            task = docs / progress.TASK
            task.parent.mkdir(parents=True)
            text = "- [x] R1.2 stdlib\n- [x] R1.3 BOM\n- [x] R1.6 CLI\n"
            task.write_text(text, encoding="utf-8")
            self.assertTrue(progress.document_state(ROOT, docs)["R1.3"])
            for old, new in (("[x] R1.2", "[ ] R1.2"), ("[x] R1.3", "[ ] R1.3"),
                             ("[x] R1.6", "[ ] R1.6")):
                task.write_text(text.replace(old, new), encoding="utf-8")
                with self.assertRaises(ValueError):
                    progress.document_state(ROOT, docs)


class GitTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # Give every case a private copy of the same real repository. Repeating
        # Git initialization and the first commit dominates Windows process time.
        temporary = tempfile.TemporaryDirectory(prefix="xray-progress-base-")
        cls.addClassCleanup(temporary.cleanup)
        cls.seed = Path(temporary.name)
        progress.git(cls.seed, "init", "-b", "main")
        progress.git(cls.seed, "config", "user.name", "Progress Fixture")
        progress.git(cls.seed, "config", "user.email", "fixture@example.com")
        progress.git(cls.seed, "config", "core.autocrlf", "false")
        (cls.seed / "src/ir").mkdir(parents=True)
        (cls.seed / "src/ir/old.c").write_text("one\ntwo\n", encoding="utf-8")
        progress.git(cls.seed, "add", ".")
        progress.git(cls.seed, "commit", "-m", "Change fixture")
        cls.base = progress.git(cls.seed, "rev-parse", "HEAD").decode("ascii").strip()

    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="xray-progress-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name) / "repo"
        shutil.copytree(self.seed, self.root)

    def git(self, *args):
        return subprocess.check_output(["git", "-C", str(self.root), *args],
                                       stderr=subprocess.DEVNULL, text=True, encoding="utf-8", errors="strict").strip()

    def commit(self):
        self.git("add", ".")
        self.git("commit", "-m", "Change fixture")

    def test_line_deletion_allowed_but_rewrite_rejected(self):
        file = self.root / "src/ir/old.c"
        file.write_text("one\n", encoding="utf-8")
        self.commit()
        self.assertEqual(progress.legacy_deletions(self.root, self.base)["c_h_lines"], 1)
        file.write_text("replacement\n", encoding="utf-8")
        self.commit()
        with self.assertRaises(ValueError):
            progress.legacy_deletions(self.root, self.base)

    def approved_table(self):
        path, before, after = progress.LEGACY_COUNT_RETIREMENT
        file = self.root / path
        file.parent.mkdir(parents=True, exist_ok=True)
        old = progress.git(ROOT, "cat-file", "blob", before)
        new = progress.git(ROOT, "cat-file", "blob", after)
        file.write_bytes(old)
        self.commit()
        base = self.git("rev-parse", "HEAD")
        file.write_bytes(new)
        self.commit()
        return file, base, old, new

    def test_exact_approved_generated_count_retirement_passes(self):
        file, base, old, new = self.approved_table()
        value = progress.legacy_deletions(self.root, base)
        self.assertEqual(value["changed_files"], 1)
        self.assertEqual(len(old.splitlines()) - len(new.splitlines()), 3)
        self.assertEqual(value["c_h_lines"], len(new.splitlines()) + 2)
        # Later genuine deletion needs no exception.
        base = self.git("rev-parse", "HEAD")
        file.write_bytes(new.replace(b"typedef enum CgAotStdlibConstKind {\n", b""))
        self.commit()
        progress.legacy_deletions(self.root, base)

    def test_approved_count_does_not_allow_another_count_or_table_edit(self):
        file, base, _, new = self.approved_table()
        for changed in (new.replace(b"((int) 116)", b"((int) 115)"), new + b"/* extra */\n"):
            file.write_bytes(changed)
            self.commit()
            with self.assertRaisesRegex(ValueError, "deletions only"):
                progress.legacy_deletions(self.root, base)

    def test_approved_table_does_not_allow_other_legacy_rewrites(self):
        _, base, _, _ = self.approved_table()
        (self.root / "src/ir/old.c").write_text("replacement\n", encoding="utf-8")
        self.commit()
        with self.assertRaisesRegex(ValueError, "deletions only"):
            progress.legacy_deletions(self.root, base)

    def test_approved_count_cannot_be_reversed_or_reused_from_another_blob(self):
        file, _, old, new = self.approved_table()
        approved = self.git("rev-parse", "HEAD")
        file.write_bytes(old)
        self.commit()
        with self.assertRaisesRegex(ValueError, "deletions only"):
            progress.legacy_deletions(self.root, approved)
        file.write_bytes(old + b"/* other base */\n")
        self.commit()
        other = self.git("rev-parse", "HEAD")
        file.write_bytes(new)
        self.commit()
        with self.assertRaisesRegex(ValueError, "deletions only"):
            progress.legacy_deletions(self.root, other)

    def test_empty_new_file_and_move_out_are_rejected(self):
        (self.root / "src/ir/empty.h").touch()
        self.commit()
        with self.assertRaises(ValueError):
            progress.legacy_deletions(self.root, self.base)
        base = self.git("rev-parse", "HEAD")
        self.git("mv", "src/ir/old.c", "retained.c")
        self.commit()
        with self.assertRaises(ValueError):
            progress.legacy_deletions(self.root, base)

    def test_whole_file_deletion_and_review_scope(self):
        (self.root / "src/ir/old.c").unlink()
        self.commit()
        self.assertEqual(progress.legacy_deletions(self.root, self.base)["files"], 0)
        with self.assertRaises(ValueError):
            merge_slice.review_scope(self.root, self.base, "HEAD", {"author": "a", "reviewer": "a"})
        self.assertTrue(merge_slice.review_scope(self.root, self.base, "HEAD",
                                                {"author": "a", "reviewer": "b"})["independent"])

    def test_test_and_script_deletions_also_require_independent_review(self):
        for path in ("tests/old_driver.c", "scripts/old_gate.py"):
            file = self.root / path
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_text("old\n", encoding="utf-8")
        self.commit()
        base = self.git("rev-parse", "HEAD")
        for path in ("tests/old_driver.c", "scripts/old_gate.py"):
            (self.root / path).unlink()
        self.commit()
        with self.assertRaises(ValueError):
            merge_slice.review_scope(self.root, base, "HEAD", {"author": "a", "reviewer": "a"})

    def test_published_passing_suite_cannot_be_removed_from_the_ratchet(self):
        path = self.root / "tests/smoke/cases.json"
        path.parent.mkdir(parents=True)
        case = {"id": "testing", "path": "demos/07-advanced/testing.xr", "mode": "run", "expect": "pass",
                "suite": {"schema": 1, "catalog": "testing.json"}}
        path.write_text(json.dumps({"schema": 1, "cases": [case]}), encoding="utf-8")
        self.commit()
        base = self.git("rev-parse", "HEAD")
        del case["suite"]
        path.write_text(json.dumps({"schema": 1, "cases": [case]}), encoding="utf-8")
        self.commit()
        with self.assertRaisesRegex(ValueError, "suite removed"):
            progress.smoke_ratchet(self.root, base)

    def test_published_passing_case_cannot_be_demoted(self):
        path = self.root/"tests/smoke/cases.json"
        path.parent.mkdir(parents=True)
        case = {"id":"hello","path":"hello.xr","mode":"run","expect":"pass"}
        path.write_text(json.dumps({"schema":1,"cases":[case]}), encoding="utf-8")
        self.commit()
        base = self.git("rev-parse","HEAD")
        case["expect"] = "gap"
        path.write_text(json.dumps({"schema":1,"cases":[case]}), encoding="utf-8")
        self.commit()
        with self.assertRaisesRegex(ValueError,"passing case demoted"):
            progress.smoke_ratchet(self.root,base)

    def test_leaf_review_allowed_but_header_and_owner_crossing_require_independence(self):
        (self.root / "src/frontend").mkdir()
        (self.root / "src/frontend/leaf.c").write_text("leaf\n", encoding="utf-8")
        self.commit()
        review = {"author": "a", "reviewer": "a"}
        self.assertFalse(merge_slice.review_scope(self.root, self.base, "HEAD", review)["independent"])
        base = self.git("rev-parse", "HEAD")
        (self.root / "src/frontend/interface.h").write_text("interface\n", encoding="utf-8")
        self.commit()
        with self.assertRaises(ValueError):
            merge_slice.review_scope(self.root, base, "HEAD", review)
        base = self.git("rev-parse", "HEAD")
        (self.root / "src/frontend/leaf.c").write_text("updated\n", encoding="utf-8")
        (self.root / "src/vm").mkdir()
        (self.root / "src/vm/leaf.c").write_text("consumer\n", encoding="utf-8")
        self.commit()
        with self.assertRaises(ValueError):
            merge_slice.review_scope(self.root, base, "HEAD", review)


if __name__ == "__main__":
    unittest.main()
