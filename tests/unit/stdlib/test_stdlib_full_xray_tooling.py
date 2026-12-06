#!/usr/bin/env python3
"""Focused tests for source-derived stdlib ownership and plan evidence."""

from __future__ import annotations

import hashlib
import json
import sys
import tempfile
import unittest
from unittest.mock import patch
from pathlib import Path
from types import SimpleNamespace


ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "scripts"))

import check_stdlib_full_xray_completion as completion  # noqa: E402
import probe_stdlib_backends as probe  # noqa: E402
import stdlib_symbol_inventory as inventory  # noqa: E402


COMMIT = "a" * 40


def valid_authority() -> dict[str, object]:
    return {
        "source": {"commit": COMMIT, "tree": "b" * 40, "dirty": False},
        "compiler": {
            "schema": 1,
            "product": "xray-lang",
            "commit": COMMIT,
            "dirty": False,
            "target": "macos-arm64",
            "buildProfile": "Release",
            "features": ["vm", "aot"],
        },
    }


READY = b'{"case":"ready","outcome":"value","value":true,"error":null,"effects":{}}\n'


def valid_command(stdout: bytes = READY) -> dict[str, object]:
    return {
        "ok": True, "returncode": 0, "timed_out": False,
        "stdout_sha256": hashlib.sha256(stdout).hexdigest(), "stdout_bytes": len(stdout),
        "stderr_sha256": hashlib.sha256(b"").hexdigest(), "stderr_bytes": 0,
        "semantic": {"ok": True, "errors": []},
    }


def valid_module(module: str) -> dict[str, object]:
    return {"module": module, "check": valid_command(b""), "vm": valid_command(),
            "native_build": valid_command(b"Built"), "aot": valid_command(), "parity": True}


class ProductProbeTest(unittest.TestCase):
    def products(self, native_stdout: bytes, *, executable: bool = True) -> probe.ModuleResult:
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            source = root / "fixture.xr"
            source.touch()
            commands = []

            def run(argv, cwd, env, timeout):
                commands.append(tuple(argv))
                if argv[0] == root / "xray":
                    action = argv[1]
                    if action == "build":
                        if executable:
                            Path(argv[-1]).touch()
                        stdout = b"Built"
                    else:
                        stdout = READY if action == "run" else b""
                else:
                    self.assertTrue(Path(argv[0]).is_file())
                    stdout = native_stdout
                return probe.proc.ProcResult(tuple(argv), 0, stdout, b"", False)

            with patch.object(probe.proc, "run", side_effect=run):
                result = probe.measure_products(
                    "csv", root, root / "xray", root / "scratch", source, 30, {"ready"}, []
                )
            self.assertEqual(("check", "run", "build"), tuple(call[1] for call in commands[:3]))
            self.assertIn("--native", commands[2])
            self.assertEqual(4 if executable else 3, len(commands))
            return result

    def test_exact_native_output_passes(self) -> None:
        self.assertTrue(self.products(READY).passed)

    def test_equal_json_with_different_line_endings_fails(self) -> None:
        result = self.products(READY.replace(b"\n", b"\r\n"))
        self.assertTrue(result.vm.semantic.ok)
        self.assertTrue(result.aot.semantic.ok)
        self.assertFalse(result.parity)
        self.assertFalse(result.passed)

    def test_successful_build_without_an_executable_fails(self) -> None:
        result = self.products(READY, executable=False)
        self.assertIsNone(result.aot)
        self.assertFalse(result.native_build.ok)
        self.assertEqual("successful build produced no executable", result.first_refusal.diagnostic)
        self.assertFalse(result.passed)

    def test_fixed_29_modules_come_from_the_original_manifest(self) -> None:
        manifest = {str(row["name"]) for row in probe.load_manifest(ROOT).modules}
        fixed = probe.fixed_modules(ROOT, manifest)
        self.assertEqual(29, len(fixed))
        self.assertEqual({"_probe", "codegen", "test_yield"}, manifest - set(fixed))
        self.assertTrue(all((ROOT / probe.PROBE_ROOT / name / probe.PROBE_RELATIVE).is_file()
                            for name in fixed))


class ProbeSemanticVerdictTest(unittest.TestCase):
    def test_well_formed_true_observation_passes(self) -> None:
        verdict = probe.probe_semantic_verdict(READY, {"ready"}, "fixture.xr")
        self.assertTrue(verdict.ok)
        self.assertEqual(1, verdict.observations)
        self.assertEqual(["ready"], verdict.required_observations)
        self.assertEqual([], verdict.errors)

    def test_value_false_fails_even_with_successful_json(self) -> None:
        verdict = probe.probe_semantic_verdict(READY.replace(b'true', b'false'), {"ready"}, "fixture.xr")
        self.assertFalse(verdict.ok)
        self.assertTrue(any("reported value false" in error for error in verdict.errors))

    def test_probe_summary_uses_explicit_verdict_not_returncode(self) -> None:
        result = SimpleNamespace(
            probe_present=True, passed=False,
            vm=SimpleNamespace(ok=False, returncode=0),
            aot=SimpleNamespace(ok=True, returncode=0),
            generated_c=None,
        )
        counts = probe.summarize([result])
        self.assertEqual(0, counts["vm_ok"])
        self.assertEqual(1, counts["aot_ok"])
        self.assertEqual(0, counts["passed"])

    def test_malformed_observation_fails(self) -> None:
        verdict = probe.probe_semantic_verdict(
            b'{"case":"ready","outcome":"value"}\n', {"ready"}, "fixture.xr"
        )
        self.assertFalse(verdict.ok)
        self.assertTrue(any("missing fields" in error for error in verdict.errors))

    def test_non_utf8_observation_fails(self) -> None:
        verdict = probe.probe_semantic_verdict(b'\xff\n', {"ready"}, "fixture.xr")
        self.assertFalse(verdict.ok)
        self.assertTrue(any("not UTF-8 JSONL" in error for error in verdict.errors))

    def test_missing_required_observation_fails(self) -> None:
        verdict = probe.probe_semantic_verdict(READY.replace(b"ready", b"other"), {"ready"}, "fixture.xr")
        self.assertFalse(verdict.ok)
        self.assertTrue(any("required observation 'ready'" in error for error in verdict.errors))

    def test_repository_contract_drives_required_observations(self) -> None:
        required, errors = probe.required_observation_ids(ROOT, "ws")
        self.assertEqual([], errors)
        self.assertIn("rfc6455-accept-key", required)
        self.assertIn("connection-layer-pure-xray", required)
        self.assertNotIn("close-reason-array-render", required)


class StrictProbeReaderTest(unittest.TestCase):
    def load(self, record, **changes) -> completion.ProbeEvidence:
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        path = Path(temporary.name) / "probe.json"
        payload = {"schema": probe.SCHEMA, "authority": valid_authority(),
                   "baseline": valid_module("baseline"), "modules": [record]}
        path.write_text(json.dumps({**payload, **changes}), encoding="utf-8")
        return completion.load_probe_evidence(str(path), COMMIT)

    def test_returncode_without_explicit_verdict_cannot_create_a_pass(self) -> None:
        record = valid_module("time")
        record["aot"] = {"returncode": 0, "timed_out": False}
        evidence = self.load(record)
        self.assertTrue(evidence.available)
        self.assertEqual(None, evidence.modules["time"].execution_verdict()[0])

    def test_both_products_require_explicit_semantic_verdict(self) -> None:
        record = valid_module("time")
        del record["aot"]["semantic"]
        evidence = self.load(record)
        self.assertTrue(evidence.available)
        self.assertTrue(evidence.modules["time"].vm_ok)
        self.assertIsNone(evidence.modules["time"].aot_ok)

    def test_current_byte_comparison_survives_strict_reader(self) -> None:
        evidence = self.load(valid_module("csv"))
        self.assertTrue(evidence.available)
        self.assertTrue(evidence.modules["csv"].execution_verdict()[0])

    def test_byte_comparison_cannot_disagree_with_recorded_hashes(self) -> None:
        record = valid_module("csv")
        record["aot"] = valid_command(READY.replace(b"ready", b"other"))
        evidence = self.load(record)
        self.assertTrue(evidence.available)
        self.assertFalse(evidence.modules["csv"].execution_verdict()[0])

    def test_old_probe_schema_is_unavailable(self) -> None:
        evidence = self.load(valid_module("time"), schema=3)
        self.assertFalse(evidence.available)
        self.assertIn("not current schema 4", evidence.error)

    def test_mismatched_compiler_commit_is_unavailable(self) -> None:
        authority = valid_authority()
        authority["compiler"]["commit"] = "c" * 40
        evidence = self.load(valid_module("time"), authority=authority)
        self.assertFalse(evidence.available)
        self.assertIn("source and compiler commits differ", evidence.error)

    def test_import_free_control_failure_invalidates_receipt(self) -> None:
        evidence = self.load(valid_module("time"), baseline=None)
        self.assertFalse(evidence.available)
        self.assertIn("no passing import-free control", evidence.error)

    def test_individual_module_success_does_not_supply_combined_import_evidence(self) -> None:
        result = completion.gate_all_stdlib_imports(self.load(valid_module("time")))
        self.assertEqual(completion.UNRUN, result.status)
        combined = valid_module("all-import")
        combined["native_build"]["ok"] = False
        result = completion.gate_all_stdlib_imports(self.load(valid_module("time"), all_import=combined))
        self.assertEqual(completion.FAIL, result.status)

    def test_c_reproducibility_requires_both_generations(self) -> None:
        record = valid_module("csv")
        digest = "f" * 64
        generated = {"identical": True, "first_sha256": digest, "second_sha256": digest,
                     "first": valid_command(), "second": None}
        record["generated_c"] = generated
        self.assertIsNone(self.load(record).modules["csv"].generated_c_reproducible)
        generated["second"] = valid_command()
        self.assertTrue(self.load(record).modules["csv"].generated_c_reproducible)

    def test_explicit_semantic_failure_overrides_zero_returncode(self) -> None:
        record = valid_module("ws")
        record["vm"]["ok"] = False
        record["vm"]["semantic"] = {"ok": False, "errors": ["reported value false"]}
        record["first_refusal"] = {"stage": "vm", "diagnostic": "reported value false"}
        evidence = self.load(record)
        self.assertTrue(evidence.available)
        self.assertFalse(evidence.modules["ws"].vm_ok)
        self.assertTrue(evidence.modules["ws"].aot_ok)
        self.assertIn("reported value false", evidence.modules["ws"].first_refusal)


class InventoryTraceTest(unittest.TestCase):
    def test_prelude_is_language_core_not_a_stdlib_module(self) -> None:
        modules, rows, defects = inventory.build_rows(ROOT)
        self.assertEqual([], defects)
        self.assertNotIn("prelude", {module.name for module in modules})
        self.assertEqual([], [row for row in rows if row.module == "prelude"])
        api_items = inventory.api_inventory(ROOT)["items"]
        self.assertFalse(
            any(
                item.get("category") == "stdlib-module"
                and item.get("namespace") == "prelude"
                for item in api_items
            )
        )
        implicit_names = {
            item["name"] for item in api_items if item.get("category") == "prelude"
        }
        self.assertTrue({"Array", "Map", "Ordering"} <= implicit_names)

    def test_coro_schema_separates_xray_types_from_compiler_intrinsics(self) -> None:
        _modules, rows, defects = inventory.build_rows(ROOT)
        self.assertFalse(any("Coro" in item for item in defects))
        embedded_native_types = (
            ROOT / "src/frontend/analyzer/xnative_type_defs.inc.c"
        ).read_text(encoding="utf-8")
        self.assertNotIn("xr_native_def_coro[]", embedded_native_types)
        coro_rows = {row.symbol: row for row in rows if row.module == "Coro"}
        self.assertEqual(
            {
                "CoroState",
                "CoroGroupKey",
                "CoroMetric",
                "CoroStats",
                "CoroInfo",
                "CoroDeadlock",
                "CoroLocal.set",
                "CoroLocal.get",
            },
            set(coro_rows),
        )
        for name in (
            "CoroState",
            "CoroGroupKey",
            "CoroMetric",
            "CoroStats",
            "CoroInfo",
            "CoroDeadlock",
        ):
            self.assertTrue(coro_rows[name].xray_body)
            self.assertEqual("xray_schema", coro_rows[name].plan_coverage)
            self.assertFalse(inventory.is_semantic_c_owner(coro_rows[name]))
        for name in ("CoroLocal.set", "CoroLocal.get"):
            self.assertFalse(coro_rows[name].xray_body)
            self.assertTrue(coro_rows[name].generated_c_only)
            self.assertEqual("compiler_intrinsic", coro_rows[name].plan_coverage)
            self.assertFalse(inventory.is_semantic_c_owner(coro_rows[name]))

    def test_sync_source_classes_need_no_manual_native_export_rows(self) -> None:
        manifest = inventory.load_manifest(ROOT)
        sync_module = next(
            module for module in manifest.modules if module["name"] == "sync"
        )
        traced = inventory.manual_native_class_exports(sync_module)
        self.assertEqual({}, traced)
        modules, rows, defects = inventory.build_rows(ROOT)
        self.assertFalse(any("sync." in item for item in defects))
        self.assertFalse(
            any(row.module == "sync" and row.kind == "manual-native-class" for row in rows)
        )
        source_classes = {
            row.symbol.split(".", 1)[0]
            for row in rows
            if row.module == "sync" and row.kind == "type" and row.xray_body
        }
        self.assertTrue(
            {"CountdownLatch", "EventCount", "ResultGroup", "Semaphore", "WorkQueue"}
            <= source_classes
        )
        self.assertTrue(any(module.name == "sync" for module in modules))

    def test_incomplete_native_type_export_rows_are_not_exports(self) -> None:
        traced = inventory.manual_native_class_exports(
            {
                "native_type_exports": [
                    {"name": "Declared", "builtin_type": "XR_TDECLARED"},
                    {"name": "MissingType"},
                    {"builtin_type": "XR_TMISSING_NAME"},
                ]
            }
        )
        self.assertEqual(
            {"Declared": ("stdlib/stdlib_boundary.toml", "XR_TDECLARED")}, traced
        )


GOOD_LEAF_RECORD = """schema = 1

[[leaf]]
module = "os"
symbol = "__getpid"
class = "host_abi_leaf"
abi = "getpid(2)"
ownership = "none"
effect = "nothrow"
provider = "the kernel via src/shared/xr_os_core.h"
deletion_trigger = "when Xray source can issue the getpid(2) call itself"
"""


def def_entry(
    return_ownership: str = "", effect: str = "", vm_binding: str = "normal"
) -> SimpleNamespace:
    """The three `.def` fields the allowlist has to agree with."""
    return SimpleNamespace(
        return_ownership=return_ownership, effect=effect, vm_binding=vm_binding
    )


class NativeLeafAllowlistTest(unittest.TestCase):
    """The three fail-closed directions of the native-leaf allowlist."""

    def load(self, body: str) -> tuple[dict, list[str]]:
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name).resolve()
        (root / "stdlib").mkdir()
        (root / inventory.NATIVE_LEAF_ALLOWLIST_PATH).write_text(body, encoding="utf-8")
        return inventory.load_leaf_allowlist(root)

    def test_a_well_formed_record_approves_its_leaf(self) -> None:
        records, defects = self.load(GOOD_LEAF_RECORD)
        self.assertEqual([], defects)
        leaf_class, _reason, row_defects = inventory.classify_leaf(
            "os", "__getpid", def_entry(), records
        )
        self.assertEqual("host_abi_leaf", leaf_class)
        self.assertEqual([], row_defects)

    def test_missing_allowlist_file_is_a_defect_not_an_empty_allowlist(self) -> None:
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        records, defects = inventory.load_leaf_allowlist(Path(temporary.name).resolve())
        self.assertEqual({}, records)
        self.assertTrue(any("is missing" in item for item in defects))

    # Direction 1: a record for a leaf the repository no longer declares.
    def test_a_record_no_leaf_reached_is_reported_as_stale(self) -> None:
        defects = inventory.stale_leaf_record_defects(
            {("os", "__gone"): None, ("os", "__getpid"): None},
            {("os", "__getpid")},
        )
        self.assertEqual(1, len(defects))
        self.assertIn("os::__gone", defects[0])
        self.assertIn("no declared native leaf reached", defects[0])

    # Direction 2: a leaf the allowlist does not name stays unclassified.
    def test_a_leaf_with_no_record_stays_unclassified(self) -> None:
        leaf_class, reason, defects = inventory.classify_leaf(
            "os", "__nosuch", def_entry(), {}
        )
        self.assertEqual("unclassified", leaf_class)
        self.assertIn("no record in", reason)
        # Unfinished migration work is the gate's subject, not a broken input.
        self.assertEqual([], defects)

    # Direction 3a: a class outside the closed set approves nothing.
    def test_a_class_outside_the_closed_set_is_rejected(self) -> None:
        records, defects = self.load(
            GOOD_LEAF_RECORD.replace("host_abi_leaf", "host_api_leaf")
        )
        self.assertTrue(any("is not one of" in item for item in defects))
        leaf_class, _reason, _defects = inventory.classify_leaf(
            "os", "__getpid", def_entry(), records
        )
        self.assertEqual("unclassified", leaf_class)

    def test_an_unapproved_class_never_counts_as_approved(self) -> None:
        row = inventory.SymbolRow(
            module="os",
            symbol="__getpid",
            kind="function",
            audience="production",
            semantic_source="stdlib/defs/core.def",
            xray_body=False,
            handwritten_c_body="stdlib/os/os.c",
            generated_c_only=False,
            native_leaf=True,
            leaf_class="host_api_leaf",
            leaf_reason="",
            factory_loader="",
            plan_coverage="native_binding",
            vm_binding="os_getpid",
            aot_binding="xrt_os_getpid",
            covered_c_deletion="",
            blocker="",
        )
        # Neither "" nor "unclassified", but still not a class anyone defined.
        self.assertFalse(inventory.leaf_is_approved(row))
        gate = completion.gate_native_leaf_allowlist([row], {})
        self.assertEqual(completion.FAIL, gate.status)

    # Direction 3b: a record that contradicts its own `.def` entry.
    def test_ownership_contradicting_the_def_entry_is_a_defect(self) -> None:
        records, _ = self.load(GOOD_LEAF_RECORD)
        leaf_class, reason, defects = inventory.classify_leaf(
            "os", "__getpid", def_entry(return_ownership="fresh"), records
        )
        self.assertEqual("unclassified", leaf_class)
        self.assertIn("contradicts the .def return_ownership", reason)
        self.assertEqual(1, len(defects))

    def test_borrowed_parameter_ownership_uses_the_def_grammar(self) -> None:
        body = GOOD_LEAF_RECORD.replace('ownership = "none"',
                                        'ownership = "borrowed_param:12"')
        records, defects = self.load(body)
        self.assertEqual([], defects)
        leaf_class, _reason, classification_defects = inventory.classify_leaf(
            "os", "__getpid", def_entry(return_ownership="borrowed_param:12"), records
        )
        self.assertEqual("host_abi_leaf", leaf_class)
        self.assertEqual([], classification_defects)

        _records, malformed_defects = self.load(
            body.replace("borrowed_param:12", "borrowed_param:-1")
        )
        self.assertTrue(any("is not one of" in item for item in malformed_defects))

    def test_a_yieldable_leaf_must_declare_that_it_suspends(self) -> None:
        records, _ = self.load(GOOD_LEAF_RECORD)
        leaf_class, reason, _defects = inventory.classify_leaf(
            "os", "__getpid", def_entry(vm_binding="yieldable"), records
        )
        self.assertEqual("unclassified", leaf_class)
        self.assertIn("omits 'suspends'", reason)

    def test_dropping_a_declared_effect_is_a_defect(self) -> None:
        records, _ = self.load(GOOD_LEAF_RECORD)
        leaf_class, reason, _defects = inventory.classify_leaf(
            "os", "__getpid", def_entry(effect="NetError.Io"), records
        )
        self.assertEqual("unclassified", leaf_class)
        self.assertIn("drops the .def-declared effect", reason)

    def test_a_misspelled_key_does_not_silently_empty_a_column(self) -> None:
        records, defects = self.load(
            GOOD_LEAF_RECORD.replace("deletion_trigger =", "deletion_triger =")
        )
        self.assertTrue(any("unknown key" in item for item in defects))
        self.assertTrue(any("deletion_trigger is empty" in item for item in defects))
        self.assertFalse(records[("os", "__getpid")].valid)

    def test_duplicate_records_approve_nothing(self) -> None:
        body = GOOD_LEAF_RECORD + GOOD_LEAF_RECORD.split("schema = 1\n", 1)[1]
        records, defects = self.load(body)
        self.assertTrue(any("more than one" in item for item in defects))
        self.assertFalse(records[("os", "__getpid")].valid)

    def test_effect_vocabulary_is_closed(self) -> None:
        records, defects = self.load(
            GOOD_LEAF_RECORD.replace('effect = "nothrow"', 'effect = "blocking"')
        )
        self.assertTrue(any("effect token" in item for item in defects))
        self.assertFalse(records[("os", "__getpid")].valid)

    def test_nothrow_can_suspend_without_raising_a_typed_error(self) -> None:
        records, defects = self.load(
            GOOD_LEAF_RECORD.replace('effect = "nothrow"', 'effect = "nothrow, suspends"')
        )
        self.assertEqual([], defects)
        leaf_class, _reason, defects = inventory.classify_leaf(
            "os", "__getpid", def_entry(effect="nothrow", vm_binding="yieldable"), records
        )
        self.assertEqual("host_abi_leaf", leaf_class)
        self.assertEqual([], defects)

    def test_nothrow_still_rejects_throwing_effects(self) -> None:
        for effect in ("nothrow,may_throw", "nothrow,NetError.Io"):
            with self.subTest(effect=effect):
                _records, defects = self.load(
                    GOOD_LEAF_RECORD.replace('effect = "nothrow"', f'effect = "{effect}"')
                )
                self.assertTrue(any("contradicts a throwing effect" in item for item in defects))

    def test_every_repository_leaf_is_approved(self) -> None:
        _modules, rows, _defects = inventory.build_rows(ROOT)
        leaves = [row for row in rows if row.native_leaf]
        self.assertTrue(leaves)
        unapproved = [
            f"{row.module}::{row.symbol}"
            for row in leaves
            if not inventory.leaf_is_approved(row)
        ]
        self.assertEqual([], unapproved)

    def test_the_repository_allowlist_is_well_formed(self) -> None:
        """The checked-in allowlist parses and every record is usable.

        Stale records are deliberately not asserted on here. The allowlist can
        legitimately run ahead of the repository while a module's leaves are
        being renamed in a parallel branch, and a record with no leaf yet is
        reported by `--check` rather than by this test. What must always hold
        is that every record present is well-formed: the stale case is covered
        by `test_a_record_no_leaf_reached_is_reported_as_stale`.
        """
        records, defects = inventory.load_leaf_allowlist(ROOT)
        self.assertTrue(records)
        self.assertEqual([], defects)
        self.assertTrue(all(record.valid for record in records.values()))


class StableReportTest(unittest.TestCase):
    def test_machine_paths_are_redacted(self) -> None:
        workspace = Path("C:/temp/probe")
        root = Path("C:/repo")
        xray = root / "build" / "xray.exe"
        payload = {
            "argv": [str(xray), str(root / "file.xr")],
            "scratch": str(workspace / "module.c"),
        }
        redacted = probe.redact_paths(payload, workspace, root, xray)
        encoded = json.dumps(redacted)
        self.assertNotIn(str(root), encoded)
        self.assertNotIn(str(workspace), encoded)
        self.assertIn("<xray-binary>", encoded)
        self.assertIn("<probe-workspace>", encoded)


if __name__ == "__main__":
    unittest.main()
