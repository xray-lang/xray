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
            self.assertNotEqual(generated[0]['src/shared/xnative_declarations.inc.c'],
                                changed['src/shared/xnative_declarations.inc.c'])

    @classmethod
    def setUpClass(cls) -> None:
        cls.path = ROOT / "stdlib/types/array.xr"
        cls.source = cls.path.read_text(encoding="utf-8")
        cls.prelude = (ROOT / "stdlib/prelude/builtin_symbols.def").read_text(encoding="utf-8")
        cls.header, cls.members = declarations.parse_source(cls.source, cls.prelude)
        cls.items = [entry for entry in inventory.collect_native_types(ROOT)
                     if entry["namespace"] == "Array"]

    def test_exact_member_set_includes_ref_methods(self) -> None:
        expected = {
            "withCapacity", "capacity", "push", "get", "set", "ptr", "mutPtr",
            "pop", "shift", "unshift", "clear", "reserve", "resize", "concat",
            "indexOf", "contains", "join", "reverse", "sort", "map", "filter",
            "reduce", "forEach", "find", "findIndex", "every", "some", "fill",
            "toString", "iterator", "entriesIterator", "entries", "appendFrom", "repeatFrom",
        }
        members = [entry for entry in self.items if entry["kind"] != "type"]
        self.assertEqual(len(expected), len(members))
        self.assertEqual(expected, {entry["name"] for entry in members})
        declaration = next(entry for entry in self.items if entry["kind"] == "type")
        self.assertEqual("Array<T>", declaration["signature"])
        self.assertEqual("struct", declaration["declaration_kind"])

    def test_binary64_conversion_and_square_root_have_owned_admitted_operations(self) -> None:
        entries = [entry for entry in inventory.collect_native_types(ROOT)
                   if entry["namespace"] == "f64"]
        declaration = next(entry for entry in entries if entry["kind"] == "type")
        self.assertEqual((declaration["native_type_id"], declaration["declaration_kind"]), (13, "class"))
        members = [entry for entry in entries if entry["kind"] != "type"]
        self.assertEqual(len(members), 12)
        admitted = [entry for entry in members if entry["xir_admitted"]]
        self.assertEqual(len(admitted), 10)
        member = next(m for m in admitted if m["operation"] == "F64_TRY_PARSE")
        self.assertEqual((member["name"], member["kind"], member["operation"],
                          member["allocation"], member["ownership"]),
                         ("tryParse", "static-method", "F64_TRY_PARSE", "may_heap", "owned"))
        self.assertEqual(member["failures"], ["allocation", "retain", "limit"])
        sqrt = next(m for m in admitted if m["operation"] == "FLOAT_SQRT")
        self.assertEqual((sqrt["name"], sqrt["kind"], sqrt["allocation"], sqrt["ownership"]),
                         ("sqrt", "method", "no_heap", "owned"))
        self.assertEqual(sqrt["failures"], [])
        power = next(m for m in admitted if m["operation"] == "FLOAT_POW")
        self.assertEqual((power["name"], power["kind"], power["allocation"], power["ownership"]),
                         ("pow", "method", "no_heap", "owned"))
        self.assertEqual(power["failures"], [])


    def test_admitted_operations_have_exact_admission_contracts(self) -> None:
        members = [entry for entry in self.items if entry["kind"] != "type"]
        admitted = {entry["name"]: entry for entry in members if entry["xir_admitted"]}
        ordinary = ["allocation", "retain", "limit"]
        callback = ordinary + ["callback"]
        expected = (
            ("capacity", "ARRAY_CAPACITY", "read", "owned", ["limit"]),
            ("appendFrom", "ARRAY_BYTE_APPEND", "ref", "owned", ordinary),
            ("repeatFrom", "ARRAY_BYTE_REPEAT", "ref", "owned", ["bounds"] + ordinary),
            ("withCapacity", "ARRAY_WITH_CAPACITY", "read", "owned", ordinary),
            ("reserve", "ARRAY_RESERVE", "ref", "owned", ordinary),
            ("get", "ARRAY_GET", "read", "owned", ["bounds", "allocation", "retain", "limit"]),
            ("set", "ARRAY_SET", "ref", "unit", ["bounds", "allocation", "retain", "limit"]),
            ("push", "ARRAY_PUSH", "ref", "unit", ordinary),
            ("pop", "ARRAY_POP", "ref", "owned", ordinary),
            ("shift", "ARRAY_SHIFT", "ref", "owned", ordinary),
            ("resize", "ARRAY_RESIZE", "ref", "owned", ordinary),
            ("entries", "ARRAY_ENTRIES", "read", "owned", ordinary),
            ("fill", "ARRAY_FILL", "ref", "owned", ordinary),
            ("concat", "ARRAY_CONCAT", "read", "owned", ordinary),
            ("clear", "ARRAY_CLEAR", "ref", "unit", ordinary),
            ("reverse", "ARRAY_REVERSE", "ref", "owned", ordinary),
            ("sort", "ARRAY_SORT", "ref", "owned", ordinary),
            ("unshift", "ARRAY_UNSHIFT", "ref", "unit", ordinary),
            ("contains", "ARRAY_CONTAINS", "read", "owned", ordinary),
            ("indexOf", "ARRAY_INDEX_OF", "read", "owned", ordinary),
            ("join", "ARRAY_JOIN", "read", "owned", ordinary),
            ("toString", "ARRAY_TO_STRING", "read", "owned", ordinary),
            ("map", "ARRAY_MAP", "read", "owned", callback),
            ("filter", "ARRAY_FILTER", "read", "owned", callback),
            ("reduce", "ARRAY_REDUCE", "read", "owned", callback),
            ("forEach", "ARRAY_FOR_EACH", "read", "unit", callback),
            ("find", "ARRAY_FIND", "read", "owned", callback),
            ("findIndex", "ARRAY_FIND_INDEX", "read", "owned", callback),
            ("every", "ARRAY_EVERY", "read", "owned", callback),
            ("some", "ARRAY_SOME", "read", "owned", callback),
        )
        self.assertEqual(len(expected), len(admitted))
        self.assertEqual({row[0] for row in expected}, set(admitted))
        for name, operation, receiver, ownership, failures in expected:
            with self.subTest(name=name):
                entry = admitted[name]
                self.assertEqual(operation, entry["operation"])
                self.assertEqual(receiver, entry["receiver"])
                self.assertEqual("no_heap" if name == "capacity" else "may_heap", entry["allocation"])
                self.assertEqual(ownership, entry["ownership"])
                self.assertEqual(failures, entry["failures"])
        unadmitted = [entry for entry in members if not entry["xir_admitted"]]
        self.assertEqual(4, len(unadmitted))
        self.assertEqual({"ptr", "mutPtr",
                          "iterator", "entriesIterator"}, {entry["name"] for entry in unadmitted})
        self.assertTrue(all(entry["operation"] == "NONE" for entry in unadmitted))
        self.assertTrue(all(entry["allocation"] == "unknown" for entry in unadmitted))
        self.assertTrue(all(entry["ownership"] == "unknown" for entry in unadmitted))

    def test_source_spans_and_member_identities_match_shared_schema(self) -> None:
        actual = {entry["name"]: entry for entry in self.items if entry["kind"] != "type"}
        for member_id, member in enumerate(self.members, 1):
            with self.subTest(name=member.name):
                entry = actual[member.name]
                self.assertEqual(1, entry["native_type_id"])
                self.assertEqual(member_id, entry["native_member_id"])
                self.assertEqual(member.line, entry["line"])
                self.assertEqual(member.column, entry["column"])
                self.assertEqual("stdlib/types/array.xr", entry["source"])
                self.assertEqual(member.receiver.lower(), entry["receiver"])
        self.assertEqual("(index: i64, value: T): ()", actual["set"]["signature"])
        self.assertEqual("(callback: fn(item: T, index: i64) -> U): Array<U>", actual["map"]["signature"])
        self.assertEqual("(value: T, start?: i64, end?: i64): Array<T>", actual["fill"]["signature"])
        self.assertEqual("(): Array<(i64, T)>", actual["entries"]["signature"])
        self.assertEqual("(...arrays: Array<T>): Array<T>", actual["concat"]["signature"])
        self.assertEqual(14, actual["concat"]["native_member_id"])
        self.assertEqual(19, actual["sort"]["native_member_id"])
        self.assertEqual("(compareFn?: fn(a: T, b: T) -> i64): Array<T>", actual["sort"]["signature"])
        self.assertEqual(34, actual["entries"]["native_member_id"])
        for name, identity, result in (("ptr", 6, "Ptr<T>"), ("mutPtr", 7, "MutPtr<T>")):
            with self.subTest(name=name):
                self.assertEqual(identity, actual[name]["native_member_id"])
                self.assertEqual("(): " + result, actual[name]["signature"])
                self.assertTrue(self.members[identity - 1].lowered)
                self.assertFalse(actual[name]["xir_admitted"])
                self.assertEqual("NONE", actual[name]["operation"])

    def test_string_identity_contracts_and_member_completeness(self) -> None:
        path = ROOT / "stdlib/types/string.xr"
        source = path.read_text(encoding="utf-8")
        header, members = declarations.parse_source(source, self.prelude)
        entries = [entry for entry in inventory.collect_native_types(ROOT) if entry["namespace"] == "string"]
        self.assertEqual(len(entries), 20)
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
            self.assertEqual(entry["source"], "stdlib/types/string.xr")
            self.assertEqual(entry["operation"], member.operation)
            self.assertEqual(entry["xir_admitted"], member.name in {
                "contains", "startsWith", "endsWith", "indexOf", "lastIndexOf", "toString", "repeat",
                "copyBytes", "replace", "replaceAll", "fromUtf8", "fromRune", "join", "slice", "split", "runes"})
            if entry["xir_admitted"]:
                self.assertEqual(entry["allocation"], "may_heap" if member.name in {
                    "repeat", "copyBytes", "replace", "replaceAll", "fromUtf8", "fromRune", "join", "slice", "split", "runes"} else "no_heap")
                failures = {"indexOf": ["bounds", "limit"], "lastIndexOf": ["limit"],
                            "toString": ["retain"], "repeat": ["allocation", "retain", "limit"],
                            "copyBytes": ["allocation", "retain", "limit"],
                            "replace": ["allocation", "retain", "limit"],
                            "replaceAll": ["allocation", "retain", "limit"],
                            "split": ["allocation", "retain", "limit"],
                            "runes": ["allocation", "retain", "limit"],
                            "fromUtf8": ["utf8", "allocation", "retain", "limit"],
                            "fromRune": ["allocation", "retain", "limit"],
                            "join": ["allocation", "retain", "limit"],
                            "slice": ["bounds", "allocation", "retain", "limit"]}
                self.assertEqual(entry["failures"], failures.get(member.name, []))
                self.assertEqual(entry["ownership"], "owned")
        self.assertEqual(actual["fromUtf8"]["operation"], "STRING_FROM_UTF8")
        self.assertEqual(actual["fromUtf8"]["signature"], "(bytes: Slice<u8>) throws(Utf8Error): string")
        self.assertEqual((actual["fromRune"]["native_member_id"], actual["fromRune"]["operation"],
                          actual["fromRune"]["signature"], members[2].static),
                         (3, "STRING_FROM_RUNE", "(value: rune): string", True))
        self.assertEqual((actual["join"]["native_member_id"], actual["join"]["operation"],
                          actual["join"]["signature"], members[3].static),
                         (4, "STRING_JOIN", "(parts: Array<string>, separator?: string): string", True))
        self.assertEqual(actual["slice"]["operation"], "STRING_SLICE")
        self.assertEqual((actual["split"]["native_member_id"], actual["split"]["operation"],
                          members[10].signature, members[10].error),
                         (11, "STRING_SPLIT", "(separator: string) throws(StringPatternError) -> Array<string>",
                          "StringPatternError"))
        self.assertEqual(actual["split"]["signature"], "(separator: string) throws(StringPatternError): Array<string>")
        self.assertEqual((actual["runes"]["native_member_id"], actual["runes"]["operation"],
                          actual["runes"]["signature"]),
                         (19, "STRING_RUNES", "(): Iterator<rune>"))
        unadmitted = {entry["name"] for entry in actual.values() if not entry["xir_admitted"]}
        self.assertEqual({"fromUtf8Lossy", "sliceBytes", "bytes"}, unadmitted)
        self.assertEqual((actual["bytes"]["native_member_id"], actual["bytes"]["signature"],
                          actual["bytes"]["operation"], actual["bytes"]["allocation"],
                          actual["bytes"]["ownership"]),
                         (18, "(): Slice<u8>", "NONE", "unknown", "unknown"))
        self.assertTrue(members[17].lowered)
        with self.assertRaises(ValueError):
            inventory.collect_native_declaration(ROOT, path,
                source.replace("contains(search: string)", "contains(search: i64)"), "stdlib", "string")

    def test_native_identity_rejects_relocated_declarations(self) -> None:
        with self.assertRaises(ValueError):
            inventory.collect_native_declaration(ROOT, self.path.with_name("imposter.xr"),
                self.source, "stdlib", "array")
        string_path = ROOT / "stdlib/types/string.xr"
        with self.assertRaises(ValueError):
            inventory.collect_native_declaration(ROOT, string_path.with_name("imposter.xr"),
                string_path.read_text(encoding="utf-8"), "stdlib", "string")

    def test_collector_uses_shared_parser_and_rejects_invalid_admission(self) -> None:
        with patch.object(declarations, "parse_source", wraps=declarations.parse_source) as parse:
            inventory.collect_native_types(ROOT)
        sources = ("array", "string", "map", "set", "i64", "f64", "bool", "rune")
        self.assertCountEqual(parse.call_args_list, [
            call((ROOT / "stdlib/types" / (name + ".xr")).read_text(encoding="utf-8"), self.prelude)
            for name in sources])
        for source in (self.source.replace("struct Array", "class Array"),
                       self.source.replace("get(index: i64)", "get(index: i32)"),
                       self.source.replace("ARRAY_PUSH", "UNKNOWN_OP")):
            with self.subTest(source=source[:80]), self.assertRaises(ValueError):
                inventory.collect_native_declaration(ROOT, self.path, source, "stdlib", "array")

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
        cases = (("Map", 10, 13, "struct"), ("Set", 11, 15, "struct"),
                 ("i64", 12, 29, "class"), ("f64", 13, 12, "class"),
                 ("bool", 14, 2, "class"), ("rune", 15, 6, "class"))
        for name, identity, member_count, kind in cases:
            with self.subTest(name=name):
                rows = [row for row in entries if row["namespace"] == name]
                declaration = next(row for row in rows if row["kind"] == "type")
                self.assertEqual(declaration["native_type_id"], identity)
                self.assertEqual(declaration["declaration_kind"], kind)
                self.assertEqual(len(rows), member_count + 1)
                source = ROOT / "stdlib/types" / (name.lower() + ".xr")
                self.assertTrue(all(row["source"] == source.relative_to(ROOT).as_posix()
                                    for row in rows))
                with self.assertRaises(ValueError):
                    inventory.collect_native_declaration(ROOT, source.with_name("imposter.xr"),
                        source.read_text(encoding="utf-8"), "", "")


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

    def test_real_task_ref_methods_keep_their_signatures(self) -> None:
        rows = [row for row in inventory.collect_native_types(ROOT)
                if row["namespace"] == "Task" and row["kind"] == "method"]
        self.assertEqual({row["name"] for row in rows}, {"cancel", "poll", "awaitResult"})
        expected = {"cancel": "(): ()", "poll": "(): TaskResult<T, E>?",
                    "awaitResult": "(): TaskResult<T, E>"}
        for row in rows:
            self.assertEqual(row["receiver"], "ref")
            self.assertEqual(row["source"], "stdlib/types/coroutine.xr")
            self.assertEqual(row["signature"], expected[row["name"]])

    def test_task_static_signatures_exclude_business_error_for_cancellation(self) -> None:
        rows = {row["name"]: row for row in inventory.collect_native_types(ROOT)
                if row["namespace"] == "Task" and row["kind"] == "static-method"}
        expected = {
            "all": "(tasks: Array<Task<T, E>>) throws(E): Array<T>",
            "first": "(tasks: Array<Task<T, E>>) throws(E): T",
            "timeout": "(task: Task<T, E>, milliseconds: i64) throws(E | Timeout): T",
            "checkCancelled": "(): ()",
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
