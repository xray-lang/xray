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
                 "other": dict(ordinary, set_env={"OTHER": "value"}),
                 "location": dict(ordinary, stderr="{raw_source}:1"),
                 "rejected": dict(ordinary, source_error="bad token")}
        for name in cases:
            self.put(f"{folder}/{name}.xr", b"")
        self.put(f"{folder}/cases.json", json.dumps(cases).encode())
        result = inputs._fixtures(self.root)
        self.assertEqual(result[f"{folder}/ordinary.xr"],
                         {"oracle": inputs._oracle(1, b"ok\n", b"error\n"), "workers": 2})
        for name in ("other", "location", "rejected"):
            self.assertFalse(result.get(f"{folder}/{name}.xr"))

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
            self.assertEqual(actual, Counter(case["id"] for case in wanted))
        self.assertEqual(sum(len(p["fixed_ids"]) for p in self.rows), 60)
        self.assertEqual(sum(bool(p["fixed_ids"]) for p in self.rows), 57)
        self.assertEqual(self.by_id["import:math"]["text"], "import math\nprint(1)\n")
        self.assertIsNone(self.by_id["import:math"]["path"])
        self.assertTrue(self.by_id["README.md#xray-1"]["text"])

    def test_corpus_uses_registered_test_discovery(self):
        direct = {path.relative_to(ROOT).as_posix() for path in inputs.reg.collect_cases()}
        self.assertEqual({p["path"] for p in self.rows if p["group"] == "regression"}, direct)
        self.assertEqual(self.core["regression_baseline"], sorted(inputs.gate.read_baseline(inputs.gate.BASELINE)))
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


if __name__ == "__main__":
    unittest.main()
