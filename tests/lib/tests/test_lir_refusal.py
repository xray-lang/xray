"""A compiler defect must match its program, source diagnosis and real C call site."""
import json
import os
from pathlib import Path
import signal
import tempfile
import unittest
from unittest.mock import patch

from _support import bootstrap_xraytest, load_module

bootstrap_xraytest()
from xraytest import lir_refusal as refusal

audit = load_module("report_lir_refusals", Path(__file__).resolve().parents[3] / "scripts/report_lir_refusals.py")


class RefusalOwners(unittest.TestCase):
    archived = "/home/runner/work/xray/xray"
    fixtures = "tests/fixtures/lir_cli"
    folder = fixtures + "/await_cancel"
    array = "test_lir_cli_array_native"
    tls = "test_lir_cli_net_tls_checked"
    diagnostic = ":4:7: ARRAY_NEW is not supported by LIR lowering yet"

    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name).resolve() / "checkout"
        self.cases(self.root / self.folder, {
            "timeout_error_first": {"lowering_error": self.diagnostic},
            "timeout_unit_active_defer": {"lowering_error": ":6:11: active cleanup is unsupported"},
            "observe": {"exit": 0, "stdout": "ok\n", "stderr": ""},
            "native_only": {"native_lowering_error": ":7:11: unsupported C result", "exit": 0,
                            "stdout": "", "stderr": ""},
        })
        entry = self.fixtures + "/array_lower/reject_function_alias.xr"
        (self.root / entry).parent.mkdir()
        (self.root / entry).write_text("print(1)\n", encoding="utf-8")
        extra = {
            self.array + "/reject_function_alias": {"entry": entry, "origin": "entry",
                                                    "diagnostic": self.diagnostic},
            self.tls + "/handshake": {"entry": "{work}/main.xr", "origin": "net/net.xr",
                                      "diagnostic": ":6:5: TLS handshake provider linkage is unsupported"},
        }
        (self.root / self.fixtures / "lowering_refusals.json").write_text(json.dumps(extra), encoding="utf-8")
        self.array_test = self.command(self.array, "run_lir_array_native.py")
        self.tls_test = {"name": self.tls, "command": [
            "/usr/bin/python3", self.archived + "/tests/lir/test_lir_cli_net_tls_checked.py",
            self.archived + "/build/tests/lir/test_lir_net_tls_checked", self.archived + "/build/xray",
            self.archived]}
        self.whole = self.invoke("all_cases")
        self.first = "fixture/" + self.folder + "/timeout_error_first.xr"
        self.second = "fixture/" + self.folder + "/timeout_unit_active_defer.xr"

    @staticmethod
    def cases(folder, rows):
        folder.mkdir(parents=True)
        (folder / "cases.json").write_text(json.dumps(rows), encoding="utf-8")
        for label in rows:
            (folder / (label + ".xr")).write_text("print(1)\n", encoding="utf-8")

    def command(self, name, script):
        return {"name": name, "command": [
            "/usr/bin/python3", "-X", "utf8", self.archived + "/tests/cli/" + script,
            "--binary", self.archived + "/build/xray", "--root", self.archived,
            "--output", self.archived + "/build/" + name]}

    def invoke(self, name, *labels, folder=folder):
        test = self.command(name, "run_lir_invoke_try_assert.py")
        if folder is not None:
            test["command"].extend(["--fixtures", folder])
        for label in labels:
            test["command"].extend(["--case", label])
        return test

    def owners(self, *tests):
        registry = {"kind": "ctestInfo", "version": {"major": 1, "minor": 0}, "tests": list(tests)}
        return audit.refusal_owners(registry, self.root)

    def test_archived_case_filters_partition_local_fixture_inventory(self):
        first = self.invoke("first", "observe", "timeout_error_first")
        second = self.invoke("second", "timeout_unit_active_defer", "native_only")
        self.assertEqual(self.owners(first, second, self.array_test, self.tls_test), {
            self.first: "first", self.second: "second",
            self.array + "/reject_function_alias": self.array, self.tls + "/handshake": self.tls})

    def test_linked_tls_provider_removes_only_tls_refusals(self):
        self.tls_test["command"].append(self.archived + "/build/tls_identity_driver")
        self.assertEqual(self.owners(self.whole, self.array_test, self.tls_test), {
            self.first: "all_cases", self.second: "all_cases", self.array + "/reject_function_alias": self.array})

    def test_scheduler_keys_follow_the_draw_selection(self):
        folder = self.fixtures + "/invoke_defer/suspending"
        case = {"exit": 0, "stdout": "42\n", "stderr": ""}
        self.cases(self.root / folder, {"dynamic": case, "helper": case})
        key = "test_scheduler_stress/invoke_defer/suspending/dynamic"
        spec = {"entry": folder + "/dynamic.xr", "origin": "entry", "diagnostic": self.diagnostic}
        test = self.command("test_scheduler_stress", "run_scheduler_stress.py")

        def selected(*args):
            command = {**test, "command": test["command"] + list(args)}
            return [k for _, k, _ in audit._reports({"tests": [command]}, {test["name"]},
                                                      self.root, {key: spec})]

        self.assertEqual(selected("--fixtures", "await_cancel"), [])
        self.assertEqual(selected("--fixtures", "invoke_defer/suspending", "--case", "helper"), [])
        self.assertEqual(selected("--fixtures", "invoke_defer/suspending", "--case", "dynamic"), [key])
        self.assertEqual(selected("--fixtures=invoke_defer/suspending",
                                  "--case=invoke_defer/suspending/dynamic"), [key])
        with self.assertRaises(ValueError):
            selected("--fixtures", "invoke_defer/suspending", "--case", "absent")
        with self.assertRaises(ValueError):
            selected("--fixtures", "../invoke_defer/suspending")
        with self.assertRaises(ValueError):
            selected("--fixtures", "invoke_defer/suspending", "--case")
        (self.root / folder / "cases.json").write_text(
            json.dumps({"dynamic": {**case, "lowering_error": self.diagnostic}}), encoding="utf-8")
        with self.assertRaises(ValueError):
            selected("--fixtures", "invoke_defer/suspending")

    def test_scheduler_name_alone_does_not_claim_evidence(self):
        name = "test_scheduler_stress"
        for args in ([], ["other.py"], ["run_scheduler_stress.py"] * 2):
            test = {"name": name, "command": args}
            with self.subTest(args=args), self.assertRaisesRegex(ValueError, "scheduler runner"):
                list(audit._reports({"tests": [test]}, {name}, self.root, {name + "/gap": {}}))

    def test_uncovered_duplicate_and_unknown_fixture_cases_fail(self):
        first = self.invoke("first", "timeout_error_first")
        for problem, tests in (("unregistered", ()), ("missing", (first,)), ("overlap", (first, self.whole)),
                               ("same name", (first, self.invoke("first", "timeout_unit_active_defer"))),
                               ("unknown", (self.whole, self.invoke("other", "unknown")))):
            with self.subTest(problem=problem), self.assertRaises(ValueError):
                self.owners(self.array_test, self.tls_test, *tests)

    def test_duplicate_keys_cannot_hide_a_refusal_in_either_catalogue(self):
        for path in (self.root / self.folder / "cases.json", self.root / self.fixtures / "lowering_refusals.json"):
            with self.subTest(path=path):
                text = path.read_text(encoding="utf-8")
                first = next(iter(json.loads(text)))
                path.write_text("{" + json.dumps(first) + ": {}," + text[1:], encoding="utf-8")
                with self.assertRaisesRegex(ValueError, "Duplicate catalogue entry"):
                    self.owners(self.whole, self.array_test, self.tls_test)
                path.write_text(text, encoding="utf-8")

    def test_identical_duplicate_diagnostic_fields_are_rejected(self):
        path = self.root / self.folder / "cases.json"
        text = path.read_text(encoding="utf-8")
        field = '"lowering_error": ' + json.dumps(self.diagnostic)
        self.assertEqual(text.count(field), 1)
        path.write_text(text.replace(field, field + ", " + field), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "Duplicate catalogue entry lowering_error"):
            self.owners(self.whole, self.array_test, self.tls_test)

    def test_nested_and_default_fixture_directories_must_have_owners(self):
        nested = self.fixtures + "/invoke_defer/text"
        default = self.fixtures + "/invoke_try_assert"
        for folder in (nested, default):
            self.cases(self.root / folder, {"call": {"lowering_error": self.diagnostic}})
        tests = [self.whole, self.array_test, self.tls_test, self.invoke("default", folder=None)]
        with self.assertRaises(ValueError):
            self.owners(*tests)
        owners = self.owners(*tests, self.invoke("nested", folder=nested))
        self.assertEqual(owners["fixture/" + nested + "/call.xr"], "nested")
        self.assertEqual(owners["fixture/" + default + "/call.xr"], "default")

    def test_named_supplement_requires_an_owner_that_selects_its_case(self):
        for tests in ((self.tls_test,), (self.array_test,)):
            with self.subTest(tests=tests), self.assertRaises(ValueError):
                self.owners(self.whole, *tests)
        self.array_test["command"].extend(["--case", "reject_function_reassign"])
        with self.assertRaises(ValueError):
            self.owners(self.whole, self.array_test, self.tls_test)

    def test_fixture_paths_cannot_escape_the_checkout(self):
        outside = self.root.parent / "outside"
        self.cases(outside, {"ordinary": {"exit": 0, "stdout": "1\n", "stderr": ""}})
        for folder in ("../outside", str(outside)):
            with self.subTest(folder=folder), self.assertRaises(ValueError):
                self.owners(self.whole, self.array_test, self.tls_test, self.invoke("escape", folder=folder))

    def test_refusal_requires_an_entry_in_its_fixture_directory(self):
        folder = self.root / self.folder
        (folder.parent / "foreign.xr").write_text("print(1)\n", encoding="utf-8")
        for label in ("missing", "../foreign"):
            (folder / "cases.json").write_text(json.dumps({label: {"lowering_error": self.diagnostic}}),
                                                encoding="utf-8")
            with self.subTest(label=label), self.assertRaises(ValueError):
                self.owners(self.whole, self.array_test, self.tls_test)


class LoweringRefusal(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.binary = self.root / "xray"
        self.cache = self.root / "CMakeCache.txt"
        self.header = "CMAKE_PROJECT_NAME:STATIC=Xray\nCMAKE_GENERATOR:INTERNAL=Ninja\n"
        self.configure("ON")
        self.source = self.root / "input.xr"
        self.stdlib = self.root / "stdlib"
        self.origin = self.stdlib / "io/io.xr"
        self.marker = ":7:4: example is not supported by LIR lowering yet"
        self.expected = f"{self.origin}{self.marker}\n".encode()
        self.abort = 0xC0000409 if os.name == "nt" else -signal.SIGABRT
        self.error = (
            b"compiler defect: Checked program rejected by LIR\nprogram: " +
            str(self.source).encode() + b"\n" + self.expected +
            b"function: make (2), block: 1, instruction: 0\n"
            b"site: xlir_unit.inc.c:2\n"
            b"[FATAL] src/lir/xlir_source.c:1: Check failed: lowering must implement every accepted program\n")
        (self.root / "xlir_source.c").write_bytes(
            b'XR_CHECK(false, "lowering must implement every accepted program");\n')
        (self.root / "xlir_unit.inc.c").write_bytes(
            b'/* lower_unsupported(c, "example") */\n'
            b'return lower_unsupported(c, "example");\n'
            b'return lower_unsupported(c, "unrelated");\n')
        self.key = "group/input"
        fixtures = {self.key: {"origin": "io/io.xr", "diagnostic": self.marker}}
        for mock in (patch.object(refusal, "_LIR", self.root),
                     patch.object(refusal, "additional_refusals", return_value=fixtures)):
            mock.start()
            self.addCleanup(mock.stop)
        self.addCleanup(refusal._calls.cache_clear)

    def configure(self, value):
        self.cache.write_text(self.header + "XR_XIR_PARANOID:BOOL=" + value + "\n", encoding="utf-8")

    def verify(self, *results):
        reports = []
        refusal.require_refusal(self.binary, self.key, self.source, b"example", results,
                                (self.root / "unexpected.c",), stdlib=self.stdlib, report=reports.append)
        return reports

    def test_modes_are_disjoint(self):
        ordinary = (1, b"", self.expected)
        crashed = (self.abort, b"", self.error)
        rows = self.verify(crashed, crashed)
        self.assertEqual(len(rows), 1)
        record = json.loads(rows[0].removeprefix("LIR refusal "))
        self.assertEqual(record["program"], str(self.source))
        self.assertEqual(record["origin"], str(self.origin))
        with self.assertRaises(AssertionError):
            self.verify(ordinary)
        self.configure("OFF")
        self.assertEqual(self.verify(ordinary), [])
        for bad in (crashed, (1, b"", self.expected + b"\n"), (1, b"extra", self.expected)):
            with self.assertRaises(AssertionError):
                self.verify(bad)

    def test_other_failures_are_rejected(self):
        for status in (0, 1, 3, 134, -11, 0xC0000005):
            with self.subTest(status=status), self.assertRaises(AssertionError):
                self.verify((status, b"", self.error))
        for bad in (self.error[:-1], self.error + b"UBSan\n", self.error.replace(b"example", b"other"),
                    self.error.replace(b"inc.c:2", b"inc.c:1"), self.error.replace(b"inc.c:2", b"inc.c:3"),
                    self.error.replace(b"function: make", b"function: "),
                    self.error.replace(str(self.origin).encode(), str(self.source).encode()),
                    self.error.replace(str(self.source).encode(), str(self.origin).encode())):
            with self.subTest(error=bad), self.assertRaises(AssertionError):
                self.verify((self.abort, b"", bad))

    def test_different_results_or_partial_products_fail(self):
        result = (self.abort, b"", self.error)
        with self.assertRaises(AssertionError):
            self.verify(result, (self.abort, b"", self.error.replace(b"make (2)", b"make (3)")))
        (self.root / "unexpected.c").touch()
        with self.assertRaises(AssertionError):
            self.verify(result)

    def test_missing_or_ambiguous_configuration_fails(self):
        for values in ("", "XR_XIR_PARANOID:BOOL=unknown\n",
                       "XR_XIR_PARANOID:BOOL=OFF\nXR_XIR_PARANOID:BOOL=ON\n"):
            self.cache.write_text(self.header + values, encoding="utf-8")
            with self.assertRaises(ValueError):
                refusal.paranoid_build(self.binary)

    def test_report_verifies_both_paths_and_live_call_site(self):
        record = json.loads(self.verify((self.abort, b"", self.error))[0].removeprefix("LIR refusal "))
        expected = {self.key: {"entry": "{work}/input.xr", "origin": "io/io.xr",
                               "output": self.root, "diagnostic": self.marker}}
        audit.validate([record], expected)
        for rows in ([], [record, record], [dict(record, key="wrong")],
                     [dict(record, origin=record["program"])], [dict(record, program=record["origin"])],
                     [dict(record, site="xlir_unit.inc.c:1")], [dict(record, site="xlir_unit.inc.c:3")],
                     [dict(record, diagnostic=":1:1: unknown")], [dict(record, context="")]):
            with self.subTest(rows=rows), self.assertRaises(ValueError):
                audit.validate(rows, expected)

    def test_memory_module_is_an_exact_identity_and_never_a_substitute_for_a_path(self):
        record = json.loads(self.verify((self.abort, b"", self.error))[0].removeprefix("LIR refusal "))
        item = {"entry": "input.xr", "origin": refusal.CORE_ASSERTIONS,
                "root": self.root, "diagnostic": self.marker}
        builtin = dict(record, origin=refusal.CORE_ASSERTIONS)
        audit.validate([builtin], {self.key: item})
        for changed in (record, dict(builtin, origin=refusal.CORE_ASSERTIONS + "/"),
                        dict(builtin, origin="memory-module-v1:id=1:x"), dict(builtin, program="input.xr")):
            with self.assertRaises(ValueError):
                audit.validate([changed], {self.key: item})
        with self.assertRaises(ValueError):
            audit.validate([builtin], {self.key: dict(item, origin="entry")})

    def test_report_uses_only_registered_selected_cases(self):
        group = {"name": "group", "command": ["test.py", "--case", "input"]}
        tls = {"name": "test_lir_cli_net_tls_checked",
               "command": ["test_lir_cli_net_tls_checked.py", "root", "cli", "output"]}
        registry = {"tests": [group, tls]}
        cases = {self.key: {}, "group/other": {}, tls["name"] + "/handshake": {}}
        with patch.object(audit, "additional_refusals", return_value=cases):
            self.assertEqual(list(audit.expected_reports(registry, {"group"})), [self.key])
            self.assertEqual(list(audit.expected_reports(registry, {tls["name"]})), [tls["name"] + "/handshake"])
            tls["command"].append("provider")
            self.assertFalse(audit.expected_reports(registry, {tls["name"]}))
            with self.assertRaises(ValueError):
                audit.expected_reports(registry, {"unregistered"})
