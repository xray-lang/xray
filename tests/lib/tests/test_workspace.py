"""A scratch folder goes away on every exit, unless KEEP_TMP keeps it."""

import os
import unittest
from pathlib import Path

from _support import bootstrap_xraytest

bootstrap_xraytest()
from xraytest import workspace  # noqa: E402


class WorkspaceTest(unittest.TestCase):
    def test_directory_removed_on_normal_exit(self):
        seen = {}
        with workspace.Workspace("t") as ws:
            seen["root"] = ws.root
            self.assertTrue(ws.root.is_dir())
        self.assertFalse(seen["root"].exists())

    def test_directory_removed_on_exception(self):
        seen = {}
        with self.assertRaises(RuntimeError):
            with workspace.Workspace("t") as ws:
                seen["root"] = ws.root
                raise RuntimeError("boom")
        self.assertFalse(seen["root"].exists())

    def test_keep_preserves_directory(self):
        import shutil

        seen = {}
        try:
            with workspace.Workspace("t", keep=True) as ws:
                seen["root"] = ws.root
            self.assertTrue(seen["root"].is_dir())
        finally:
            # keep=True intentionally leaves the tree; the test owns cleanup so
            # it does not litter the temp dir on the way out.
            if "root" in seen:
                shutil.rmtree(seen["root"], ignore_errors=True)

    def test_write_and_read_back(self):
        with workspace.Workspace("t") as ws:
            p = ws.write("a/b.txt", "content")
            self.assertEqual(p.read_text(encoding="utf-8"), "content")
            self.assertTrue(str(p).endswith("b.txt"))

    def test_use_outside_context_raises(self):
        ws = workspace.Workspace("t")
        with self.assertRaises(RuntimeError):
            _ = ws.root


if __name__ == "__main__":
    unittest.main()
