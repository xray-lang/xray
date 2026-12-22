"""Keep every script readable by the oldest interpreter CI runs, Python 3.11.

Python 3.12 lets an f-string reuse its own quotes inside a replacement field.
Older interpreters reject the whole file, and only on the hosts that have them.
"""

import io
import subprocess
import tokenize
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]


def reused_quotes(text: str) -> "list[int]":
    """Lines where a string inside an f-string field repeats the outer quote."""
    start = getattr(tokenize, "FSTRING_START", None)
    if start is None:
        # This interpreter has the old grammar: compiling is the check.
        compile(text, "<script>", "exec")
        return []
    lines, open_quotes = [], []
    for token in tokenize.generate_tokens(io.StringIO(text).readline):
        if token.type in (start, tokenize.STRING):
            quote = token.string.lstrip("rRbBfFuUtT")
            quote = quote[:3] if quote[:3] in ('"""', "'''") else quote[:1]
            if quote in open_quotes:
                lines.append(token.start[0])
            if token.type == start:
                open_quotes.append(quote)
        elif token.type == tokenize.FSTRING_END:
            open_quotes.pop()
    return lines


class PythonFloorTest(unittest.TestCase):
    def test_reused_quote_is_reported(self):
        if not hasattr(tokenize, "FSTRING_START"):
            self.skipTest("this interpreter rejects the form itself")
        self.assertEqual(reused_quotes('x = f"{a["k"]}"\n'), [1])
        self.assertEqual(reused_quotes("x = f\"{a['k']}\"\n"), [])

    def test_every_script_parses_on_the_oldest_interpreter(self):
        listed = subprocess.run(["git", "ls-files", "-z", "*.py"], cwd=ROOT,
                                capture_output=True, check=True).stdout.decode("utf-8")
        files = [ROOT / name for name in listed.split("\0") if name]
        self.assertGreater(len(files), 100)
        found = [f"{path.relative_to(ROOT)}:{line}" for path in files if path.is_file()
                 for line in reused_quotes(path.read_text(encoding="utf-8"))]
        self.assertEqual(found, [])


if __name__ == "__main__":
    unittest.main()
