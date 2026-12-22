"""Check that the CI shards hold every registered test once."""

from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
import verify_current_build as verify


class Shards(unittest.TestCase):
    def test_shards_are_disjoint_and_complete(self):
        names = [f"test_{index}" for index in range(23)] + sorted(verify.NESTED_BUILDS)
        for count in (1, 2, 5, 30):
            shards = [verify.shard_tests(names, index, count) for index in range(1, count + 1)]
            self.assertEqual(sorted(name for shard in shards for name in shard),
                             sorted(set(names) - verify.NESTED_BUILDS))
            self.assertLessEqual(max(map(len, shards)) - min(map(len, shards)), 1)

    def test_only_unexpected_failures_are_printed(self):
        case = '<testcase name="{0}" time="1.5"><failure/><system-out>output of {0}</system-out></testcase>'
        with tempfile.TemporaryDirectory(prefix="xray_verify_") as folder:
            junit = Path(folder) / "current.xml"
            junit.write_text("<testsuite>" + "".join(map(case.format, ("known", "new", "suite")))
                             + '<testcase name="fixed"/></testsuite>', encoding="utf-8")
            printed = StringIO()
            with redirect_stdout(printed):
                verify.report_failures(junit, ["new failure: new", "new failure: suite::case", "now passes: fixed"])
        self.assertIn("Failed test: new (1.50 s)\n  output of new", printed.getvalue())
        self.assertIn("output of suite", printed.getvalue())
        self.assertNotIn("known", printed.getvalue())
        self.assertNotIn("fixed", printed.getvalue())


if __name__ == "__main__":
    unittest.main()
