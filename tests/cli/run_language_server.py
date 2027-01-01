"""Use the language server as an editor does: start `xray lsp`, open files, ask, edit, leave."""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from language_client import CANCELLED, Editor, path_of, position, units
from language_programs import (CALL, FIXES, GARDEN, GARDEN_FILE, HINTS, LOOP, NAMES, OFFERS, PARTS, PROGRAMS, SCOPES, SLIPS, TYPE,
                               TYPES, UNFIXED, USED, WORDS)

ROOT = Path(__file__).resolve().parents[2]
XRAY = Path()
REFUSED = -32803
NATIVE = "tests/fixtures/lir_cli/stack_depth"  # A project with C code

SHAPES = '''/// Something with an area.
export interface Shape {
    area() -> f64
}
export struct Square implements Shape {
    side: f64
    area() -> f64 { return this.side * this.side }
}
export fn twice(n: i64) -> i64 {
    return n * 2
}
'''
MAIN = '''import { twice, Square } from "./lib/shapes"
import math
// 中文 😀 comment
fn show(label: string, n: i64) -> i64 {
    print("${label} 😀 ${twice(n)}")
    return n
}
const sq = Square{side: 2.0}
print(sq.area(), math.abs(-3.0))
print("中😀", show("中", twice(2)))
'''
OTHER = 'import { twice } from "./lib/shapes"\nprint(twice(5))\n'
TWICE = "export fn twice(n: i64) -> i64"

class LanguageServer(unittest.TestCase):
    def setUp(self) -> None:
        folder = tempfile.TemporaryDirectory(prefix="xray-language-server-")
        self.addCleanup(folder.cleanup)
        self.work = Path(folder.name).resolve() / "work"
        self.root = Path(folder.name).resolve() / "root"
        self.scratch = Path(folder.name).resolve() / "scratch"
        for directory in (self.work, self.root / "lib", self.scratch):
            directory.mkdir(parents=True)
        scratch = str(self.scratch)
        self.environment = dict(os.environ, NO_COLOR="1", XRAY_STDLIB_PATH=str(ROOT / "stdlib"),
                                TMPDIR=scratch, TEMP=scratch, TMP=scratch)
        self.environment.pop("XRAY_LSP_LOG", None)
        self.shapes = self.write("lib/shapes.xr", SHAPES)
        self.main = self.write("main.xr", MAIN)
        self.other = self.write("other.xr", OTHER)

    def write(self, name: str, text: str) -> Path:
        path = self.root / name
        path.write_bytes(text.encode("utf-8"))
        return path

    def launch(self, capabilities: dict | None = None) -> Editor:
        editor = Editor(XRAY, [self.root], self.work, self.environment, capabilities)
        self.addCleanup(editor.discard)
        return editor

    def editor(self, *opened: Path) -> Editor:
        editor = self.launch()
        editor.start()
        for path in opened:
            editor.open(path)
        return editor

    def leave(self, editor: Editor) -> None:
        self.assertEqual(editor.stop(), 0, editor.said())
        self.assertEqual((self.work / "stderr.txt").read_text(encoding="utf-8"), "")

    # Places are words of a text: `at` is where a word starts, `span` covers it.

    def text(self, path: Path) -> str:
        return path.read_text(encoding="utf-8")

    def span(self, path: Path, context: str, word: str | None = None) -> dict:
        text = self.text(path)
        self.assertEqual(text.count(context), 1, context)
        start = text.index(context) + (context.index(word) if word else 0)
        return {"start": position(text, start), "end": position(text, start + len(word or context))}

    def at(self, path: Path, context: str, word: str | None = None) -> dict:
        return {"textDocument": {"uri": path.as_uri()}, "position": self.span(path, context, word)["start"]}

    def assert_places(self, found: list[dict], *expected: tuple[Path, str, str]) -> None:
        places = [(path_of(item["uri"]), item["range"]) for item in found]
        wanted = [(path, self.span(path, context, word)) for path, context, word in expected]
        key = lambda place: (str(place[0]), place[1]["start"]["line"], place[1]["start"]["character"])
        self.assertEqual(sorted(places, key=key), sorted(wanted, key=key))

    # The session

    def test_announces_what_it_answers(self) -> None:
        editor = self.launch()
        self.assertEqual(editor.reply("textDocument/hover", **self.at(self.main, "twice(n)"))["error"]["code"], -32002)
        result = editor.start()
        self.assertEqual(result["serverInfo"]["name"], "xray-lsp")
        offered = result["capabilities"]
        self.assertEqual(offered["positionEncoding"], "utf-16")
        self.assertEqual(offered["textDocumentSync"], {"openClose": True, "change": 2})
        self.assertEqual({name for name in offered if name.endswith("Provider")}, {
            "hoverProvider", "definitionProvider", "referencesProvider", "documentHighlightProvider",
            "documentSymbolProvider", "workspaceSymbolProvider", "signatureHelpProvider", "renameProvider",
            "semanticTokensProvider", "codeLensProvider", "documentLinkProvider", "foldingRangeProvider",
            "selectionRangeProvider", "callHierarchyProvider", "typeHierarchyProvider",
            "documentFormattingProvider", "documentOnTypeFormattingProvider", "completionProvider", "inlayHintProvider",
            "codeActionProvider"})
        self.assertEqual(offered["completionProvider"], {"triggerCharacters": ["."]})
        self.assertEqual(offered["codeActionProvider"], {"codeActionKinds": ["quickfix"]})
        self.assertEqual(editor.reply("textDocument/nothing")["error"]["code"], -32601)
        self.leave(editor)
        # A client that takes only commands gets no edits
        editor = self.launch(capabilities={})
        self.assertNotIn("codeActionProvider", editor.start()["capabilities"])
        self.assertEqual(self.fixes(editor, self.main, error=True)["code"], -32601)
        self.leave(editor)

    def test_leaves_with_the_client(self) -> None:
        hover = self.at(self.main, "twice(n)")
        with self.subTest("exit without shutdown"):
            editor = self.editor(self.main)
            editor.tell("exit")
            self.assertEqual(editor.ended(), 1)
        with self.subTest("end of the input in the middle of the work"):
            editor = self.editor(self.main, self.shapes)
            editor.write(*(editor.request("textDocument/hover", **hover) for _ in range(20)))
            editor.process.stdin.close()
            self.assertEqual(editor.ended(), 1)
        with self.subTest("end of the input inside a message"):
            editor = self.editor(self.main)
            editor.process.stdin.write(b"Content-Length: 50\r\n\r\n{")
            editor.process.stdin.close()
            self.assertEqual(editor.ended(), 1)
        with self.subTest("no request after shutdown"):
            editor = self.editor(self.main)
            self.assertIsNone(editor.ask("shutdown"))
            self.assertEqual(editor.reply("textDocument/hover", **hover)["error"]["code"], -32600)
            editor.tell("exit")
            self.assertEqual(editor.ended(), 0)

    def test_writes_a_log_only_when_asked(self) -> None:
        editor = self.editor(self.main)
        editor.checked(self.main, [])
        self.leave(editor)
        self.assertEqual(sorted(path.name for path in self.work.iterdir()), ["stderr.txt"])
        self.assertEqual(list(self.scratch.iterdir()), [])
        log = self.work / "日志.txt"
        self.environment["XRAY_LSP_LOG"] = str(log)
        editor = self.editor(self.main)
        editor.checked(self.main, [])
        self.leave(editor)
        self.assertIn("The session ended in order", log.read_text(encoding="utf-8"))

    # Diagnostics

    def test_diagnostics(self) -> None:
        self.write("lib/shapes.xr", SHAPES.replace("return n * 2", 'return "中" + n'))
        editor = self.editor(self.main)
        editor.checked(self.main, [])
        editor.checked(self.shapes, ["E0"])  # Not open, but a part of the program
        mistake = editor.diagnostics[self.shapes][0]
        self.assertEqual((mistake["severity"], mistake["range"]["start"]["line"]), (1, 9), mistake)
        editor.open(self.shapes, SHAPES)
        editor.checked(self.shapes, [])
        editor.edit(self.main, 'print("中😀", show(', 'print("中😀", shw(')
        editor.checked(self.main, ["E"])
        start = editor.diagnostics[self.main][0]["range"]["start"]
        self.assertEqual(start, {"line": 9, "character": units('print("中😀", ')})
        editor.edit(self.main, "shw(", "show(")
        editor.checked(self.main, [])
        editor.close(self.shapes)  # The file with the mistake counts again
        editor.checked(self.shapes, ["E0"])
        editor.close(self.main)    # Now no program is left
        editor.checked(self.shapes, [])
        self.leave(editor)

    def test_files_that_import_each_other(self) -> None:
        ping = self.write("ping.xr", "export const PING = 1\nfn show() { print(PING) }\n")
        pong = self.write("pong.xr", 'import { PING } from "./ping"\nexport const PONG: i64 = PING\n')
        editor = self.editor(ping, pong)
        editor.checked(pong, [])
        editor.edit(ping, "PING = 1", 'PING = "one"')
        editor.checked(pong, ["E"])
        editor.edit(ping, "fn show() { print(PING) }", 'import { PONG } from "./pong"')
        for path in (ping, pong):
            editor.checked(path, ["E0504: circular dependency: "])
        editor.edit(ping, 'PING = "one"', "PING = 1")
        editor.edit(ping, 'import { PONG } from "./pong"', "fn show() { print(PING) }")
        for path in (ping, pong):
            editor.checked(path, [])
        self.leave(editor)

    def test_edits_overtake_older_results(self) -> None:
        editor = self.editor(self.main)
        names = ["twice", *(f"unknown{i}" for i in range(40)), "twice"]
        for old, new in zip(names, names[1:]):
            # A question between two edits lets the server answer while the texts change.
            editor.write(editor.replace(self.main, f"${{{old}(n)}}", f"${{{new}(n)}}"),
                         editor.request("textDocument/hover", **self.at(self.main, "show(label", "label")))
        last = editor.versions[self.main]
        editor.until(lambda: editor.published and editor.published[-1].get("version") == last, "the last diagnostics")
        self.assertEqual(editor.diagnostics[self.main], [])
        versions = [item["version"] for item in editor.published if path_of(item["uri"]) == self.main]
        self.assertEqual(versions, sorted(versions))
        editor.until(lambda: len(editor.answers) == len(names) - 1, "an answer to every question")
        for reply in editor.answers.values():
            self.assertTrue("result" in reply or reply["error"]["code"] in (CANCELLED, -32801), reply)
        self.leave(editor)

    def test_cancelled_requests_have_an_answer(self) -> None:
        editor = self.editor(self.main, self.shapes)
        where = self.at(self.shapes, "fn twice", "twice")
        expected = editor.ask("textDocument/references", **where, context={"includeDeclaration": False})
        # Whether a question is cancelled in time is a race, which the client wins in the end.
        cancelled = 0
        for _ in range(200):
            asked = [editor.request("textDocument/references", **where, context={"includeDeclaration": False})
                     for _ in range(10)]
            editor.write(*asked, *({"method": "$/cancelRequest", "params": {"id": item["id"]}} for item in asked))
            for item in asked:
                reply = editor.answer(item)
                if "error" in reply:
                    self.assertEqual(reply["error"]["code"], CANCELLED)
                    cancelled += 1
                else:
                    self.assertEqual(reply["result"], expected)
            if cancelled:
                break
        self.assertTrue(cancelled)
        self.assertEqual(editor.ask("textDocument/references", **where, context={"includeDeclaration": False}), expected)
        self.leave(editor)

    # Questions about the meaning

    def test_hover_definition_and_signature(self) -> None:
        editor = self.editor(self.main)
        hover = lambda *place: editor.ask("textDocument/hover", **self.at(*place))
        self.assertEqual(hover(self.main, "twice(n)")["contents"]["value"], TWICE)
        self.assertEqual(hover(self.main, "math.abs", "abs")["contents"]["value"], "export fn abs(x: f64) -> f64")
        self.assertIsNone(hover(self.main, "中文"))
        definition = lambda *place: editor.ask("textDocument/definition", **self.at(*place))
        self.assert_places([definition(self.main, "twice(n)")], (self.shapes, "fn twice", "twice"))
        self.assert_places([definition(self.main, 'show("中"', "show")], (self.main, "fn show", "show"))
        self.assert_places([definition(self.main, "side: 2.0", "side")], (self.shapes, "side: f64", "side"))
        self.assertEqual(path_of(definition(self.main, "math.abs", "abs")["uri"]), ROOT / "stdlib/math/math.xr")
        # Behind the characters that take three bytes or two units
        help_ = editor.ask("textDocument/signatureHelp", **self.at(self.main, ", twice(2)", "twice"))
        self.assertEqual(help_["signatures"][0]["label"], "fn show(label: string, n: i64) -> i64")
        self.assertEqual(help_["activeParameter"], 1)
        help_ = editor.ask("textDocument/signatureHelp", **self.at(self.main, "twice(2)", "2"))
        self.assertEqual((help_["signatures"][0]["label"], help_["activeParameter"]), (TWICE.removeprefix("export "), 0))
        # A name without a meaning has no answer, and the editor asks by itself: no error
        editor.edit(self.main, "return n\n", "return m\n")
        self.assertIsNone(hover(self.main, "return n\n", "n\n"))
        self.assertEqual(hover(self.main, "twice(n)")["contents"]["value"], TWICE)
        self.leave(editor)

    def test_a_mistake_leaves_the_other_names(self) -> None:
        for path in (self.shapes, self.main, self.other):
            path.unlink()
        parts, names = self.write("lib/parts.xr", PARTS), self.write("names.xr", NAMES)
        editor = self.editor(parts, names)
        total, others = self.at(names, "total = 0", "total"), [self.at(parts, "class Shape", "Shape"), self.at(parts, "limit")]
        home = total["position"]["line"]

        def meaning(line: int) -> tuple:
            """What the tokens are, and where three names stand, without the line of the mistake."""
            move = lambda number: number - (number > line)
            total["position"]["line"] = home + (home >= line)
            data = editor.ask("textDocument/semanticTokens/full", textDocument={"uri": names.as_uri()})["data"]
            tokens = [(move(at), *token) for at, *token in self.tokens(data) if at != line]
            places = []
            for where in (total, *others):
                found = editor.ask("textDocument/references", **where, context={"includeDeclaration": True})
                starts = [(path_of(item["uri"]), item["range"]["start"]) for item in found]
                places.append(sorted((str(path), at["line"] if path == parts else move(at["line"]), at["character"])
                                     for path, at in starts if path == parts or at["line"] != line))
            return tokens, places

        known = meaning(len(NAMES))
        for before, slip in SLIPS:
            with self.subTest(slip=slip, before=before.splitlines()[0]):
                editor.edit(names, before, slip + "\n" + before)
                try:
                    self.assertEqual(meaning(NAMES[:NAMES.index(before)].count("\n")), known)
                finally:
                    editor.edit(names, slip + "\n" + before, before)
        self.assertEqual(meaning(len(NAMES)), known)
        self.leave(editor)

    def test_hover_writes_types_as_the_language_does(self) -> None:
        path = self.write("types.xr", TYPES)
        editor = self.editor(path)
        editor.checked(path, [])
        for line in TYPES.splitlines():
            if "  // " not in line:
                continue
            code, shown = line.split("  // ")
            name = re.search(r"(?<=\.)\w+(?=\()|(?:fn|class|interface|enum|var|const) (\w+)", code)
            start = name.start(1) if name[1] else name.start()
            found = editor.ask("textDocument/hover", textDocument={"uri": path.as_uri()},
                               position=position(TYPES, TYPES.index(line) + start))
            self.assertEqual(found and found["contents"]["value"], shown, line)
        help_ = editor.ask("textDocument/signatureHelp", **self.at(path, "list.map(fn", "fn"))
        self.assertEqual(help_["signatures"][0]["label"], "fn map(callback: fn(i64) -> i64) -> Array<i64>")
        help_ = editor.ask("textDocument/signatureHelp", **self.at(path, "try! JSON", "JSON"))
        self.assertEqual(help_["signatures"][0]["label"], "fn kindOf(value: JSON.Value) -> string")
        for context, shown in (("Channel<i64>", "type Channel<T>"), ("Copyable> {", "interface Copyable"),
                               ("print(list.map", "fn print(...values) -> ()"), ("JSON.kindOf", "namespace JSON")):
            found = editor.ask("textDocument/hover", **self.at(path, context))
            self.assertEqual(found and found["contents"]["value"], shown)
        self.leave(editor)

    def test_diagnostics_are_those_of_the_checker(self) -> None:
        """What a check of the file says, at the same places: nothing more for an editor."""
        for name, (text, mistakes) in PROGRAMS.items():
            with self.subTest(program=name):
                path = self.write(f"{name}.xr", text)
                checked = subprocess.run([str(XRAY), "check", str(path)], capture_output=True, encoding="utf-8", errors="strict",
                                         env=self.environment, cwd=self.work)
                self.assertEqual(checked.returncode, 1 if mistakes else 0, checked.stderr)
                editor = self.editor(path)
                editor.checked(path, [message for _, _, message in mistakes])
                for item, (begin, covered, message) in zip(editor.diagnostics[path], mistakes):
                    start = self.span(path, begin)["start"]
                    self.assertIn(f":{start['line'] + 1}:", checked.stderr)
                    self.assertIn(message, checked.stderr)
                    self.assertTrue(begin.startswith(covered))
                    end = position(text, text.index(begin) + len(covered))
                    self.assertEqual(item["range"], {"start": start, "end": end})
                self.leave(editor)

    def test_project_with_a_native_package(self) -> None:
        fixture = ROOT / NATIVE
        editor = Editor(XRAY, [fixture], self.work, self.environment)
        self.addCleanup(editor.discard)
        editor.start()
        path = (fixture / "main.xr").resolve()
        editor.open(path)
        editor.checked(path, [])
        self.leave(editor)

    def test_references_of_the_whole_project(self) -> None:
        editor = self.editor(self.shapes)  # The files with the uses are not open
        uses = [(self.main, "{ twice,", "twice"), (self.main, "${twice(n)", "twice"), (self.main, "twice(2)", "twice"),
                (self.other, "{ twice }", "twice"), (self.other, "twice(5)", "twice")]
        where = self.at(self.shapes, "fn twice", "twice")
        found = editor.ask("textDocument/references", **where, context={"includeDeclaration": True})
        self.assert_places(found, *uses, (self.shapes, "fn twice", "twice"))
        found = editor.ask("textDocument/references", **where, context={"includeDeclaration": False})
        self.assert_places(found, *uses)
        marks = editor.ask("textDocument/documentHighlight", **self.at(self.shapes, "return n * 2", "n *"))
        self.assertEqual(sorted(mark["range"]["start"]["line"] for mark in marks), [8, 9])
        self.leave(editor)

    def test_rename(self) -> None:
        editor = self.editor(self.shapes, self.main)
        where = self.at(self.shapes, "fn twice", "twice")
        self.assertEqual(editor.ask("textDocument/prepareRename", **where),
                         {"range": self.span(self.shapes, "fn twice", "twice"), "placeholder": "twice"})
        self.assertIsNone(editor.ask("textDocument/prepareRename", **self.at(self.main, "中文")))
        self.assertEqual(self.renamed(editor, where, "double"), {
            self.shapes: SHAPES.replace("twice", "double"),
            self.main: MAIN.replace("{ twice,", "{ double as twice,"),
            self.other: OTHER.replace("{ twice }", "{ double as twice }")})
        where = self.at(self.main, "side: 2.0", "side")
        self.assertEqual(self.renamed(editor, where, "edge"),
                         {self.shapes: SHAPES.replace("side", "edge"), self.main: MAIN.replace("side", "edge")})
        where = self.at(self.main, "label: string", "label")
        self.assertEqual(self.renamed(editor, where, "标题"), {self.main: MAIN.replace("label", "标题")})
        for name in ("n", "if", "1x"):
            reply = editor.reply("textDocument/rename", **where, newName=name)
            self.assertEqual(reply["error"]["code"], REFUSED, (name, reply))
        self.leave(editor)

    def test_rename_of_words_with_two_meanings(self) -> None:
        text = ("import time\nimport { twice } from \"./lib/shapes\"\nenum Found { At { place: i64 }, Nowhere }\n"
                "class Seeker {\n    left: i64\n    init(left: i64) { this.left = left }\n"
                "    seek() -> Found { return this.left > 0 ? Found.At{place: twice(this.left)} : Found.Nowhere }\n}\n"
                "match (Seeker(time.now() > 0 ? 1 : 0).seek()) {\n    Found.At { place } => print(place),\n"
                "    Found.Nowhere => print(\"none\"),\n}\n")
        seeker = self.write("seeker.xr", text)
        editor = self.editor(seeker)
        editor.checked(seeker, [])
        for before, word, edited in (
                ("import time", "time", text.replace("import time", "import time as other").replace("time.now", "other.now")),
                ("{ twice }", "twice", None), (": twice(", "twice", text.replace(
                    "{ twice }", "{ twice as other }").replace(": twice(", ": other(")),
                ("{ place }", "place", text.replace("At { place: i64", "At { other: i64").replace(
                    "{place: twice", "{other: twice").replace("{ place }", "{ other: place }")),
                ("print(place)", "place", text.replace("{ place }", "{ place: other }").replace("print(place)", "print(other)"))):
            with self.subTest(before=before, word=word):
                changed = self.renamed(editor, self.at(seeker, before, word), "other")[seeker]
                self.assertEqual(changed, edited or text.replace("{ twice }", "{ other as twice }"))
        # What another project declares, and words of the language
        for before, word in (("print(place)", "print"), ("time.now", "now"), ("this.left =", "this"), ("init(left", "init")):
            self.assertIsNone(editor.ask("textDocument/prepareRename", **self.at(seeker, before, word)), word)
            reply = editor.reply("textDocument/rename", **self.at(seeker, before, word), newName="other")
            self.assertEqual(reply.get("error", {}).get("code"), REFUSED, (word, reply))
        self.leave(editor)

    def test_rename_with_mistakes(self) -> None:
        editor = self.editor(self.shapes, self.main)
        where = self.at(self.shapes, "fn twice", "twice")
        wrong = OTHER + 'var n: i64 = "中"\nlost(twice(1))\nprint(twice(2), "中" +)\n'
        broken = self.write("broken.xr", wrong.replace("print(twice(2)", "print(2"))
        self.assertEqual(self.renamed(editor, where, "double")[broken],
                         wrong.replace("{ twice }", "{ double as twice }").replace("print(twice(2)", "print(2"))
        # Where the old or the new name has no certain meaning. The file is not open, so the refusal says where
        for text, name, line in ((wrong, "double", 5), (wrong.replace("twice(2)", "2"), "lost", 4),
                                 (wrong.replace("twice(2)", "once(2)"), "once", 5),
                                 ('import { Square } from "./lib/shapes"\nprint(twice(1))\n', "double", 2),
                                 (OTHER + 'print("${twice(1)}" +)\n', "double", 3)):
            broken.write_text(text, encoding="utf-8")
            reply = editor.reply("textDocument/rename", **where, newName=name)
            self.assertEqual(reply.get("error", {}).get("code"), REFUSED, (text, name, reply))
            self.assertRegex(reply["error"]["message"], rf"broken\.xr:{line}: `{'twice' if name == 'double' else name}` ")
        broken.unlink()
        # A new mistake, which no name shows
        reply = editor.reply("textDocument/rename", **self.at(self.shapes, "side: f64", "side"), newName="area")
        self.assertEqual(reply["error"]["code"], REFUSED, reply)
        self.leave(editor)

    def test_methods_of_an_interface(self) -> None:
        """The method of an interface and those that implement it are one name."""
        more = self.write("more.xr", 'import { Shape } from "./lib/shapes"\nstruct Dot implements Shape { area() -> f64 { return 0.0 } }\n'
                                     "fn size<T: Shape>(of: T) -> f64 { return of.area() }\nprint(size(Dot{}))\n"
                                     "struct Text implements Stringable { toString() -> string { return \"\" } }\n")
        editor = self.editor(self.shapes, self.main, more)
        declared = [(self.shapes, "    area() -> f64\n", "area"), (self.shapes, "area() -> f64 {", "area"),
                    (more, "area() -> f64", "area")]
        places = [*declared, (self.main, "sq.area", "area"), (more, "of.area", "area")]
        for place in [*declared, places[3]]:  # A use leads to the users of the declaring files too
            found = editor.ask("textDocument/references", **self.at(*place), context={"includeDeclaration": True})
            self.assert_places(found, *places)
            self.assertEqual(self.renamed(editor, self.at(*place), "extent"), {
                path: re.sub(r"area\b(?!\.)", "extent", self.text(path)) for path in (self.shapes, self.main, more)})
        lenses = editor.ask("textDocument/codeLens", textDocument={"uri": self.shapes.as_uri()})
        self.assertEqual([lens["command"]["title"] for lens in lenses if lens["range"] == self.span(*declared[1])], ["2 references"])
        self.assert_places([editor.ask("textDocument/definition", **self.at(self.main, "sq.area", "area"))], declared[1])
        reply = editor.reply("textDocument/rename", **self.at(more, "toString"), newName="text")
        self.assertEqual(reply["error"]["code"], REFUSED, reply)
        self.assertIn("Stringable", reply["error"]["message"])
        self.leave(editor)

    def test_every_place_of_a_name(self) -> None:
        """Wherever a program may write a name, the name leads to its declaration,
        belongs to its references and changes with it."""
        for path in (self.shapes, self.main, self.other):
            path.unlink()
        parts, names = self.write("lib/parts.xr", PARTS), self.write("names.xr", NAMES)
        editor = self.editor(parts, names)
        editor.checked(names, [])
        places: dict[str, list[dict]] = {}
        for path in (parts, names):
            text = self.text(path)
            # A text holds names only where it writes a value into itself
            code = re.sub(r'"[^"]*"', lambda quoted: re.sub(r"(^|\})[^$]*", lambda plain: " " * len(plain[0]), quoted[0]), text)
            for word in re.finditer(r"[^\W\d]\w*", code):
                places.setdefault(word[0], []).append({"uri": path.as_uri(), "range": {
                    "start": position(text, word.start()), "end": position(text, word.end())}})
        # A call of a class runs its constructor
        made, constructor = self.span(names, "made = Ring", "Ring"), self.span(names, "init(centre", "init")
        for word in sorted(places.keys() - WORDS):
            declared, context = places[word][0], {"includeDeclaration": True}
            for place in places[word]:
                where = {"textDocument": {"uri": place["uri"]}, "position": place["range"]["start"]}
                with self.subTest(word=word, place=place):
                    found = editor.ask("textDocument/definition", **where)
                    self.assertEqual(found, declared if place["range"] != made else {**declared, "range": constructor})
                    self.assertEqual(editor.ask("textDocument/prepareRename", **where),
                                     {"range": place["range"], "placeholder": word})
            with self.subTest(word=word):  # Once from the last place
                order = lambda item: (item["uri"], item["range"]["start"]["line"], item["range"]["start"]["character"])
                self.assertEqual(sorted(editor.ask("textDocument/references", **where, context=context), key=order),
                                 sorted(places[word], key=order))
                self.assertIn(word, editor.ask("textDocument/hover", **where)["contents"]["value"])
        # Without an import, every place of a name changes
        for word in ("parts", "content", "blank", "links", "each", "step", "reason", "count", "left", "head", "again",
                     "got", "caught", "slots", "whole", "words"):
            where = {"textDocument": {"uri": names.as_uri()}, "position": places[word][0]["range"]["start"]}
            edits = self.renamed(editor, where, "changed")
            self.assertEqual({path: len(re.findall(r"\bchanged\b", text)) for path, text in edits.items()},
                             {names: len(places[word])}, word)
        self.leave(editor)

    # What can follow while somebody writes

    def project(self) -> tuple[Path, Path, Editor]:
        """The two files with a name for everything."""
        for path in (self.shapes, self.main, self.other):
            path.unlink()
        parts, names = self.write("lib/parts.xr", PARTS), self.write("names.xr", NAMES)
        return parts, names, self.editor(parts, names)

    def offered(self, editor: Editor, path: Path, before: str, line: str) -> dict[str, dict]:
        """What can stand at the last `|` of a line that is written in front of another one."""
        at = line.rindex("|")
        slip = line[:at] + line[at + 1:] + "\n"
        editor.edit(path, before, slip + before)
        text = editor.texts[path]
        found = editor.ask("textDocument/completion", textDocument={"uri": path.as_uri()},
                           position=position(text, text.index(slip + before) + at))
        editor.edit(path, slip + before, before)
        items = {item["label"]: item for item in found}
        self.assertEqual(len(items), len(found), "a name is there twice")
        return items

    def test_completion(self) -> None:
        _, names, editor = self.project()
        for before, line, expected in OFFERS:
            with self.subTest(line=line):
                self.assertEqual(sorted(self.offered(editor, names, before, line)), sorted(expected.split()))
        for before, line, expected, others in SCOPES:
            with self.subTest(line=line):
                found = self.offered(editor, names, before, line)
                self.assertEqual([word for word in expected.split() if word not in found], [])
                self.assertEqual([word for word in others.split() if word in found], [])
        # The nearest names come first, and every item says what it is
        found = self.offered(editor, names, LOOP, "    print(|")
        order = ["total", "made", "origin", "print", "match"]
        self.assertEqual(sorted(order, key=lambda word: found[word]["sortText"]), order)
        self.assertEqual(len({found[word]["sortText"] for word in order}), len(order))
        kinds = {"total": 6, "numbers": 6, "made": 21, "Ring": 7, "Level": 13, "sum": 3, "parts": 9, "print": 3, "match": 14}
        self.assertEqual({word: found[word]["kind"] for word in kinds}, kinds)
        self.assertEqual(found["made"]["detail"], "const made: Ring")
        self.assertNotIn("detail", found["match"])
        kinds = {"grow": 2, "links": 5}
        found = self.offered(editor, names, CALL, "made.|")
        self.assertEqual({word: found[word]["kind"] for word in kinds}, kinds)
        found = self.offered(editor, names, TYPE, "fn half<T: Named>(a: |) {}")
        kinds = {"T": 25, "Named": 8, "Copyable": 8, "Array": 22, "i64": 22}
        self.assertEqual({word: found[word]["kind"] for word in kinds}, kinds)
        self.assertEqual((found["Array"]["detail"], found["i64"]["detail"]), ("type Array<T>", "type i64"))
        self.leave(editor)

    def test_completion_agrees_with_the_meaning(self) -> None:
        """A word that means something is offered where it stands, and the item says what a hover says."""
        parts, names, editor = self.project()
        seen, silent = set(), set()
        for path, text in ((parts, PARTS), (names, NAMES)):
            for word in re.finditer(r"[^\W\d]\w*", text):
                where = {"textDocument": {"uri": path.as_uri()}, "position": position(text, word.start())}
                meaning = editor.ask("textDocument/hover", **where)
                declared = editor.ask("textDocument/definition", **where)
                if not meaning or (word[0], meaning["contents"]["value"]) in seen or (
                        declared and declared["uri"] == path.as_uri() and declared["range"]["start"] == where["position"]):
                    continue
                shown = meaning["contents"]["value"]
                seen.add((word[0], shown))
                items = {item["label"]: item for item in editor.ask("textDocument/completion", **where)}
                with self.subTest(word=word[0], line=text.count("\n", 0, word.start()) + 1):
                    if not items:  # A name that a later alternative of a pattern declares again
                        self.assertEqual(word[0], "whole")
                        continue
                    self.assertIn(word[0], items)
                    detail = items[word[0]].get("detail")
                    if detail is None:
                        silent.add(word[0])
                    elif shown.startswith(f"fn {word[0]}.init("):  # The call of a class
                        self.assertEqual(detail, f"class {word[0]}")
                    else:
                        self.assertEqual(detail, shown)
        self.assertGreater(len(seen), 70)
        # Its type follows from the function that is being written
        self.assertEqual(silent, {"again"})
        self.leave(editor)

    def test_completion_knows_the_language(self) -> None:
        """Of the names that the language declares, those that the checker accepts are offered."""
        declared = (ROOT / "stdlib/prelude/builtin_symbols.def").read_text(encoding="utf-8")
        arguments = lambda count: f"<{', '.join(['i64'] * int(count))}>" if int(count) else ""
        lines = [f"var it{number}: {name}{arguments(count)}" for number, (name, count) in enumerate(re.findall(
            r'^XR_BUILTIN_(?:PRELUDE_TYPE|TYPE|ENUM)\("(\w+)", +(\d)', declared, re.M))]
        lines += [f"fn use{number}<T: {name}>(it: T) {{}}" for number, name in enumerate(re.findall(
            r'^XR_BUILTIN_(?:IFACE|PREDICATE)\("(\w+)"', declared, re.M))]
        path = self.write("language.xr", "\n".join(lines))
        editor = self.editor(path)
        editor.until(lambda: editor.diagnostics.get(path), "the mistakes")
        unknown = {item["range"]["start"]["line"] for item in editor.diagnostics[path]
                   if item["message"].startswith("E0351: there is no ")}
        self.assertTrue(unknown)
        found = {item["label"] for item in editor.ask("textDocument/completion", textDocument={"uri": path.as_uri()},
                                                      position={"line": 0, "character": len("var it0: ")})}
        name = lambda line: re.search(r": (\w+)", line)[1]
        self.assertEqual({name(line) for line in lines if name(line) in found},
                         {name(line) for number, line in enumerate(lines) if number not in unknown})
        self.leave(editor)

    def renamed(self, editor: Editor, where: dict, name: str) -> dict[Path, str]:
        """The files after the edits, which say the version of the open ones."""
        texts = {}
        for change in editor.ask("textDocument/rename", **where, newName=name)["documentChanges"]:
            path = path_of(change["textDocument"]["uri"])
            self.assertEqual(change["textDocument"]["version"], editor.versions.get(path))
            self.assertNotIn(path, texts)
            texts[path] = self.applied(self.text(path), change["edits"])
        return texts

    def applied(self, text: str, edits: list[dict]) -> str:
        lines = text.splitlines(keepends=True) + [""]
        offset = lambda at: sum(map(units, lines[:at["line"]])) + at["character"]
        wide = text.encode("utf-16-le")
        for edit in sorted(edits, key=lambda item: offset(item["range"]["start"]), reverse=True):
            start, end = (2 * offset(edit["range"][side]) for side in ("start", "end"))
            wide = wide[:start] + edit["newText"].encode("utf-16-le") + wide[end:]
        return wide.decode("utf-16-le")

    def hinted(self, editor: Editor, path: Path, first: int = 0, last: int = 10000) -> str:
        """The text with the hints for some of its lines."""
        edits = []
        lines = {"start": {"line": first, "character": 0}, "end": {"line": last, "character": 0}}
        for hint in editor.ask("textDocument/inlayHint", textDocument={"uri": path.as_uri()}, range=lines) or []:
            self.assertEqual((hint["kind"], hint.get("paddingRight", False)), (2, True) if hint["label"][-1] == ":" else (1, False))
            label = hint["label"] + (" " if hint["kind"] == 2 else "")
            edits.append({"range": {"start": hint["position"], "end": hint["position"]}, "newText": f"«{label}»"})
        return self.applied(editor.texts[path], edits)

    def test_inlay_hints(self) -> None:
        path = self.write("hints.xr", re.sub("«.*?»", "", HINTS))
        editor = self.editor(path)
        self.assertEqual(self.hinted(editor, path), HINTS)
        editor.checked(path, [])
        lines = HINTS.splitlines(keepends=True)
        some = [line if 20 <= at < 24 else re.sub("«.*?»", "", line) for at, line in enumerate(lines)]
        self.assertEqual(self.hinted(editor, path, 20, 24), "".join(some))
        wish = lambda **hints: editor.tell("workspace/didChangeConfiguration", settings={"xray": {"inlayHints": hints}})
        wish(types=False)
        self.assertEqual(self.hinted(editor, path), re.sub("«: .*?»", "", HINTS))
        wish(parameters=False)
        self.assertEqual(self.hinted(editor, path), re.sub("«[a-z]+: »", "", HINTS))
        wish(types=False, parameters=False)
        self.assertEqual(self.hinted(editor, path), editor.texts[path])
        wish()
        # A mistake leaves the hints of everything else
        editor.edit(path, "const told: i64 = len(list)\n", "const told: i64 = nothing\nfn (\n")
        kept = HINTS.replace("const told: i64 = len(list)\n", "const told: i64 = nothing\nfn (\n")
        self.assertEqual(self.hinted(editor, path), kept)
        self.leave(editor)

    def test_old_views_are_shown_anew(self) -> None:
        """An editor asks again for the text that is edited, and for the others only when it is told to."""
        views = ["inlayHint", "codeLens", "semanticTokens"]
        sizes = self.write("lib/sizes.xr", "export fn size() -> i64 { return 1 }\n")
        user = self.write("user.xr", 'import { size } from "./lib/sizes"\nconst kept = size()\nprint(kept)\n')
        editor = self.launch(capabilities={"workspace": {view: {"refreshSupport": True} for view in views}})
        editor.start()
        editor.open(user)
        editor.checked(user, [])
        editor.edit(user, "print(kept)", "print(kept, kept)")
        editor.until(lambda: editor.published[-1].get("version") == 2, "the second version")
        self.assertIn("kept«: i64» =", self.hinted(editor, user))
        self.assertEqual(editor.refreshed, [])
        # The other file changes on the disk
        self.write("lib/sizes.xr", "export fn size() -> bool { return true }\n")
        editor.tell("workspace/didChangeWatchedFiles", changes=[{"uri": sizes.as_uri(), "type": 2}])
        editor.until(lambda: editor.refreshed == views, "the first refresh")
        self.assertIn("kept«: bool» =", self.hinted(editor, user))
        # It changes beside this one in the editor
        editor.open(sizes)
        editor.until(lambda: editor.refreshed == 2 * views, "the refresh after another text was opened")
        editor.edit(sizes, "bool { return true }", 'string { return "中" }')
        editor.until(lambda: editor.refreshed == 3 * views, "the refresh after another text was edited")
        self.assertIn("kept«: string» =", self.hinted(editor, user))
        # A setting changes the hints and nothing else
        editor.refreshed.clear()
        editor.tell("workspace/didChangeConfiguration", settings={"xray": {"inlayHints": {"types": False}}})
        editor.until(lambda: editor.refreshed, "the hints of the new setting")
        self.assertEqual((self.hinted(editor, user), editor.refreshed), (editor.texts[user], ["inlayHint"]))
        editor.tell("workspace/didChangeConfiguration", settings={"xray": {"inlayHints": {"types": False}}})
        self.assertEqual((self.hinted(editor, user), editor.refreshed), (editor.texts[user], ["inlayHint"]))
        # No check is needed for it
        editor.tell("workspace/didChangeConfiguration", settings={"xray": {"diagnostics": {"enabled": False}}})
        editor.until(lambda: editor.refreshed == 2 * ["inlayHint"], "the hints of the default setting")
        editor.refreshed.clear()
        editor.edit(sizes, 'string { return "中" }', "i64 { return 2 }")
        editor.until(lambda: editor.refreshed == views, "the refresh without a check")
        self.assertIn("kept«: i64» =", self.hinted(editor, user))
        self.leave(editor)

    def fixes(self, editor: Editor, path: Path, at: dict | None = None, error: bool = False, **context):
        """What the editor offers for the mistakes at a place, which is the whole file when there is none."""
        whole = {"start": {"line": 0, "character": 0}, "end": {"line": 10000, "character": 0}}
        reply = editor.reply("textDocument/codeAction", textDocument={"uri": path.as_uri()},
                             range={"start": at, "end": at} if at else whole, context={"diagnostics": [], **context})
        return reply["error" if error else "result"]

    def mistaken(self, editor: Editor, name: str, text: str, mistake: str) -> tuple[Path, list[dict]]:
        """A new file with one mistake, and what is offered for it."""
        path = self.write(name, text)
        editor.open(path)
        editor.checked(path, [mistake])
        found = self.fixes(editor, path)
        for fix in found:
            self.assertEqual((fix["kind"], fix["isPreferred"]), ("quickfix", True))
            self.assertEqual(fix["diagnostics"], editor.diagnostics[path])
        return path, found

    def closed(self, editor: Editor, path: Path) -> None:
        """Closes a file and forgets that it then has no mistakes, so that only a new check can say so."""
        editor.close(path)
        editor.checked(path, [])
        del editor.diagnostics[path]

    def changed(self, editor: Editor, fix: dict) -> tuple[Path, str]:
        """The one file that a fix changes, which says the version of an open one."""
        (change,) = fix["edit"]["documentChanges"]
        path = path_of(change["textDocument"]["uri"])
        self.assertEqual(change["textDocument"]["version"], editor.versions.get(path))
        return path, self.applied(editor.texts.get(path) or self.text(path), change["edits"])

    def test_fixes(self) -> None:
        garden = self.write(GARDEN_FILE, GARDEN)
        editor = self.editor()
        for at, (text, mistake, title, name, old, new) in enumerate(FIXES):
            with self.subTest(mistake=mistake, title=title):
                path, (fix,) = self.mistaken(editor, f"wrong{at}.xr", text, mistake)
                self.assertEqual(fix["title"], title)
                target, after = self.changed(editor, fix)
                self.assertEqual((target, after), (garden if name else path, (GARDEN if name else text).replace(old, new, 1)))
                target.write_bytes(after.encode("utf-8"))
                self.closed(editor, path)
                editor.tell("workspace/didChangeWatchedFiles", changes=[{"uri": target.as_uri(), "type": 2}])
                editor.open(path)
                editor.checked(path, [])  # The mistake is gone and there is no other one
                self.closed(editor, path)
                garden.write_bytes(GARDEN.encode("utf-8"))
                editor.tell("workspace/didChangeWatchedFiles", changes=[{"uri": garden.as_uri(), "type": 2}])
        for at, (text, mistake) in enumerate(UNFIXED):
            with self.subTest(text=text):
                path, found = self.mistaken(editor, f"doubtful{at}.xr", text, mistake)
                self.assertEqual(found, [])
                editor.close(path)
        self.leave(editor)

    def test_one_fix_leads_to_the_next(self) -> None:
        """A class that its file keeps to itself has to be exported before it can be open."""
        bases = self.write("lib/bases.xr", "class Base {\n    id: i64 = 1\n}\n")
        editor = self.editor(bases)
        path, (fix,) = self.mistaken(editor, "child.xr", 'import "./lib/bases" as bases\nclass Child extends bases.Base {}\n', "E0503")
        for title, text, left in (("Export `Base`", "export class Base", ["E0350: class 'Base' can only be extended in"]),
                                  ("Add `open` to class `Base`", "export open class Base", [])):
            self.assertEqual(fix["title"], title)
            target, after = self.changed(editor, fix)
            self.assertEqual((target, after.split(" {")[0]), (bases, text))
            editor.edit(bases, editor.texts[bases], after)
            editor.checked(path, left)
            fix = (self.fixes(editor, path) or [None])[0]
        self.assertIsNone(fix)
        self.leave(editor)

    def test_fixes_belong_to_the_shown_mistakes(self) -> None:
        garden = self.write(GARDEN_FILE, GARDEN)
        text = 'import { depth, Soil } from "./lib/garden"\nconst one = 1\nconst two = 2\n  one = two\n'
        path = self.write("several.xr", text)
        editor = self.editor(garden, path)
        editor.checked(path, ["E0503", "E0503", "E0353"])
        titles = lambda *at, **context: [fix["title"] for fix in self.fixes(editor, path, *at, **context)]
        place = lambda line, character: {"line": line, "character": character}
        self.assertEqual(titles(), ["Export `depth`", "Export `Soil`", "Declare `one` with `var`"])
        for at, title in ((place(0, 0), "Export `depth`"), (place(0, 10), "Export `depth`"), (place(0, 14), "Export `depth`"),
                          (place(0, 16), "Export `Soil`"), (place(0, 30), "Export `Soil`"), (place(3, 0), "Declare `one` with `var`")):
            self.assertEqual(titles(at), [title], at)
        self.assertEqual(titles(place(1, 0)), [])
        self.assertEqual(titles(only=["quickfix"]), titles())
        self.assertEqual(titles(only=["refactor", "source.organizeImports"]), [])
        # The text of the editor counts, and the version is that of the open file
        editor.edit(garden, "enum Soil", "/* 中😀 */ enum Soil")
        self.assertEqual(titles(), [])  # Nobody has checked this text yet
        editor.edit(path, "  one = two\n", "  one = two\n\n")
        editor.until(lambda: editor.published and editor.published[-1].get("version") == 2, "the mistakes of the second version")
        soil = self.fixes(editor, path, place(0, 16))[0]
        self.assertEqual(self.changed(editor, soil), (garden, editor.texts[garden].replace("enum Soil", "export enum Soil")))
        self.assertEqual(self.fixes(editor, garden), [])
        reply = editor.reply("textDocument/codeAction", textDocument={"uri": path.as_uri()})
        self.assertEqual(reply["error"]["code"], -32602)
        self.leave(editor)

    def test_hierarchies_and_lenses(self) -> None:
        editor = self.editor(self.shapes, self.main)
        lenses = editor.ask("textDocument/codeLens", textDocument={"uri": self.shapes.as_uri()})
        titles = {lens["range"]["start"]["line"]: lens["command"]["title"] for lens in lenses}
        self.assertEqual(titles[8], "5 references")  # As many as the request for them answers, imports included
        [item] = editor.ask("textDocument/prepareCallHierarchy", **self.at(self.main, "fn show", "show"))
        [out] = editor.ask("callHierarchy/outgoingCalls", item=item)
        self.assertEqual((out["to"]["name"], path_of(out["to"]["uri"])), ("twice", self.shapes))
        self.assertEqual(out["fromRanges"], [self.span(self.main, "${twice(n)", "twice")])
        [into] = editor.ask("callHierarchy/incomingCalls", item=item)
        self.assertEqual((path_of(into["from"]["uri"]), into["fromRanges"]),
                         (self.main, [self.span(self.main, 'show("中"', "show")]))
        callers = editor.ask("callHierarchy/incomingCalls", item=out["to"])
        self.assertEqual({path_of(caller["from"]["uri"]) for caller in callers}, {self.main, self.other})
        [shape] = editor.ask("textDocument/prepareTypeHierarchy", **self.at(self.shapes, "interface Shape", "Shape"))
        [square] = editor.ask("typeHierarchy/subtypes", item=shape)
        self.assertEqual(square["selectionRange"], self.span(self.shapes, "struct Square", "Square"))
        self.assertEqual([item["name"] for item in editor.ask("typeHierarchy/supertypes", item=square)], ["Shape"])
        # An item of a former text says nothing about the new one
        editor.edit(self.shapes, "return n * 2", "return n + n")
        reply = editor.reply("callHierarchy/incomingCalls", item=out["to"])
        self.assertEqual(reply["error"]["code"], REFUSED, reply)
        self.leave(editor)

    def test_semantic_tokens(self) -> None:
        editor = self.launch()
        legend = editor.start()["capabilities"]["semanticTokensProvider"]["legend"]
        editor.open(self.main)
        document = {"uri": self.main.as_uri()}
        whole = editor.ask("textDocument/semanticTokens/full", textDocument=document)
        words = self.words(whole["data"], MAIN, legend)
        for word in (("twice", "function"), ("Square", "struct"), ("math", "namespace"), ("abs", "function"),
                     ("label", "parameter"), ("sq", "variable"), ("side", "property"), ("area", "method")):
            self.assertIn(word, words)
        lines = {"start": {"line": 3, "character": 0}, "end": {"line": 4, "character": 0}}
        part = editor.ask("textDocument/semanticTokens/range", textDocument=document, range=lines)
        self.assertEqual({word for word, _ in self.words(part["data"], MAIN, legend)}, {"show", "label", "n"})
        editor.edit(self.main, "const sq", "const 方 = 1\nconst sq")
        delta = editor.ask("textDocument/semanticTokens/full/delta", textDocument=document,
                           previousResultId=whole["resultId"])
        data = list(whole["data"])
        for edit in sorted(delta["edits"], key=lambda item: item["start"], reverse=True):
            data[edit["start"]:edit["start"] + edit["deleteCount"]] = edit.get("data", [])
        self.assertEqual(data, editor.ask("textDocument/semanticTokens/full", textDocument=document)["data"])
        self.assertIn(("方", "variable"), self.words(data, editor.texts[self.main], legend))
        self.leave(editor)

    def tokens(self, data: list[int]) -> list[tuple[int, ...]]:
        """Each token with its own line and character instead of the distance to the one before."""
        found, line, unit = [], 0, 0
        for lines, units_, length, kind, modifiers in zip(*[iter(data)] * 5):
            line, unit = line + lines, units_ + (0 if lines else unit)
            found.append((line, unit, length, kind, modifiers))
        return found

    def words(self, data: list[int], text: str, legend: dict) -> list[tuple[str, str]]:
        found = []
        for line, unit, length, kind, _ in self.tokens(data):
            wide = text.split("\n")[line].encode("utf-16-le")
            found.append((wide[2 * unit:2 * (unit + length)].decode("utf-16-le"), legend["tokenTypes"][kind]))
        return found

    # Questions about one text, which may have mistakes, and about all names

    def test_outline_folding_selection_and_links(self) -> None:
        editor = self.editor(self.shapes, self.main)
        editor.edit(self.main, "return n\n", "return m\n")
        document = {"uri": self.main.as_uri()}
        symbols = editor.ask("textDocument/documentSymbol", textDocument={"uri": self.shapes.as_uri()})
        self.assertEqual([(item["name"], item["kind"]) for item in symbols],
                         [("Shape", 11), ("Square", 23), ("twice", 12)])
        self.assertEqual([item["name"] for item in symbols[1]["children"]], ["side", "area"])
        self.assertEqual(symbols[2]["selectionRange"], self.span(self.shapes, "fn twice", "twice"))
        folds = editor.ask("textDocument/foldingRange", textDocument=document)
        self.assertIn((3, 6), {(fold["startLine"], fold["endLine"]) for fold in folds})
        place = self.span(self.main, "twice(n)", "twice")
        [selection] = editor.ask("textDocument/selectionRange", textDocument=document, positions=[place["start"]])
        self.assertEqual(selection["range"], place)
        self.assertIsNotNone(selection["parent"])
        [shapes, math] = editor.ask("textDocument/documentLink", textDocument=document)
        self.assertEqual((path_of(shapes["target"]), path_of(math["target"])),
                         (self.shapes, ROOT / "stdlib/math/math.xr"))
        self.leave(editor)

    def test_formatting(self) -> None:
        text = "fn  f( s:string ){\nprint( s ) // 中😀\n}\nf( \"x\" )\n"
        path = self.write("loose.xr", text)
        editor = self.editor(path)
        options = {"tabSize": 2, "insertSpaces": True}
        edits = editor.ask("textDocument/formatting", textDocument={"uri": path.as_uri()}, options=options)
        tidy = 'fn f(s: string) {\n  print(s)  // 中😀\n}\n\nf("x")\n'
        self.assertEqual(self.applied(text, edits), tidy)
        edits = editor.ask("textDocument/onTypeFormatting", textDocument={"uri": path.as_uri()}, ch="\n",
                           position={"line": 1, "character": 0}, options=options)
        self.assertEqual(self.applied(text, edits).splitlines()[1], "  print( s ) // 中😀")
        editor.edit(path, "f( s:string ){", "f( s:string {")
        self.assertEqual(editor.ask("textDocument/formatting", textDocument={"uri": path.as_uri()}, options=options), [])
        self.leave(editor)

    def test_settings_of_the_project_and_the_editor(self) -> None:
        """An editor replaces what it has a wish for, and the project decides the rest."""
        self.write("xray.toml", '[project]\nname = "settings"\nversion = "0.1.0"\n\n'
                   "[lsp]\nformat_align_struct_fields = true\ndiagnostics_enabled = false\n")
        plain = "struct Box {\n    a: i64\n    long: i64\n}\n"
        aligned = plain.replace("a: ", "a   : ")
        path = self.write("loose.xr", plain)
        wrong = self.write("wrong.xr", 'const wrong: i64 = "one"\n')
        editor = self.editor(path, wrong)

        def formatted() -> str:
            return self.applied(plain, editor.ask("textDocument/formatting", textDocument={"uri": path.as_uri()},
                                                  options={"tabSize": 4, "insertSpaces": True}))
        self.assertEqual(formatted(), aligned)
        wish = lambda **sections: editor.tell("workspace/didChangeConfiguration", settings={"xray": sections})
        wish(format={"alignStructFields": False}, diagnostics={"enabled": True})
        self.assertEqual(formatted(), plain)
        editor.checked(wrong, ["E0352: this value has another type than this place needs: `string` instead of `i64`"])
        wish(format={"wrapLongLines": True, "nothingOfThisName": 3})
        self.assertEqual(formatted(), aligned)
        editor.checked(wrong, [])
        # A check that is under way when the user turns it off has nothing to say
        for _ in range(8):
            wish(diagnostics={"enabled": True})
            wish()
            formatted()
            self.assertEqual(editor.diagnostics[wrong], [])
        wish(format={"alignStructFields": "no"})  # Not a setting: everything stays as it was
        self.assertEqual(formatted(), aligned)
        editor.tell("workspace/didChangeConfiguration", settings={"another": {}})
        self.assertEqual(formatted(), aligned)
        self.leave(editor)

    def test_workspace_symbols(self) -> None:
        editor = self.editor()
        editor.until(lambda: editor.indexed, "the end of the index")
        names = lambda query: {(item["name"], path_of(item["location"]["uri"]))
                               for item in editor.ask("workspace/symbol", query=query)}
        self.assertEqual(names("twice"), {("twice", self.shapes)})
        self.assertEqual(names("Squ"), {("Square", self.shapes)})
        self.assertEqual(names("nothing of this name"), set())
        self.assertGreaterEqual(names(""), {("twice", self.shapes), ("show", self.main)})
        editor.open(self.other)
        editor.edit(self.other, "print(twice(5))", "fn 新名() {}")  # The text of the editor counts
        self.assertEqual(names("新名"), {("新名", self.other)})
        added = self.write("lib/added.xr", "export fn addedLater() {}\n")
        editor.tell("workspace/didChangeWatchedFiles", changes=[{"uri": added.as_uri(), "type": 1}])
        editor.repeat(lambda: names("addedLater") == {("addedLater", added)}, "the name of a new file")
        added.unlink()
        editor.tell("workspace/didChangeWatchedFiles", changes=[{"uri": added.as_uri(), "type": 3}])
        editor.repeat(lambda: not names("addedLater"), "the end of a name with its file")
        self.leave(editor)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--xray", type=Path, required=True)
    options, rest = parser.parse_known_args()
    XRAY = options.xray.resolve(strict=True)
    unittest.main(argv=[sys.argv[0], *rest])
