"""Check source identity and lossless input coverage for the acceptance corpus."""
from __future__ import annotations

from collections import Counter
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "scripts"))
import acceptance_inputs as inputs
import acceptance_runner as runner


class SmallCatalog(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()

    def put(self, name, data):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        return path

    def test_raw_bytes_and_traversal(self):
        data = b"\x00\xfe\xff\r\n"
        self.put("fixtures/\u574f \u5e93.xr", data)
        self.assertEqual(inputs._bytes(self.root, "fixtures/\u574f \u5e93.xr"), data)
        with self.assertRaises(ValueError):
            inputs._bytes(self.root, "fixtures/../fixtures/\u574f \u5e93.xr")
        with self.assertRaises(FileNotFoundError):
            inputs._bytes(self.root, "absent.xr")

    def test_imports_from_a_different_checkout_are_rejected(self):
        with self.assertRaisesRegex(ValueError, "checkout"):
            inputs.checkout(self.root)
        with patch.object(inputs.reg, "__file__", str(self.root / "foreign.py")):
            with self.assertRaisesRegex(ValueError, "checkout"):
                inputs.checkout(ROOT)

    def test_program_arguments_and_both_stream_samples(self):
        paths = {"x.stdin", "x.xr.stdin", "x.args", "x.xr.args"}
        self.put("x.stdin", b"one\r\n")
        self.put("x.xr.stdin", b"\x00\xff")
        self.put("x.args", b"alpha beta\n")
        self.put("x.xr.args", b"gamma\n")
        actual = inputs._invocations(self.root, paths, "x.xr")
        self.assertEqual([v["args"] for v in actual], [["alpha", "beta"], ["gamma"]])
        self.assertEqual([v["stdin_sha256"] for v in actual],
                         [inputs.digest(b"one\r\n"), inputs.digest(b"\x00\xff")])
        self.assertEqual(inputs._invocations(self.root, set(), "x.xr"),
                         [{"args": [], "stdin": None, "stdin_sha256": inputs.digest(b"")}])

    def test_imports_distinguish_modules_submodules_and_compiler_inputs(self):
        paths = {"stdlib/path/path.xr", "stdlib/path/posix.xr", "stdlib/io/output.xr",
                 "stdlib/json/private.xr", "stdlib/types/array.xr", "stdlib/prelude/context.xr"}
        probes = inputs._imports(paths, {"path", "io", "test_yield"})
        self.assertEqual(set(probes), {"import:path", "import:io", "import:test_yield",
                                       "import:std/path/posix", "import:std/io/output"})
        self.assertEqual(probes["import:std/path/posix"], 'import "std/path/posix" as subject\nprint(1)\n')

    def test_exact_runtime_oracles_do_not_inherit_unrelated_environment(self):
        folder = "tests/fixtures/lir_cli/small"
        ordinary = {"exit": 1, "stdout": "ok\n", "stderr": "error\n"}
        cases = {"ordinary": dict(ordinary, set_env={"XRAY_WORKERS": "2"}),
                 "whole": dict(ordinary, whole_module=True),
                 "other": dict(ordinary, set_env={"OTHER": "value"}),
                 "location": dict(ordinary, stderr="{raw_source}:1"),
                 "library": dict(ordinary, stderr="error\n    at {stdlib}/prelude/string.xr\n"),
                 "rejected": dict(ordinary, source_error="bad token")}
        for name in cases:
            self.put(f"{folder}/{name}.xr", b"")
        self.put(f"{folder}/cases.json", json.dumps(cases).encode())
        result = inputs._fixtures(self.root)
        self.assertEqual(result[f"{folder}/ordinary.xr"],
                         {"oracle": inputs._oracle(1, b"ok\n", b"error\n"), "workers": 2})
        self.assertEqual(result[f"{folder}/whole.xr"], {"oracle": inputs._oracle(1, b"ok\n", b"error\n")})
        for name in ("other", "location", "library", "rejected"):
            self.assertFalse(result.get(f"{folder}/{name}.xr"))

    def test_every_excluding_key_keeps_the_expectations_of_its_case_out(self):
        folder = "tests/fixtures/lir_cli/small"
        ordinary = dict(exit=0, stdout="ok\n", stderr="")
        variant = dict(source="entry.xr", exit=0, stdout_utf8="ok\n", stderr_utf8="", set_env={"XRAY_WORKERS": "2"})
        for case, listed, values in (
                (ordinary, inputs._FIXTURE_EXCLUDED,
                 dict(directory_link=["target", "link"], lowering_error=":1:1: refused", source_error=":1:1: refused",
                      native_lowering_error=":1:1: refused", record_times=True, stdlib_module="cluster",
                      temp_directories=1)),
                (variant, inputs._VARIANT_EXCLUDED,
                 dict(arguments=["one"], directory="deleted", stdout_posix_utf8="ok\n",
                      stdout_windows_utf8="ok\n", unset_env=["TMPDIR"]))):
            self.assertEqual(values.keys(), listed)
            self.put(f"{folder}/entry.xr", b"")
            for key, value in ({None: None} | values).items():
                with self.subTest(source="source" in case, key=key):
                    extra = {} if key is None else {key: value}
                    self.put(f"{folder}/cases.json", json.dumps({"entry": case | extra}).encode())
                    self.assertEqual(set(inputs._fixtures(self.root)), set() if extra else {f"{folder}/entry.xr"})

    def test_an_unlisted_key_is_an_error_only_beside_complete_expectations(self):
        folder = "tests/fixtures/lir_cli/small"
        ordinary = dict(exit=0, stdout="ok\n", stderr="")
        variant = dict(source="entry.xr", exit=0, stdout_utf8="ok\n", stderr_utf8="", set_env={"XRAY_WORKERS": "2"})
        self.put(f"{folder}/entry.xr", b"")
        for case in (ordinary, dict(ordinary, source_error=":1:1: refused"), dict(ordinary, set_env={"OTHER": "value"}),
                     variant, dict(variant, unset_env=[]), dict(variant, set_env={"XRAY_WORKERS": "8"})):
            with self.subTest(case=case):
                changed = {"entry": dict(case, whole_modul=True)}
                catalog = self.put(f"{folder}/cases.json", json.dumps(changed).encode())
                with self.assertRaises(ValueError) as error:
                    inputs._fixtures(self.root)
                self.assertEqual(str(error.exception), f"unknown fixture key in {catalog}: entry: whole_modul")
        for case in ("text", ["text"], {"seed_hex": "", "stdout_utf8": ""}, {"source_error": ":1:1: refused", "note": 1},
                     {"source": "entry.xr", "stdout_utf8": "", "set_env": {}, "note": 1}):
            with self.subTest(case=case):
                self.put(f"{folder}/cases.json", json.dumps({"entry": case}).encode())
                self.assertEqual(inputs._fixtures(self.root), {})

    def test_sibling_output_is_explicit_and_byte_exact(self):
        folder = "tests/fixtures/lir_cli/array_lower"
        key = f"{folder}/view_display.xr"
        self.put(f"{folder}/other.xr", b"")
        self.put(f"{folder}/other.out", b"unregistered\n")
        self.assertEqual(inputs._fixtures(self.root), {})
        self.put(key, b"")
        with self.assertRaises(FileNotFoundError):
            inputs._fixtures(self.root)
        data = b"a\r\nb\n"
        self.put(f"{folder}/view_display.out", data)
        expected = inputs._oracle(0, data, b"")
        self.assertEqual(inputs._fixtures(self.root), {key: {"oracle": expected}})
        actual = dict(status="pass", exit_code=0, stdout_sha256=inputs.digest(data.replace(b"\r", b"")),
                      stderr_sha256=inputs.digest(b""))
        runner._apply_oracle(actual, expected)
        self.assertEqual(actual["status"], "wrong_output")
        conflict = {"view_display": {"exit": 0, "stdout": "changed", "stderr": ""}}
        self.put(f"{folder}/cases.json", json.dumps(conflict).encode())
        with self.assertRaisesRegex(ValueError, "conflicting"):
            inputs._fixtures(self.root)

    def test_bounds_panic_binds_both_streams_exit_code_index_and_length(self):
        key = "tests/fixtures/lir_cli/array_lower/panic_fixed_field_bounds.xr"
        self.put(key, b"")
        diagnostic = b"[Uncaught Panic] E0430: array index out of range: 2 (length 2)\n"
        oracle = inputs._fixtures(self.root)[key]["oracle"]
        self.assertEqual(oracle, inputs._oracle(1, b"", diagnostic))
        for code, out, err in (
            (0, b"", diagnostic), (2, b"", diagnostic), (1, b"extra\n", diagnostic),
            (1, b"", diagnostic[:-1]), (1, b"", diagnostic + b"extra\n"),
            (1, b"", diagnostic.replace(b"E0430", b"E0445")),
            (1, b"", diagnostic.replace(b"range: 2", b"range: 3")),
            (1, b"", diagnostic.replace(b"length 2", b"length 3")),
        ):
            with self.subTest(code=code, stdout=out, stderr=err):
                actual = dict(status="failure" if code else "pass", exit_code=code,
                              stdout_sha256=inputs.digest(out), stderr_sha256=inputs.digest(err))
                runner._apply_oracle(actual, oracle)
                self.assertEqual(actual["status"], "wrong_output")

    def test_variants_require_an_unambiguous_worker_match(self):
        folder = "tests/fixtures/lir_cli/small"
        case = dict(source="entry.xr", exit=0, stdout_utf8="ok\n", stderr_utf8="", set_env={"XRAY_WORKERS": "2"})
        cases = {"w2": case, "w8": dict(case, stdout_utf8="other", set_env={"XRAY_WORKERS": "8"})}
        self.put(f"{folder}/entry.xr", b"")
        self.put(f"{folder}/cases.json", json.dumps(cases).encode())
        self.assertEqual(inputs._fixtures(self.root)[f"{folder}/entry.xr"],
                         {"workers": 2, "oracle": inputs._oracle(0, b"ok\n", b"")})
        cases["duplicate"] = dict(case, exit=1)
        self.put(f"{folder}/cases.json", json.dumps(cases).encode())
        with self.assertRaisesRegex(ValueError, "conflicting"):
            inputs._fixtures(self.root)

    def test_fixed_identity_changes_fail_before_execution(self):
        original = ROOT / "tests/smoke/original-baseline.json"
        data = json.loads(original.read_bytes())
        data["cases"][0]["mode"] = "build-run"
        read_bytes = Path.read_bytes

        def changed(path):
            return json.dumps(data).encode() if path == original else read_bytes(path)

        with patch.object(Path, "read_bytes", changed), self.assertRaisesRegex(ValueError, "changed fixed"):
            inputs._smoke(ROOT)

    def test_a_removed_program_leaves_a_row_with_the_reason_and_nothing_else(self):
        sources, current, original = inputs.smoke_manifest(ROOT)
        name = "stdlib/math/math.xr"
        row = next(row for row in original["cases"] if row["id"] == name)
        cases = [case for case in current if case["path"] != name]
        rest = {key: source for key, source in sources.items() if key != name}

        def smoke(*manifest):
            with patch.object(inputs, "smoke_manifest", return_value=manifest):
                return inputs._smoke(ROOT)

        with self.assertRaisesRegex(ValueError, "missing or changed fixed"):
            smoke(rest, cases, original)
        row["removed"] = "its functions moved into the language"
        _, pairs, fixed, _ = smoke(rest, cases, original)
        self.assertFalse(name in pairs or name in fixed)
        for wrong in ((sources, cases), (rest | {name: sources[name]}, current)):
            with self.assertRaisesRegex(ValueError, "still exists"):
                smoke(*wrong, original)
        original["cases"].remove(row)
        with self.assertRaisesRegex(ValueError, "denominator"):
            smoke(rest, cases, original)


class CheckoutCatalog(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.core = inputs.discover(ROOT)["core"]
        cls.rows = cls.core["programs"]
        cls.by_id = {p["id"]: p for p in cls.rows}

    def test_every_source_is_accounted_for(self):
        raw = subprocess.check_output(["git", "-C", str(ROOT), "ls-files", "-z", "--cached",
                                       "--others", "--exclude-standard", "--", "*.xr"])
        files = set(filter(None, raw.decode("utf-8").split("\0")))
        run = {p["path"] for p in self.rows if p["path"] is not None}
        support = {p["path"] for p in self.core["support"]}
        self.assertFalse(support & run)
        self.assertEqual(files, run | support)
        self.assertEqual(list(self.by_id), sorted(self.by_id))
        self.assertEqual(len(self.rows), len(self.by_id))
        self.assertTrue(all((p["path"] is None) != (p["text"] is None) for p in self.rows))

    def test_smoke_requires_every_pair_and_each_original_mode(self):
        for key, filename in (("smoke_ids", "cases.json"), ("fixed_ids", "original-baseline.json")):
            wanted = json.loads((ROOT / "tests/smoke" / filename).read_bytes())["cases"]
            actual = Counter(k for p in self.rows for k in p[key])
            self.assertEqual(actual, Counter(case["id"] for case in inputs.present(wanted)))
        self.assertEqual(sum(len(p["fixed_ids"]) for p in self.rows), 57)
        self.assertEqual(sum(bool(p["fixed_ids"]) for p in self.rows), 54)
        self.assertEqual(self.by_id["import:math"]["text"], "import math\nprint(1)\n")
        self.assertIsNone(self.by_id["import:math"]["path"])
        self.assertTrue(self.by_id["README.md#xray-1"]["text"])

    def test_corpus_uses_registered_test_discovery(self):
        direct = {path.relative_to(ROOT).as_posix() for path in inputs.reg.collect_cases()}
        self.assertEqual({p["path"] for p in self.rows if p["group"] == "regression"}, direct)
        self.assertEqual(self.core["regression_baseline"], sorted(inputs.gate.read_baseline(inputs.gate.BASELINE)))
        self.assertEqual(self.core["regression_lost"], inputs.gate.read_lost(ROOT / "tests/regression/xir_lost.txt"))
        self.assertEqual(set(self.core["modules"]), inputs.stdlib.loadable_modules(ROOT))
        self.assertTrue(all("import:" + module in self.by_id for module in self.core["modules"]))

    def test_direct_regression_inventory_matches_the_complete_slice(self):
        expected = [p for p in self.rows if p["group"] in {"regression", "regression_fixture"}]
        self.assertEqual(inputs.regression_inputs(ROOT), expected)

    def test_checkout_distinct_stdin_and_argument_siblings(self):
        directory = "tests/diff/cases/semantics/stdlib/"
        text = directory + "io_read_stdin_shared_core.xr"
        self.assertNotEqual(self.by_id[text]["stdin_sha256"], self.by_id[text + "#xr-input"]["stdin_sha256"])
        self.assertEqual(self.by_id[directory + "process_schema_shared_core.xr"]["args"], ["alpha", "beta"])

    def test_array_runtime_preserves_registered_output_bytes(self):
        directory = "tests/fixtures/lir_cli/array_lower/"
        for name in ("callable_string_binding", "class_recursive_read", "fixed_field_order",
                     "view_copy_wide", "view_display"):
            data = (ROOT / directory / (name + ".out")).read_bytes()
            self.assertEqual(self.by_id[directory + name + ".xr"]["oracle"], inputs._oracle(0, data, b""))
        self.assertEqual(self.by_id[directory + "panic_fixed_field_bounds.xr"]["oracle"]["exit"], 1)


if __name__ == "__main__":
    unittest.main()
