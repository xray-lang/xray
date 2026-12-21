"""Keep both historical compilers on a common input set."""
from pathlib import Path
import tempfile
import unittest

import verify_baseline_equivalence as audit


class EquivalenceTest(unittest.TestCase):
    def test_full_inputs(self):
        root = Path(__file__).resolve().parents[1]
        with tempfile.TemporaryDirectory() as temp:
            cases = list(audit.inputs(root, Path(temp)))
            self.assertEqual(len({r[0] for r in cases}), len(cases))
            self.assertEqual({r[1] for r in cases},
                             {"demos", "bench", "families", "import", "contract", "grid", "cost"})
            self.assertEqual(sum(r[1] == "grid" for r in cases), 34)
            self.assertEqual(sum(r[1] == "cost" for r in cases), 11)
            self.assertTrue(all(r[3].is_file() for r in cases))

    def test_checkout_paths(self):
        root = Path("original")
        self.assertEqual(audit.canonical(b"original/stdlib/math.xr", root), b"<stdlib>/math.xr")
        self.assertEqual(audit.canonical(b"original/demo.xr", root), b"original/demo.xr")
        self.assertNotEqual(audit.canonical(b"original/stdlib/a.xr", root),
                            audit.canonical(b"original/stdlib/b.xr", root))

    def test_changes_and_rejections(self):
        result = dict(generated="source", text=254)
        rejection = dict(rejected="message", diagnostic="error")
        self.assertEqual(audit.verdict("contract", result, result), "match")
        self.assertEqual(audit.verdict("contract", rejection, rejection), "same rejection")
        for group in ["grid", "cost"]:
            self.assertEqual(audit.verdict(group, rejection, rejection), "unexpected rejection")
        for left, right in [(rejection, result), (result, rejection), (rejection, dict(rejection, diagnostic="new"))]:
            self.assertEqual(audit.verdict("contract", left, right), "unexpected rejection")
        for change in [dict(text=255), dict(text=253), dict(generated="other"), dict(failure="timeout")]:
            self.assertNotEqual(audit.verdict("bench", result, dict(result, **change)), "match")

    def test_distinct_pinned_revisions(self):
        self.assertNotEqual(audit.ORIGINAL, audit.ADJUSTED)
        workflow = Path(__file__).resolve().parents[1] / ".github/workflows/baseline-equivalence.yml"
        for revision in (audit.ORIGINAL, audit.ADJUSTED):
            self.assertRegex(revision, r"^[a-f0-9]{40}$")
            self.assertIn("ref: " + revision, workflow.read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
