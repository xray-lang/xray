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
