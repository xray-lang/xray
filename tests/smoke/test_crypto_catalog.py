"""Reject incomplete crypto catalog evidence without running a compiler."""
from copy import deepcopy
import hashlib
import json
from pathlib import Path
from types import SimpleNamespace
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
import xray_crypto_suite as crypto

ROOT = Path(__file__).resolve().parents[2]


def complete_catalog():
    return {"schema": 1, "suites": [
        {"source": source, "sourceSha256": "1" * 64, "entries": [
            {"name": name, "function": i, "role": 1, "timeout": 0,
             "executed": True, "passed": True} for i, name in enumerate(names)]}
        for source, names in crypto.ORIGINAL],
        "discovered": 67, "executed": 67, "passed": 67, "skipped": 0, "failed": 0}


class CryptoCatalogTests(unittest.TestCase):
    def test_complete_catalog_and_program_local_ids(self):
        # The same integer may identify different tests in distinct Programs.
        self.assertEqual(crypto.validate_catalog(complete_catalog())["passed"], 67)

    def test_requires_every_original_source_and_name(self):
        for key in ("suites", "name", "role", "timeout", "duplicate", "function", "extra"):
            value = complete_catalog()
            row = value["suites"][0]["entries"][0]
            if key == "suites":
                value["suites"].pop()
            elif key == "duplicate":
                value["suites"][0]["entries"][1]["function"] = row["function"]
            elif key == "extra":
                row["unexpected"] = 0
            else:
                row[key] = {"name": "substitute", "role": 2, "timeout": 1, "function": True}[key]
            with self.subTest(key=key), self.assertRaises(ValueError):
                crypto.validate_catalog(value)

    def test_counts_and_actual_execution_are_strict(self):
        for key, replacement in (("discovered", 66), ("executed", 0), ("passed", True),
                                 ("skipped", 67), ("failed", 1)):
            value = complete_catalog()
            value[key] = replacement
            with self.subTest(key=key), self.assertRaises(ValueError):
                crypto.validate_catalog(value)
        for key in ("executed", "passed"):
            value = complete_catalog()
            value["suites"][6]["entries"][6][key] = 1
            with self.subTest(key=key), self.assertRaises(ValueError):
                crypto.validate_catalog(value)

    def test_expected_catalog_binds_current_whole_sources(self):
        case = {"path": crypto.SOURCE, "mode": "run", "expect": "pass",
                "crypto_suite": {"schema": 1, "catalog": "tests/smoke/expected/crypto-catalog.json"}}
        self.assertEqual(len(crypto.expected_catalog(case, ROOT)["suites"]), 7)
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            files = [source for source, _ in crypto.ORIGINAL] + [case["crypto_suite"]["catalog"]]
            for name in files:
                target = root / name
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes((ROOT / name).read_bytes())
            changed = root / crypto.ORIGINAL[0][0]
            changed.write_bytes(changed.read_bytes() + b"\n// changed input\n")
            with self.assertRaises(ValueError):
                crypto.expected_catalog(case, root)

    def test_progress_needs_actual_child_and_all_c_projections(self):
        case = {"path": crypto.SOURCE, "mode": "run", "crypto_suite": {"schema": 1}}
        row = {"executed": True, "commands": [{"stage": stage, "exit_code": 0, "timed_out": False}
                                               for stage in crypto.command_stages(case["mode"])],
               "crypto_suite": {"status": "pass", "engine": "vm", "executed": True,
                                "catalog": complete_catalog(),
                                "generated_c_sha256": {f"crypto_suite_{i}.c": "a" * 64 for i in range(7)}}}
        self.assertTrue(crypto.passed(case, row))
        for key in ("commands", "timeout", "executed", "hashes", "catalog", "native"):
            broken = deepcopy(row)
            if key == "commands":
                broken["commands"].pop()
            elif key == "timeout":
                broken["commands"][4]["timed_out"] = True
            elif key == "executed":
                broken["crypto_suite"]["executed"] = False
            elif key == "hashes":
                broken["crypto_suite"]["generated_c_sha256"].pop("crypto_suite_6.c")
            elif key == "catalog":
                broken["crypto_suite"]["catalog"]["suites"].pop()
            else:
                broken["crypto_suite"]["engine"] = "native"
            with self.subTest(key=key):
                self.assertFalse(crypto.passed(case, broken))

    def test_progress_needs_each_native_compilation_and_execution(self):
        case = {"path": crypto.SOURCE, "mode": "build-run", "crypto_suite": {"schema": 1}}
        row = {"executed": True, "commands": [{"stage": stage, "exit_code": 0, "timed_out": False}
                                               for stage in crypto.command_stages(case["mode"])],
               "crypto_suite": {"status": "pass", "engine": "native", "executed": True, "matches_vm": True,
                                "catalog": complete_catalog(),
                                "generated_c_sha256": {f"crypto_suite_{i}.c": "a" * 64 for i in range(7)}}}
        self.assertTrue(crypto.passed(case, row))
        row["commands"].pop(4)
        self.assertFalse(crypto.passed(case, row))

    def test_per_source_output_proves_each_test_and_counts(self):
        raw = complete_catalog()["suites"][0]
        entries = [{key: row[key] for key in crypto.SOURCE_ENTRY_KEYS} for row in raw["entries"]]
        value = dict(raw, schema=1, entries=entries, passed=len(entries), skipped=0, failed=0)
        output = "".join(f"TEST {entry['name']} PASS\n" for entry in entries)
        output += f"original catalog: {len(entries)} PASS, 0 SKIP\n"
        stdout = output.encode("utf-8")
        with tempfile.TemporaryDirectory() as directory:
            report = Path(directory) / "file.json"
            report.write_text(json.dumps(value), encoding="utf-8")
            result = SimpleNamespace(ok=True, stdout=stdout, stderr=b"")
            self.assertEqual(crypto.read_suite(report, result, raw, "vm"), raw)
            result.stdout = stdout.split(b"\n", 1)[1]
            with self.assertRaisesRegex(ValueError, "did not report each original test"):
                crypto.read_suite(report, result, raw, "vm")
            result.stdout = stdout
            value["passed"] -= 1
            report.write_text(json.dumps(value), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "reported an incomplete suite"):
                crypto.read_suite(report, result, raw, "vm")

    def test_native_rejects_mismatched_compiled_c_before_execution(self):
        case = {"path": crypto.SOURCE, "mode": "build-run", "expect": "pass",
                "crypto_suite": {"schema": 1, "catalog": "tests/smoke/expected/crypto-catalog.json"}}
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            compiled = root / "compiled"
            compiled.mkdir()
            hashes = {}
            for i in range(7):
                file = compiled / f"crypto_suite_{i}.c"
                file.write_bytes(b"same SourceProduct C")
                hashes[file.name] = hashlib.sha256(file.read_bytes()).hexdigest()
            (compiled / "crypto_suite_6.c").write_bytes(b"different product")
            calls = []
            commands = crypto.CryptoCommands(native_command=lambda *args: calls.append(args),
                                             verified_vm=(complete_catalog(), hashes, compiled))
            with self.assertRaises(ValueError):
                commands.execute(case, ROOT, root, lambda *args: calls.append(args))
            self.assertEqual(calls, [])


if __name__ == "__main__":
    unittest.main()
