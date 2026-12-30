"""Check exported pure-source function signatures used by LSP metadata."""

import importlib.util
from pathlib import Path
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[3]
SPEC = importlib.util.spec_from_file_location(
    "gen_stdlib_types", ROOT / "scripts/gen_stdlib_types.py")
GENERATOR = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(GENERATOR)


class PureFunctionSignatures(unittest.TestCase):
    def test_real_throwing_exports(self):
        expected = {
            "url": {
                "decode": "(text: string) throws(UrlError): string",
            },
            "encoding": {
                "hexDecode": "(hex: string) throws(HexError): Array<u8>",
                "utf16Decode": "(data: Slice<u8>, order?: ByteOrder, bom?: Utf16Bom) "
                               "throws(Utf16Error): string",
            },
            "base64": {
                "decode": "(text: string, options?: Base64Options) "
                          "throws(Base64Error): Array<u8>",
            },
            "parallel": {
                "forEach": "(range: Range<i64>, body: nosuspend sendable fn(i64), options?: Options) "
                           "throws(ParallelError): ()",
                "map": "(range: Range<i64>, body: nosuspend sendable fn(i64) -> T, options?: Options) "
                       "throws(ParallelError): Array<T>",
                "mapInto": "(range: Range<i64>, output: ref Array<T>, body: nosuspend sendable fn(i64) -> T, "
                           "options?: Options) throws(ParallelError): ()",
                "reduce": "(range: Range<i64>, initial: move A, body: nosuspend sendable fn(i64) -> A, "
                          "combine: nosuspend sendable fn(A, A) -> A, options?: Options) "
                          "throws(ParallelError): A",
            },
        }
        for module, signatures in expected.items():
            data = GENERATOR.scan_pure_xray_module(
                ROOT / "stdlib" / module / (module + ".xr"), module)
            actual = {method["name"]: method["signature"] for method in data["methods"]}
            for name, signature in signatures.items():
                with self.subTest(module=module, name=name):
                    self.assertEqual(actual.get(name), signature)

    def test_private_functions_do_not_leak(self):
        source = """export fn plain(value: i64) -> i64 { return value }
export fn fallible(data: Slice<u8>) throws(MyError) -> i64 { return 1 }
export fn rest(first: string, ...others: string) -> string { return first }
fn hidden(data: Slice<u8>) throws(MyError) -> i64 { return 2 }
"""
        with tempfile.TemporaryDirectory(prefix="lsp-pure-export-") as directory:
            path = Path(directory) / "example.xr"
            path.write_text(source, encoding="utf-8")
            data = GENERATOR.scan_pure_xray_module(path, "example")
        actual = {method["name"]: method["signature"] for method in data["methods"]}
        self.assertEqual(actual, {
            "plain": "(value: i64): i64",
            "fallible": "(data: Slice<u8>) throws(MyError): i64",
            "rest": "(first: string, ...others: string): string",
        })

    def test_functions_say_what_they_ask_of_their_callers(self):
        source = """export main fn draw() { }
export nosuspend pinned fn bind(slot: i64) { }
export unsafe main fn poke() { }
export nosuspend fn plain() { }
"""
        with tempfile.TemporaryDirectory(prefix="lsp-pure-thread-") as directory:
            path = Path(directory) / "example.xr"
            path.write_text(source, encoding="utf-8")
            data = GENERATOR.scan_pure_xray_module(path, "example")
        self.assertEqual({method["name"]: (method["prefix"], method["doc"]) for method in data["methods"]}, {
            "draw": ("main fn", "Call on the main thread."),
            "bind": ("pinned fn", "Call where the thread stays the same."),
            "poke": ("unsafe main fn", "Call inside unsafe { }. Call on the main thread."),
            "plain": ("fn", ""),
        })

    def test_constants_carry_the_type_of_their_literal(self):
        for value, expected in (("Options{ level: 3 }", "Options"), ("Options{}", "Options"), ('"text"', "string"),
                                ("-1", "i64"), ("8.0", "f64"), ("true", "bool"), ("Options{}.level", "unknown"), ("compute()", "unknown")):
            with self.subTest(value=value):
                self.assertEqual(GENERATOR.infer_const_type(None, value), expected)
        self.assertEqual(GENERATOR.infer_const_type("u8", "1"), "u8")


if __name__ == "__main__":
    unittest.main()
