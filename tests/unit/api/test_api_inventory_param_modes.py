#!/usr/bin/env python3
"""ParamMode coverage for the source-derived API inventory."""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "scripts"))

import gen_api_inventory as api_inventory  # noqa: E402


class ApiInventoryParamModeTest(unittest.TestCase):
    def test_source_inventory_preserves_typed_error_contracts(self) -> None:
        with tempfile.TemporaryDirectory(prefix="xray-api-inventory-errors.") as tmp:
            root = Path(tmp)
            module = root / "stdlib" / "csv"
            module.mkdir(parents=True)
            (module / "csv.xr").write_text(
                "export fn parse(data: string,\n options: Options? = null)\n"
                " throws(CsvError) -> Document { return Document() }\n"
                "export class Reader extends input.Base implements Stream<Array<u8>>, Sendable {\n"
                " read(data: string) throws(CsvError | IOError) -> Document {}\n"
                " ready() -> bool { return true }\n}\n",
                encoding="utf-8",
            )
            signatures = {(entry["namespace"], entry["name"]): entry["signature"]
                          for entry in api_inventory.collect_pure_stdlib(root)}
        self.assertEqual("(data: string, options: Options? = null) throws(CsvError): Document",
                         signatures[("csv", "parse")])
        self.assertEqual("(data: string) throws(CsvError | IOError): Document",
                         signatures[("Reader", "read")])
        self.assertEqual("(): bool", signatures[("Reader", "ready")])

    def test_normalized_signatures_keep_param_modes(self) -> None:
        self.assertEqual(
            "(a: i64, b: ref string, c: move Buffer): ()",
            api_inventory.normalize_signature(
                " a: i64,\n    b: ref string,\n    c: move Buffer ", None
            ),
        )

    def test_pure_stdlib_inventory_keeps_param_modes(self) -> None:
        with tempfile.TemporaryDirectory(prefix="xray-api-inventory-param-modes.") as tmp:
            root = Path(tmp)
            module_dir = root / "stdlib" / "modes"
            module_dir.mkdir(parents=True)
            (module_dir / "modes.xr").write_text(
                "\n".join(
                    [
                        "export fn transfer(view: Slice<u8>, sink: ref Array<u8>, job: move Buffer) -> i64 {",
                        "    sink.push(len(view))",
                        "    return len(view)",
                        "}",
                        "export class Box {",
                        "    touch(value: i64, place: ref i64, job: move Buffer) -> ()",
                        "}",
                        "",
                    ]
                ),
                encoding="utf-8",
            )

            items = api_inventory.collect_pure_stdlib(root)
            signatures = {
                (item["namespace"], item["name"], item["kind"]): item["signature"]
                for item in items
            }

        self.assertEqual(
            "(view: Slice<u8>, sink: ref Array<u8>, job: move Buffer): i64",
            signatures[("modes", "transfer", "function")],
        )
        self.assertEqual(
            "(value: i64, place: ref i64, job: move Buffer): ()",
            signatures[("Box", "touch", "method")],
        )

    def test_pure_stdlib_inventory_keeps_member_call_defaults(self) -> None:
        with tempfile.TemporaryDirectory(prefix="xray-api-inventory-call-defaults.") as tmp:
            root = Path(tmp)
            module_dir = root / "stdlib" / "process"
            module_dir.mkdir(parents=True)
            (module_dir / "process.xr").write_text(
                "\n".join(
                    [
                        "export class Process {",
                        "    static spawn(program: string, args: Array<string> = Array<string>(0), options: ProcessOptions? = null) -> Process? {",
                        "        return null",
                        "    }",
                        "    configure(args: Array<string> = Array<string>(0)) -> bool {",
                        "        return true",
                        "    }",
                        "}",
                        "",
                    ]
                ),
                encoding="utf-8",
            )

            items = api_inventory.collect_pure_stdlib(root)
            signatures = {
                (item["namespace"], item["name"], item["kind"]): item["signature"]
                for item in items
            }
            keys = [(item["namespace"], item["name"], item["kind"]) for item in items]

        self.assertEqual(len(keys), len(set(keys)))
        self.assertEqual(3, len(items))
        self.assertEqual(
            "(program: string, args: Array<string> = Array<string>(0), options: ProcessOptions? = null): Process?",
            signatures[("Process", "spawn", "static-method")],
        )
        self.assertEqual(
            "(args: Array<string> = Array<string>(0)): bool",
            signatures[("Process", "configure", "method")],
        )

    def test_pure_stdlib_inventory_joins_multiline_member_signatures(self) -> None:
        with tempfile.TemporaryDirectory(prefix="xray-api-inventory-multiline.") as tmp:
            root = Path(tmp)
            module_dir = root / "stdlib" / "jobs"
            module_dir.mkdir(parents=True)
            (module_dir / "jobs.xr").write_text(
                "\n".join(
                    [
                        "export class Job {",
                        "    constructor(name: string, retries: i64,",
                        "                run: (i64) -> string) {",
                        "        this.name = name",
                        "    }",
                        "    static create(name: string,",
                        "                  run: (i64) -> string) -> Job {",
                        "        return Job(name, 0, run)",
                        "    }",
                        "}",
                        "",
                    ]
                ),
                encoding="utf-8",
            )

            items = api_inventory.collect_pure_stdlib(root)
            signatures = {
                (item["namespace"], item["name"], item["kind"]): item["signature"]
                for item in items
            }

        self.assertEqual(
            "(name: string, retries: i64, run: (i64) -> string): ()",
            signatures[("Job", "constructor", "method")],
        )
        self.assertEqual(
            "(name: string, run: (i64) -> string): Job",
            signatures[("Job", "create", "static-method")],
        )

    def test_pure_stdlib_inventory_joins_multiline_top_level_signatures(self) -> None:
        with tempfile.TemporaryDirectory(prefix="xray-api-inventory-top-multiline.") as tmp:
            root = Path(tmp)
            module_dir = root / "stdlib" / "jobs"
            module_dir.mkdir(parents=True)
            (module_dir / "jobs.xr").write_text(
                "\n".join(
                    [
                        "export fn schedule(name: string,",
                        "                   run: (i64) -> string) -> string {",
                        "    return run(1)",
                        "}",
                        "",
                    ]
                ),
                encoding="utf-8",
            )

            items = api_inventory.collect_pure_stdlib(root)

        self.assertEqual(1, len(items))
        self.assertEqual("schedule", items[0]["name"])
        self.assertEqual(
            "(name: string, run: (i64) -> string): string", items[0]["signature"]
        )

    def test_pure_stdlib_inventory_keeps_structural_generic_constraints(self) -> None:
        with tempfile.TemporaryDirectory(prefix="xray-api-inventory-structural-generic.") as tmp:
            root = Path(tmp)
            module_dir = root / "stdlib" / "http"
            module_dir.mkdir(parents=True)
            (module_dir / "http.xr").write_text(
                "\n".join(
                    [
                        "export class Request {",
                        "    jsonWithRest<T: JSON.Decodable & {}>() -> JSON.WithRest<T> {",
                        "        return JSON.parseWithRest<T>(this.text())",
                        "    }",
                        "}",
                        "",
                    ]
                ),
                encoding="utf-8",
            )

            items = api_inventory.collect_pure_stdlib(root)
            signatures = {
                (item["namespace"], item["name"], item["kind"]): item["signature"]
                for item in items
            }

        self.assertEqual(
            "(): JSON.WithRest<T>",
            signatures[("Request", "jsonWithRest", "method")],
        )

    def test_pure_stdlib_inventory_reads_aligned_structs(self) -> None:
        with tempfile.TemporaryDirectory(prefix="xray-api-inventory-aligned-struct.") as tmp:
            root = Path(tmp)
            module_dir = root / "stdlib" / "vectors"
            module_dir.mkdir(parents=True)
            (module_dir / "vectors.xr").write_text(
                "\n".join(
                    [
                        "export struct U32x4 align(16) {",
                        "    private _lanes: [u32; 4]",
                        "    static splat(value: u32) -> U32x4 {",
                        "        return U32x4{_lanes: [value; 4]}",
                        "    }",
                        "    extract(lane: i64) -> u32 {",
                        "        return this._lanes[lane]",
                        "    }",
                        "}",
                        "",
                    ]
                ),
                encoding="utf-8",
            )

            items = api_inventory.collect_pure_stdlib(root)
            signatures = {
                (item["namespace"], item["name"], item["kind"]): item["signature"]
                for item in items
            }

        self.assertEqual("U32x4", signatures[("U32x4", "U32x4", "type")])
        self.assertEqual(
            "(value: u32): U32x4",
            signatures[("U32x4", "splat", "static-method")],
        )
        self.assertEqual(
            "(lane: i64): u32",
            signatures[("U32x4", "extract", "method")],
        )

    def test_pure_stdlib_inventory_reads_exported_type_alias_fields(self) -> None:
        with tempfile.TemporaryDirectory(prefix="xray-api-inventory-type-alias.") as tmp:
            root = Path(tmp)
            module_dir = root / "stdlib" / "cluster"
            module_dir.mkdir(parents=True)
            (module_dir / "cluster.xr").write_text(
                "\n".join(
                    [
                        "export type Config = {",
                        "    name: string,",
                        "    capacity: i64,",
                        "}",
                        "",
                    ]
                ),
                encoding="utf-8",
            )

            items = api_inventory.collect_pure_stdlib(root)
            signatures = {
                (entry["namespace"], entry["name"], entry["kind"]): entry["signature"]
                for entry in items
            }

        self.assertEqual("{ name: string, capacity: i64, }",
                         signatures[("cluster", "Config", "type")])
        self.assertEqual("string", signatures[("cluster", "Config.name", "field")])
        self.assertEqual("i64", signatures[("cluster", "Config.capacity", "field")])


if __name__ == "__main__":
    unittest.main()
