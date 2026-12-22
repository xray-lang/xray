"""Check that every OS source file a build rule names exists on both platforms.

A rule spells most of these names with a variable, so a file only the other
platform compiles looks unreferenced and its absence breaks that build alone."""

from pathlib import Path
import re
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[2]
VARIABLE = re.compile(r"os/\$\{(\w+)\}/(\w+?)_\$\{\1\}\.c\b")
LITERAL = re.compile(r"os/((?:unix|win)/\w+\.c)\b")


class PlatformSources(unittest.TestCase):
    def test_every_named_source_exists(self):
        listed = subprocess.run(["git", "-C", str(ROOT), "ls-files", "*CMakeLists.txt", "*.cmake"],
                                capture_output=True, check=True, encoding="utf-8",
                                errors="strict").stdout.split()
        named = {}
        for path in listed:
            text = (ROOT / path).read_text(encoding="utf-8")
            for _, stem in VARIABLE.findall(text):
                for system in ("unix", "win"):
                    named.setdefault(f"{system}/{stem}_{system}.c", path)
            for source in LITERAL.findall(text):
                named.setdefault(source, path)
        self.assertGreater(len(named), 40)
        missing = {source: path for source, path in named.items() if not (ROOT / "src/os" / source).is_file()}
        self.assertEqual(missing, {})


if __name__ == "__main__":
    unittest.main()
