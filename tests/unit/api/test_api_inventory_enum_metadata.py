#!/usr/bin/env python3
"""Current declaration provenance for the source-derived API inventory."""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "scripts"))

import gen_api_inventory as api_inventory  # noqa: E402


class ApiInventoryEnumMetadataTest(unittest.TestCase):
    def test_exported_toml_enum_keeps_named_fields_and_source_provenance(self) -> None:
        items = api_inventory.build_inventory(ROOT)["items"]
        rows = {entry["name"]: entry for entry in items if entry["namespace"] == "toml"
                and entry["name"].split(".", 1)[0] == "TomlValue"}
        expected = {
            "TomlValue": "enum TomlValue",
            "TomlValue.Bool": "TomlValue.Bool { value: bool }",
            "TomlValue.Int": "TomlValue.Int { value: i64 }",
            "TomlValue.Float": "TomlValue.Float { value: TomlFloat }",
            "TomlValue.String": "TomlValue.String { value: string }",
            "TomlValue.DateTime": "TomlValue.DateTime { raw: string }",
            "TomlValue.Array": "TomlValue.Array { items: Array<TomlValue> }",
            "TomlValue.Table": "TomlValue.Table { keys: Array<string>, values: Array<TomlValue> }",
        }
        self.assertEqual(expected, {name: row["signature"] for name, row in rows.items()})
        path = "stdlib/toml/toml.xr"
        source_lines = (ROOT / path).read_text(encoding="utf-8").splitlines()
        for name, row in rows.items():
            with self.subTest(name=name):
                self.assertEqual(path, row["source"])
                self.assertEqual("enum-variant" if "." in name else "enum", row["kind"])
                declaration = name.rsplit(".", 1)[-1] if "." in name else "export enum TomlValue"
                self.assertTrue(source_lines[row["line"] - 1].strip().startswith(declaration))
        zero_payload = next(entry for entry in items if entry["qualified"] == "net.NetError.Timeout")
        self.assertEqual("NetError.Timeout", zero_payload["signature"])
        self.assertFalse(any(entry["qualified"].startswith("http._ServerControl") for entry in items))

    def test_source_enum_scanner_skips_comments_private_types_and_methods(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            module = root / "stdlib/sample"
            module.mkdir(parents=True)
            (module / "sample.xr").write_text(
                """/*
export enum Commented { Phantom }
*/
enum Private { Hidden }
export enum Envelope {
    // Closing punctuation in a comment: }, )
    Packet { entries: Map<string, Array<i64>>, code: i64 },
    Empty
    size() -> i64 { return 0 }
}
""", encoding="utf-8")
            (module / "internal.xr").write_text("export enum Internal { Hidden }\n", encoding="utf-8")
            items = api_inventory.collect_pure_stdlib(root)
        self.assertEqual(
            [
                ("Envelope", "enum Envelope"),
                ("Envelope.Packet", "Envelope.Packet { entries: Map<string, Array<i64>>, code: i64 }"),
                ("Envelope.Empty", "Envelope.Empty"),
            ],
            [(entry["name"], entry["signature"]) for entry in items],
        )

    def test_struct_fields_and_constants_keep_their_defaults_and_types(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            module = root / "stdlib/sample"
            module.mkdir(parents=True)
            (module / "sample.xr").write_text(
                """export struct Options {
    level: i64 = 3
    name: string
}
export const FAST = Options{ level: 1, name: "fast" }
""", encoding="utf-8")
            items = api_inventory.collect_pure_stdlib(root)
        self.assertEqual(
            {"Options": "Options", "level": ": i64 = 3", "name": ": string", "FAST": ": Options"},
            {entry["name"]: entry["signature"] for entry in items},
        )

    def test_inventory_uses_surviving_source_declarations(self) -> None:
        inventory = api_inventory.build_inventory(ROOT)
        self.assertFalse(inventory["execution_authority"])
        for entry in inventory["items"]:
            with self.subTest(symbol=entry["qualified"]):
                self.assertTrue((ROOT / entry["source"]).is_file(), entry["source"])
                self.assertFalse(entry["source"].startswith("src/frontend/analyzer/"))
                self.assertFalse(entry["source"].startswith("src/ir/"))
                self.assertFalse(entry["source"].startswith("src/runtime/value/"))

    def test_compiler_module_schema_keeps_xray_semantic_source(self) -> None:
        items = api_inventory.collect_stdlib_metadata(ROOT)
        coro_items = [entry for entry in items if entry["namespace"] == "Coro"]

        self.assertEqual(27, len(coro_items))
        self.assertEqual(
            {"stdlib/types/coro.xr"},
            {entry["source"] for entry in coro_items},
        )
        self.assertEqual(
            [],
            api_inventory.check_stdlib_metadata_source(ROOT, {"items": items}),
        )

    def test_compiler_module_schema_rejects_wrong_source_provenance(self) -> None:
        items = api_inventory.collect_stdlib_metadata(ROOT)
        wrong_items = [dict(entry) for entry in items]
        stats = next(entry for entry in wrong_items if entry["name"] == "CoroStats")
        stats["source"] = "stdlib/defs/core.def"

        self.assertEqual(
            [
                "stdlib API symbol must use declared semantic source "
                "stdlib/types/coro.xr, not stdlib/defs/core.def: Coro.CoroStats"
            ],
            api_inventory.check_stdlib_metadata_source(ROOT, {"items": wrong_items}),
        )


if __name__ == "__main__":
    unittest.main()
