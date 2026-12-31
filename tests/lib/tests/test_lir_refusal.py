"""Another failure must never pass for a stated refusal of LIR lowering."""
from pathlib import Path
import tempfile
import unittest

from _support import bootstrap_xraytest

bootstrap_xraytest()
from xraytest import lir_refusal as refusal

STATED = ":4:7: ARRAY_NEW is not supported by LIR lowering yet"


class LoweringRefusal(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.binary = self.root / "xray"
        self.source = self.root / "input.xr"
        self.configure("XR_XIR_PARANOID:BOOL=ON\n")
        self.ordinary = (1, b"", f"{self.source}{STATED}\n".encode())
        self.error = (
            b"compiler defect: Checked program rejected by LIR\nprogram: " + str(self.source).encode() + b"\n" +
            self.ordinary[2] + b"function: make (2), block: 1, instruction: 0\nsite: xlir_unit.inc.c:2\n"
            b"[FATAL] src/lir/xlir_source.c:1: Check failed: lowering must implement every accepted program\n")
        self.crashed = (refusal.ABORT, b"", self.error)

    def configure(self, value):
        (self.root / "CMakeCache.txt").write_text(
            "CMAKE_PROJECT_NAME:STATIC=Xray\nCMAKE_GENERATOR:INTERNAL=Ninja\n" + value, encoding="utf-8")

    def verify(self, *results):
        refusal.require_refusal(self.binary, self.source, STATED, results, (self.root / "unexpected.c",))

    def refuse(self, *results):
        with self.assertRaises(AssertionError):
            self.verify(*results)

    def test_each_build_has_its_own_form(self):
        self.verify(self.crashed, self.crashed)
        self.refuse(self.ordinary)
        self.configure("XR_XIR_PARANOID:BOOL=OFF\n")
        self.verify(self.ordinary)
        for bad in (self.crashed, (1, b"", self.ordinary[2] + b"\n"), (1, b"extra", self.ordinary[2])):
            self.refuse(bad)

    def test_other_failures_are_rejected(self):
        for status in (0, 1, 3, 134, -11, 0xC0000005):
            self.refuse((status, b"", self.error))
        for old, new in ((self.error, self.error[:-1]), (self.error, self.error + b"UBSan\n"),
                         (b"ARRAY_NEW", b"other"), (b"function: make", b"function: "),
                         (str(self.source).encode(), b"other.xr")):
            self.refuse((refusal.ABORT, b"", self.error.replace(old, new)))

    def test_different_results_or_a_product_fail(self):
        self.refuse(self.crashed, (refusal.ABORT, b"", self.error.replace(b"make (2)", b"make (3)")))
        self.refuse()
        (self.root / "unexpected.c").touch()
        self.refuse(self.crashed)

    def test_missing_or_ambiguous_configuration_fails(self):
        for values in ("", "XR_XIR_PARANOID:BOOL=unknown\n",
                       "XR_XIR_PARANOID:BOOL=OFF\nXR_XIR_PARANOID:BOOL=ON\n"):
            self.configure(values)
            with self.assertRaises(ValueError):
                refusal.paranoid_build(self.binary)


if __name__ == "__main__":
    unittest.main()
