#!/usr/bin/env python3
# xray - Lightweight typed scripting with native concurrency
# https://www.xray-lang.org
# Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
# Licensed under the MIT License
"""The comparison of checked code finds the function that changed, and only it."""
import sys
import tempfile
import unittest
from pathlib import Path

TOOL, ROOT = Path(sys.argv.pop(1)).resolve(), Path(sys.argv.pop(1)).resolve()
sys.path.insert(0, str(ROOT / "scripts"))
import compare_checked_code as compare  # noqa: E402

PROGRAM = """fn first(a: i64) -> i64 { return a + 1 }
fn second(a: i64) -> i64 { return a + %d }
print(first(1), second(2))
"""


class RealTool(unittest.TestCase):
    def programs(self, directory: str, texts: dict[str, str]) -> dict[str, compare.Program]:
        paths = []
        for name, text in texts.items():
            path = Path(directory) / name
            path.write_text(text, encoding="utf-8")
            paths.append(str(path))
        return compare.run(TOOL, ROOT, paths, 2)

    def test_one_changed_function_is_named_and_the_others_are_the_same(self):
        with tempfile.TemporaryDirectory() as directory:
            before = self.programs(directory, {"a.xr": PROGRAM % 2, "b.xr": PROGRAM % 7})
            after = self.programs(directory, {"a.xr": PROGRAM % 3, "b.xr": PROGRAM % 7})
        counts, lines = compare.compare(before, after)
        self.assertEqual(counts["accepted programs"], 2)
        self.assertEqual(counts["same accepted programs"], 1)
        self.assertEqual(counts["functions"] - counts["same functions"], 1)
        self.assertEqual(len(lines), 1)
        self.assertRegex(lines[0], r"a\.xr: \d+ of \d+ functions are the same: second$")

    def test_a_refusal_is_compared_by_its_place_and_message(self):
        with tempfile.TemporaryDirectory() as directory:
            before = self.programs(directory, {"a.xr": "const n: i64 = \"text\"\n", "c.xr": "print(missing)\n"})
            after = self.programs(directory, {"a.xr": "\nconst n: i64 = \"text\"\n", "c.xr": "print(missing)\n"})
        counts, lines = compare.compare(before, after)
        self.assertEqual(counts["refused programs"], 2)
        self.assertEqual(counts["same refused programs"], 1)
        self.assertEqual(len(lines), 1)
        self.assertIn("a.xr: refused ", lines[0])

    def test_code_at_another_place_is_a_difference(self):
        with tempfile.TemporaryDirectory() as directory:
            before = self.programs(directory, {"a.xr": PROGRAM % 2})
            after = self.programs(directory, {"a.xr": "\n" + PROGRAM % 2})
        counts, lines = compare.compare(before, after)
        self.assertEqual(counts["same functions"], counts["functions"])
        self.assertEqual(counts["same accepted programs"], 0)
        self.assertRegex(lines[0], r"a\.xr: the code is the same, the places")

    def test_a_program_that_becomes_refused_counts_as_lost(self):
        with tempfile.TemporaryDirectory() as directory:
            before = self.programs(directory, {"a.xr": PROGRAM % 2})
            after = self.programs(directory, {"a.xr": "print(missing)\n"})
        counts, lines = compare.compare(before, after)
        self.assertEqual((counts["accepted programs"], counts["same accepted programs"]), (1, 0))
        self.assertEqual(counts["same functions"], 0)
        self.assertRegex(lines[0], r"accepted .* -> refused ")


class Counting(unittest.TestCase):
    def test_functions_with_one_name_count_as_often_as_they_occur(self):
        before = compare.Program("accepted 1", [("f", "a"), ("f", "a"), ("g", "b")])
        after = compare.Program("accepted 2", [("f", "a"), ("g", "b"), ("h", "c")])
        self.assertEqual(compare.same_functions(before, after), (2, 3, ["f -> h"]))

    def test_a_program_that_only_one_side_answers_is_a_difference(self):
        counts, lines = compare.compare({}, {"a.xr": compare.Program("accepted 1", [("f", "a")])})
        self.assertEqual(counts["same functions"], 0)
        self.assertEqual(lines, ["a.xr: not parsed -> accepted 1"])

    def test_a_tool_that_stops_early_is_an_error(self):
        with self.assertRaises(RuntimeError):
            compare.run(Path(sys.executable), ROOT, ["a.xr"], 1)


if __name__ == "__main__":
    unittest.main()
