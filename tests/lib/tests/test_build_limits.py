"""Building gets more than the ordinary limit in a sanitizer tree or for a whole module."""
from pathlib import Path
import tempfile
import unittest

from _support import bootstrap_xraytest

bootstrap_xraytest()
from xraytest.build_limits import MODULE_BUILD_SECONDS, native_build_seconds


class NativeBuildSeconds(unittest.TestCase):
    options = ("ENABLE_ASAN", "ENABLE_MSAN", "ENABLE_SANITIZERS", "ENABLE_TSAN", "ENABLE_UBSAN")

    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.binary = Path(work.name) / "xray"

    def configure(self, *enabled, value="ON"):
        rows = [f"{name}:BOOL={value if name in enabled else 'OFF'}" for name in self.options]
        rows.append("XR_XIR_PARANOID:BOOL=ON")
        self.binary.with_name("CMakeCache.txt").write_text("\n".join(rows) + "\n", encoding="utf-8")

    def test_each_sanitizer_extends_the_build_limit(self):
        for name in self.options:
            for value in ("ON", "TRUE", "1"):
                with self.subTest(name=name, value=value):
                    self.configure(name, value=value)
                    self.assertEqual(native_build_seconds(self.binary), 120)

    def test_ordinary_and_paranoid_trees_keep_the_product_limit(self):
        self.configure()
        self.assertEqual(native_build_seconds(self.binary), 30)
        self.assertEqual(native_build_seconds(self.binary, 12.5), 12.5)
        self.assertEqual(native_build_seconds(self.binary, MODULE_BUILD_SECONDS), 120)

    def test_a_binary_outside_a_build_tree_keeps_the_product_limit(self):
        self.assertEqual(native_build_seconds(self.binary), 30)


if __name__ == "__main__":
    unittest.main()
