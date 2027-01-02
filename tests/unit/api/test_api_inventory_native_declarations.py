#!/usr/bin/env python3
"""Keep native API inventory bound to declarations and receiver syntax."""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import call, patch


ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "scripts"))

import gen_api_inventory as inventory  # noqa: E402
import gen_native_declarations as declarations  # noqa: E402


def byte_numbers(*verbs: str) -> set[str]:
    return {f"{verb}{sign}{width}{order}" for verb in verbs for sign in "UI" for width in (16, 32, 64)
            for order in ("LE", "BE")}


class NativeDeclarationInventoryTest(unittest.TestCase):
    def test_source_fingerprints_ignore_checkout_line_endings(self) -> None:
        inputs = [path for relative in ('stdlib', 'tools/stdlibgen')
                  for path in (ROOT / relative).rglob('*')
                  if path.is_file() and path.suffix in ('.def', '.xr', '.py')]
        inputs.extend([ROOT / 'src/shared/xr_target_query_registry_gen.h', ROOT / 'src/xir/xcore_declarations.xr'])
        with tempfile.TemporaryDirectory(prefix='xray-native-line-endings-') as directory:
            generated = []
            for name, ending in (('lf', b'\n'), ('crlf', b'\r\n')):
                root = Path(directory) / name
                for source in inputs:
                    target = root / source.relative_to(ROOT)
                    target.parent.mkdir(parents=True, exist_ok=True)
                    content = source.read_bytes().replace(b'\r\n', b'\n')
                    target.write_bytes(content.replace(b'\n', ending))
                generated.append(declarations.render(root))
            self.assertEqual(generated[0], generated[1])
            core = Path(directory) / 'lf/stdlib/defs/core.def'
            core.write_bytes(core.read_bytes() + b'\n# Changed declaration provenance.\n')
            changed = declarations.render(Path(directory) / 'lf')
            self.assertNotEqual(generated[0]['src/shared/xnative_registry.inc.c'],
                                changed['src/shared/xnative_registry.inc.c'])

    @classmethod
    def setUpClass(cls) -> None:
        cls.path = ROOT / "stdlib/types/array.xr"
        cls.source = cls.path.read_text(encoding="utf-8")
        (cls.native,) = declarations.read_types(ROOT, cls.path)
        cls.members = cls.native.members
        cls.items = [entry for entry in inventory.collect_native_types(ROOT)
                     if entry["namespace"] == "Array"]

    def test_exact_member_set_includes_ref_methods(self) -> None:
        expected = {
            "withCapacity", "capacity", "push", "get", "set", "ptr", "mutPtr",
            "pop", "shift", "swap", "unshift", "clear", "reserve", "resize", "concat",
            "indexOf", "contains", "join", "reverse", "sort", "map", "filter",
            "reduce", "forEach", "find", "findIndex", "every", "some", "fill",
            "toString", "iterator", "entriesIterator", "entries", "appendFrom", "repeatFrom",
        } | byte_numbers("read", "write", "push")
        members = [entry for entry in self.items if entry["kind"] != "type"]
        self.assertEqual(len(expected), len(members))
        self.assertEqual(expected, {entry["name"] for entry in members})
        declaration = next(entry for entry in self.items if entry["kind"] == "type")
        self.assertEqual("Array<T>", declaration["signature"])
        self.assertEqual("struct", declaration["declaration_kind"])

    def test_byte_numbers_belong_to_arrays_and_views_of_bytes(self) -> None:
        for name, verbs in (("Slice", ("read",)), ("MutSlice", ("read", "write")), ("Array", ("read", "write", "push"))):
            members = {entry["name"]: entry for entry in inventory.collect_native_types(ROOT)
                       if entry["namespace"] == name and entry.get("receiver_type") == f"{name}<u8>"}
            with self.subTest(name=name):
                self.assertEqual(set(members), byte_numbers(*verbs))
                self.assertEqual(members["readI32BE"]["signature"], "(pos: i64): i32")
                self.assertTrue(all(entry["xir_admitted"] for entry in members.values()))

    def test_binary64_conversions_are_admitted(self) -> None:
        entries = [entry for entry in inventory.collect_native_types(ROOT)
                   if entry["namespace"] == "f64"]
        declaration = next(entry for entry in entries if entry["kind"] == "type")
        self.assertEqual((declaration["native_type_id"], declaration["declaration_kind"]), (13, "class"))
        members = [entry for entry in entries if entry["kind"] != "type"]
        self.assertEqual({entry["name"] for entry in members}, {"tryParse", "toString", "parse", "toFixed"})
        self.assertTrue(all(entry["xir_admitted"] for entry in members))
        member = next(m for m in members if m["operation"] == "F64_TRY_PARSE")
        self.assertEqual((member["name"], member["kind"]), ("tryParse", "static-method"))

    def test_a_member_is_admitted_by_its_operation_or_its_library_function(self) -> None:
        members = [entry for entry in self.items if entry["kind"] != "type"]
        admitted = {entry["name"]: entry for entry in members if entry["xir_admitted"]}
        expected = (
            ("capacity", "ARRAY_CAPACITY", "read"),
            ("appendFrom", "ARRAY_BYTE_APPEND", "ref"),
            ("repeatFrom", "ARRAY_BYTE_REPEAT", "ref"),
            ("withCapacity", "ARRAY_WITH_CAPACITY", None),
            ("reserve", "ARRAY_RESERVE", "ref"),
            ("get", "ARRAY_GET", "read"),
            ("set", "ARRAY_SET", "ref"),
            ("push", "ARRAY_PUSH", "ref"),
            ("pop", "NONE", "ref"),
            ("shift", "NONE", "ref"),
            ("swap", "NONE", "ref"),
            ("resize", "NONE", "ref"),
            ("entries", "NONE", "read"),
            ("fill", "NONE", "ref"),
            ("concat", "NONE", "read"),
            ("clear", "NONE", "ref"),
            ("reverse", "NONE", "ref"),
            ("sort", "NONE", "ref"),
            ("unshift", "NONE", "ref"),
            ("contains", "NONE", "read"),
            ("indexOf", "NONE", "read"),
            ("join", "NONE", "read"),
            ("toString", "ARRAY_TO_STRING", "read"),
            ("map", "NONE", "read"),
            ("filter", "NONE", "read"),
            ("reduce", "NONE", "read"),
            ("forEach", "NONE", "read"),
            ("find", "NONE", "read"),
            ("findIndex", "NONE", "read"),
            ("every", "NONE", "read"),
            ("some", "NONE", "read"),
        )
        numbers = byte_numbers("read", "write", "push")
        self.assertEqual(len(expected) + len(numbers), len(admitted))
        self.assertEqual({row[0] for row in expected} | numbers, set(admitted))
        for name, operation, receiver in expected:
            with self.subTest(name=name):
                entry = admitted[name]
                self.assertEqual(operation, entry["operation"])
                self.assertEqual(receiver, entry.get("receiver"))
        unadmitted = [entry for entry in members if not entry["xir_admitted"]]
        self.assertEqual(4, len(unadmitted))
        self.assertEqual({"ptr", "mutPtr",
                          "iterator", "entriesIterator"}, {entry["name"] for entry in unadmitted})
        self.assertTrue(all(entry["operation"] == "NONE" for entry in unadmitted))

    def test_source_spans_and_member_identities_match_shared_schema(self) -> None:
        actual = {entry["name"]: entry for entry in self.items if entry["kind"] != "type"}
        for member_id, member in enumerate(self.members, 1):
            with self.subTest(name=member.name):
                if not member.public:
                    self.assertNotIn(member.name, actual)
                    continue
                entry = actual[member.name]
                self.assertEqual(1, entry["native_type_id"])
                self.assertEqual(member_id, entry["native_member_id"])
                self.assertEqual(member.line, entry["line"])
                self.assertEqual(member.column, entry["column"])
                self.assertEqual("stdlib/" + (member.library or "types/array.xr"),
                                 entry["source"])
                self.assertEqual(None if member.static else member.receiver.lower(), entry.get("receiver"))
        self.assertEqual("(index: i64, value: move T): ()", actual["set"]["signature"])
        self.assertEqual("(callback: fn(item: T, index: i64) -> U): Array<U>", actual["map"]["signature"])
        self.assertEqual("(value: T, start?: i64, end?: i64?): Array<T>", actual["fill"]["signature"])
        self.assertEqual("(): Array<(i64, T)>", actual["entries"]["signature"])
        self.assertEqual("(...arrays: Array<T>): Array<T>", actual["concat"]["signature"])
        self.assertEqual(28, actual["concat"]["native_member_id"])
        self.assertEqual(34, actual["sort"]["native_member_id"])
        self.assertEqual("(compareFn?: fn(a: T, b: T) -> bool): Array<T>", actual["sort"]["signature"])
        self.assertEqual(33, actual["entries"]["native_member_id"])
        for name, identity, result in (("ptr", 6, "Ptr<T>"), ("mutPtr", 7, "MutPtr<T>")):
            with self.subTest(name=name):
                self.assertEqual(identity, actual[name]["native_member_id"])
                self.assertEqual("(): " + result, actual[name]["signature"])
                self.assertFalse(actual[name]["xir_admitted"])
                self.assertEqual("NONE", actual[name]["operation"])

    def test_string_identity_contracts_and_member_completeness(self) -> None:
        path = ROOT / "stdlib/types/string.xr"
        members = declarations.read_types(ROOT, path)[0].members
        entries = [entry for entry in inventory.collect_native_types(ROOT) if entry["namespace"] == "string"]
        self.assertEqual(len(entries), 32)
        declaration = next(entry for entry in entries if entry["kind"] == "type")
        self.assertEqual(declaration["signature"], "string")
        self.assertEqual(declaration["native_type_id"], 2)
        self.assertEqual(declaration["declaration_kind"], "struct")
        actual = {entry["name"]: entry for entry in entries if entry["kind"] != "type"}
        self.assertEqual(set(actual), {member.name for member in members})
        for index, member in enumerate(members, 1):
            entry = actual[member.name]
            self.assertEqual(entry["native_type_id"], 2)
            self.assertEqual(entry["native_member_id"], index)
            self.assertEqual(entry["line"], member.line)
            self.assertEqual(entry["column"], member.column)
            self.assertEqual(entry["source"], "stdlib/" + member.library if member.function else "stdlib/types/string.xr")
            self.assertEqual(entry["operation"], member.operation)
            self.assertEqual(entry["xir_admitted"], member.name != "sliceBytes")
        self.assertEqual(actual["fromUtf8"]["operation"], "STRING_FROM_UTF8")
        self.assertEqual(actual["fromUtf8"]["signature"], "(bytes: Slice<u8>) throws(Utf8Error): string")
        self.assertEqual((actual["fromRune"]["native_member_id"], actual["fromRune"]["operation"],
                          actual["fromRune"]["signature"], members[2].static),
                         (3, "STRING_FROM_RUNE", "(value: rune): string", True))
        self.assertNotIn("join", actual)
        self.assertEqual(actual["slice"]["operation"], "STRING_SLICE")
        self.assertEqual((actual["split"]["native_member_id"], actual["split"]["operation"],
                          members[14].signature, members[14].error),
                         (15, "NONE", "(by: string | Regex, limit?: i64?) -> Array<string>", None))
        self.assertEqual(actual["split"]["signature"], "(by: string | Regex, limit?: i64?): Array<string>")
        self.assertEqual("(by: string | Regex, with: string | fn(Regex.Match) -> string): string",
                         actual["replaceAll"]["signature"])
        self.assertEqual("(by: Regex, offset?: i64): Regex.Match?", actual["find"]["signature"])
        self.assertEqual((actual["runes"]["native_member_id"], actual["runes"]["operation"],
                          actual["runes"]["signature"]),
                         (14, "STRING_RUNES", "(): Iterator<rune>"))
        self.assertEqual((actual["bytes"]["native_member_id"], actual["bytes"]["signature"],
                          actual["bytes"]["operation"]), (13, "(): Slice<u8>", "STRING_BYTES"))

    def test_every_native_file_goes_through_the_shared_parser(self) -> None:
        with patch.object(declarations, "parse_source", wraps=declarations.parse_source) as parse:
            entries = inventory.collect_native_types(ROOT)
        files = [path.read_text(encoding="utf-8") for path in sorted((ROOT / "stdlib/types").glob("*.xr"))]
        self.assertEqual(parse.call_args_list, [call(text) for text in files if "// @native-type id=" in text])
        self.assertEqual({row["name"] for row in entries if row["source"] == "stdlib/prelude/map.xr"},
                         {"forEach", "entries"})
        self.assertEqual({row["name"] for row in entries if row["source"] == "stdlib/prelude/map_search.xr"},
                         {"containsValue"})
        for private in ("__allBegin", "__firstBegin"):
            self.assertNotIn(private, {entry["name"] for entry in entries})
        for source in (self.source.replace("get(index: i64)", "get(index: i64"),
                       self.source.replace("array_push", "ARRAY_PUSH")):
            with self.subTest(source=source[:80]), self.assertRaises(ValueError):
                declarations.parse_source(source)

    def test_rune_predicates(self) -> None:
        rows = inventory.collect_native_types(ROOT)
        for member, name in enumerate(("isLetter", "isNumber", "isAlphanumeric", "isWhitespace"), 3):
            with self.subTest(name=name):
                row, = [row for row in rows if row["namespace"] == "rune" and row["name"] == name]
                self.assertEqual((row["native_type_id"], row["native_member_id"], row["signature"],
                                  row["operation"], row["xir_admitted"]),
                                 (15, member, "(): bool", "RUNE_IS_" + name[2:].upper(), True))

    def test_combined_container_and_scalar_owners(self) -> None:
        entries = inventory.collect_native_types(ROOT)
        library = {"Map": {"forEach", "entries"},
                   "Set": {"forEach", "union", "intersection", "difference", "symmetricDifference", "isSubset",
                           "isSuperset"},
                   "i64": {"parse", "toHex"}, "f64": {"parse", "toFixed"}, "bool": {"parse"}}
        cases = (("Map", 10, 13, "struct"), ("Set", 11, 15, "struct"),
                 ("i64", 12, 25, "class"), ("f64", 13, 4, "class"),
                 ("bool", 14, 3, "class"), ("rune", 15, 6, "class"))
        for name, identity, member_count, kind in cases:
            with self.subTest(name=name):
                rows = [row for row in entries if row["namespace"] == name]
                declaration = next(row for row in rows if row["kind"] == "type")
                self.assertEqual(declaration["native_type_id"], identity)
                self.assertEqual(declaration["declaration_kind"], kind)
                self.assertEqual(len(rows), member_count + 1)
                file = name.lower() + ".xr"
                self.assertEqual({row["name"] for row in rows if row["source"] == "stdlib/prelude/" + file},
                                 library.get(name, set()))
                sources = {row["source"] for row in rows}
                self.assertEqual(sources - {"stdlib/prelude/" + file, "stdlib/types/" + file},
                                 {"stdlib/prelude/map_search.xr"} if name == "Map" else set())


class TaskReceiverInventoryTest(unittest.TestCase):
    def test_real_throwing_stdlib_declarations_keep_result_types(self) -> None:
        rows = {row["qualified"]: row for row in inventory.collect_pure_stdlib(ROOT)}
        expected = {"base64.decode": "Array<u8>", "encoding.hexDecode": "Array<u8>",
                    "encoding.utf16Decode": "string", "parallel.map": "Array<T>",
                    "parallel.reduce": "A", "Plan.map": "Array<T>", "Plan.reduce": "A"}
        for name, result in expected.items():
            with self.subTest(name=name):
                self.assertTrue(rows[name]["signature"].endswith(": " + result))

    def test_throws_clause_preserves_result_and_callback_parameters(self) -> None:
        parameters = "body: fn() throws(Inner) -> i64"
        for clause in ("", " throws(Outer)"):
            with self.subTest(clause=clause):
                self.assertEqual(inventory.parse_member_method_line(
                    "ref transform(" + parameters + ")" + clause + " -> string"),
                    (False, "transform", parameters, "string"))

    def test_task_methods_read_their_handle(self) -> None:
        rows = [row for row in inventory.collect_native_types(ROOT)
                if row["namespace"] == "Task" and row["kind"] == "method"]
        self.assertEqual({row["name"] for row in rows}, {"cancel", "poll", "awaitResult"})
        expected = {"cancel": "(): ()", "poll": "(): TaskResult<T, E>?",
                    "awaitResult": "(): TaskResult<T, E>"}
        for row in rows:
            self.assertEqual(row["receiver"], "read")
            self.assertEqual(row["source"], "stdlib/types/coroutine.xr")
            self.assertEqual(row["signature"], expected[row["name"]])

    def test_task_static_signatures_exclude_business_error_for_cancellation(self) -> None:
        rows = {row["name"]: row for row in inventory.collect_native_types(ROOT)
                if row["namespace"] == "Task" and row["kind"] == "static-method"}
        expected = {
            "all": "(tasks: Array<Task<T, E>>) throws(E): Array<T>",
            "first": "(tasks: Array<Task<T, E>>) throws(E): T",
            "timeout": "(task: Task<T, E>, milliseconds: i64) throws(E | Timeout): T",
            "checkpoint": "(): ()",
            "isCancelled": "(): bool",
            "isMain": "(): bool",
            "yieldNow": "(): ()",
        }
        self.assertEqual(set(rows), set(expected))
        for name, signature in expected.items():
            self.assertEqual(rows[name]["signature"], signature)
            self.assertNotIn("receiver", rows[name])

    def test_ordinary_static_and_ref_methods_share_the_source_parser(self) -> None:
        source = "class Probe {\n  readValue() -> i64\n  static make() -> Probe\n  ref update(value: i64)\n}\n"
        start = source.index("{") + 1
        rows = inventory.parse_class_body(ROOT, ROOT / "receiver_fixture.xr", source,
                                          "Probe", source[start:source.rindex("}")],
                                          start, "native-type")
        self.assertEqual([(row["name"], row["kind"], row["signature"]) for row in rows],
                         [("readValue", "method", "(): i64"),
                          ("make", "static-method", "(): Probe"),
                          ("update", "method", "(value: i64): ()")])
        self.assertNotIn("receiver", rows[0])
        self.assertNotIn("receiver", rows[1])
        self.assertEqual(rows[2]["receiver"], "ref")

    def test_a_function_of_the_language_written_in_it_is_a_global(self) -> None:
        row, = [entry for entry in inventory.collect_globals(ROOT) if entry["name"] == "exchange"]
        self.assertEqual((row["signature"], row["source"]),
                         ("<T>(place: ref T, next: move T) -> T", "stdlib/prelude/functions.xr"))
        self.assertTrue(row["summary"].startswith("Puts `next` in the place"))

    def test_assertion_signatures_exclude_private_call_coordinates(self) -> None:
        rows = {entry["name"]: entry["signature"] for entry in inventory.collect_globals(ROOT)}
        self.assertEqual(rows["assert"], '(cond: bool, msg: string = "")')
        self.assertEqual(rows["expect"], '(cond: bool, msg: string = "") throws(TestFailure)')
        self.assertEqual(rows["expectEqual"], '<T: Equal>(a: T, b: T, msg: string = "") throws(TestFailure)')
        self.assertEqual(rows["expectThrows"],
                         '<E: Error>(action: fn() throws(E) -> R, msg: string = "") throws(TestFailure)')
        self.assertTrue({"assertEqual", "assertThrows", "assertPanics"}.isdisjoint(rows))

    def test_test_failure_tracks_the_source_declaration(self) -> None:
        source = "stdlib/prelude/test_failure.xr"
        row, = [item for item in inventory.collect_prelude(ROOT) if item["name"] == "TestFailure"]
        self.assertEqual((row["kind"], row["signature"], row["source"]), ("enum", "Failed", source))
        self.assertIn("export enum TestFailure", (ROOT / source).read_text(encoding="utf-8").splitlines()[row["line"] - 1])
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for relative in (source, "stdlib/prelude/builtin_symbols.def", "src/xir/xcore_declarations.xr"):
                path = root / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes((ROOT / relative).read_bytes())
            prelude = root / source
            declaration = prelude.read_text(encoding="utf-8")
            prelude.write_text(declaration.replace("line: i64", "line: bool"), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "TestFailure must carry"):
                inventory.collect_prelude(root)
            prelude.write_text(declaration, encoding="utf-8")
            (root / "src/xir/xcore_declarations.xr").write_text("", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "assertion factory disagrees"):
                inventory.collect_prelude(root)

    def test_real_prelude_has_only_returning_task_outcomes(self) -> None:
        rows = inventory.collect_prelude(ROOT)
        result = next(row for row in rows if row["name"] == "TaskResult")
        self.assertEqual(result["signature"], "Success | Error | Cancelled")
        self.assertFalse(any(row["name"] in {"TaskStatus", "PanicInfo"} for row in rows))


if __name__ == "__main__":
    unittest.main()
