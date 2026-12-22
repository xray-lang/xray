#!/usr/bin/env python3
"""Semantic declarations never inherit facts from a provider ABI or symbol."""

from dataclasses import replace
import hashlib
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/stdlibgen"))
from provider_declarations import (PROPERTIES, admission_reasons,
                                   declaration_inventory, parse_provider_declaration)
from provider_types import logical_type, native_resource_id, resolve_native_types
from stdlibgen import parse_defs


def properties():
    return {
        "provider_contract": "xray.runtime.provider.v1/sample",
        "provider_operation": "xray.runtime.provider-operation.v1/sample/probe",
        "provider_parameter_modes": "", "provider_parameter_owners": "",
        "provider_result_owner": "trivial", "provider_error": "none", "provider_panic": "none",
        "provider_suspend": "never", "provider_refusal": "trap",
        "provider_resources": "[]", "provider_effects": "reads-clock",
        "provider_threads": "any", "provider_reentry": "allowed",
        "provider_callbacks": "none", "provider_platforms": "linux,macos,windows",
        "provider_profiles": "hosted", "provider_adapter": "typed",
        "provider_host_header": "os/sample.h", "provider_host_symbol": "xr_sample_probe",
    }


def parse(props=None, parameters=(), result="i64"):
    return parse_provider_declaration(properties() if props is None else props,
                                      parameters, result, "sample.__probe")


class ProviderDeclarationTests(unittest.TestCase):
    def test_repository_inventory_has_every_private_leaf(self):
        inventory = declaration_inventory(parse_defs(ROOT))
        self.assertEqual(115, inventory["leaf_count"])
        private_symbols = {row["symbol"] for row in inventory["leaves"]}
        self.assertTrue({"os.__pipeOpen", "os.__processSpawn"} <= private_symbols)
        self.assertFalse({"sys.__pipeOpen", "sys.__processSpawn"} & private_symbols)
        expected_symbols = {
            "crypto.__fillRandomBytes", "mem.__alloc", "mem.__allocAligned",
            "mem.__allocZeroed", "mem.__bufferLength",
        }
        self.assertEqual(expected_symbols, {
            row["symbol"] for row in inventory["leaves"] if row["declared"]
        })
        self.assertEqual(expected_symbols, {
            row["symbol"] for row in inventory["leaves"] if row["admitted"]
        })
        generated = json.loads((ROOT / "stdlib/provider_inventory.generated.json").read_text(encoding="utf-8"))
        self.assertEqual(json.loads(json.dumps(inventory)), generated)

    def test_every_fact_is_explicit_and_unknown_facts_are_rejected(self):
        self.assertEqual(set(properties()), PROPERTIES)
        for key in PROPERTIES:
            with self.subTest(missing=key):
                props = properties()
                del props[key]
                with self.assertRaisesRegex(SystemExit, "missing explicit provider facts"):
                    parse(props)
        with self.assertRaisesRegex(SystemExit, "unknown provider properties"):
            parse({**properties(), "provider_thread": "any"})
        self.assertIsNone(parse_provider_declaration({}, (), "i64", "ordinary"))

    def test_explicit_semantics_are_separate_from_host_projection(self):
        declaration = parse()
        self.assertFalse(admission_reasons(declaration))
        changed_host = parse({**properties(), "provider_host_symbol": "another_implementation"})
        self.assertEqual(declaration.logical.declaration_sha256(),
                         changed_host.logical.declaration_sha256())
        for field, value in [("threads", "instance-affine"), ("reentry", "forbidden"),
                             ("error", "typed"), ("panic", "may-panic"),
                             ("suspend", "may-suspend"), ("callbacks", "synchronous")]:
            changed = replace(declaration, logical=replace(declaration.logical, **{field: value}))
            with self.subTest(field=field):
                self.assertNotEqual(declaration.logical.declaration_sha256(),
                                    changed.logical.declaration_sha256())
                self.assertTrue(admission_reasons(changed))
        changed = replace(declaration.logical, effects=("reads-process",))
        self.assertNotEqual(declaration.logical.declaration_sha256(), changed.declaration_sha256())

    def test_every_parameter_needs_its_mode_and_owner(self):
        with self.assertRaisesRegex(SystemExit, "every logical parameter"):
            parse(parameters=("i64",))

    def test_typed_ownership_is_recursive_and_not_inferred_from_host(self):
        props = {**properties(), "provider_result_owner": "owned",
                 "provider_parameter_modes": "in", "provider_parameter_owners": "borrow"}
        declaration = parse(props, ("(i64, string)?",), "resource<mem.__BufferStorage>")
        self.assertFalse(admission_reasons(declaration))
        for logical in (replace(declaration.logical, result_owner="trivial"),
                        replace(declaration.logical, parameters=(replace(
                            declaration.logical.parameters[0], owner="trivial"),)),
                        replace(declaration.logical, parameters=(replace(
                            declaration.logical.parameters[0], mode="move"),))):
            with self.subTest(logical=logical):
                self.assertIn("typed-signature-ownership-mismatch",
                              admission_reasons(replace(declaration, logical=logical)))
        too_large = replace(declaration.logical, result_type="(" + ",".join(
            ["resource<mem.__BufferStorage>"] * 4) + ")")
        self.assertIn("logical-signature-exceeds-transport-bound",
                      admission_reasons(replace(declaration, logical=too_large)))

    def test_explicit_provider_error_contract_publishes_analyzer_fact(self):
        props = {"signature": "(): i64", "doc": "probe", "vm": "sample_probe",
                 "argc": 0, "arg_spec": "", "visibility": "internal", **properties()}
        with tempfile.TemporaryDirectory(prefix="xray-provider-error.") as tmp:
            root = Path(tmp)
            definitions = root / "stdlib" / "defs"
            definitions.mkdir(parents=True)
            for effect in (None, "nothrow", "may-error"):
                current = dict(props)
                if effect is not None:
                    current["effect"] = effect
                text = "module sample {\n  fn __probe {\n" + "".join(
                    f"    {key}: {json.dumps(value)}\n" for key, value in current.items()) + "  }\n}\n"
                (definitions / "core.def").write_text(text, encoding="utf-8")
                if effect == "may-error":
                    with self.assertRaisesRegex(SystemExit, "contradicts effect"):
                        parse_defs(root)
                else:
                    entries = parse_defs(root)
                    self.assertEqual(1, len(entries))
                    self.assertEqual("nothrow", entries[0].effect)

    def test_set_order_is_canonical_but_duplicates_are_rejected(self):
        self.assertEqual(parse().logical.declaration_sha256(),
                         parse({**properties(), "provider_platforms": "windows,linux,macos"})
                         .logical.declaration_sha256())
        with self.assertRaisesRegex(SystemExit, "distinct supported values"):
            parse({**properties(), "provider_platforms": "linux,linux"})
        with self.assertRaisesRegex(SystemExit, "cannot combine none"):
            parse({**properties(), "provider_effects": "none,reads-clock"})

    def test_resource_duplicate_fields_cannot_replace_semantic_facts(self):
        raw = '[{"resource":"xray.runtime.resource.v1/endpoint", "value":"result.some.0",'
        raw += '"action":"acquire", "when":"call-enter", "when":"result-present"}]'
        with self.assertRaisesRegex(SystemExit, "duplicate resource field when"):
            parse({**properties(), "provider_resources": raw}, result="(i64, i64)?")

    def test_resource_transitions_are_parsed_and_stay_unbound(self):
        resources = [{"resource": "xray.runtime.resource.v1/endpoint", "value": f"result.some.{index}",
                      "action": "acquire", "when": "result-present"} for index in (0, 1)]
        props = {**properties(), "provider_resources": json.dumps(resources)}
        declaration = parse(props, result="(i64, i64)?")
        self.assertEqual(("result.some.0", "result.some.1"),
                         tuple(row.value for row in declaration.logical.resources))
        self.assertIn("resource-transition-binding-not-implemented", admission_reasons(declaration))
        resources[0]["when"] = "call-enter"
        with self.assertRaisesRegex(SystemExit, "invalid result token transition"):
            parse({**props, "provider_resources": json.dumps(resources)}, result="(i64, i64)?")

    def test_resource_parameter_is_consumed_on_entry(self):
        transition = {"resource": "xray.runtime.resource.v1/endpoint", "value": "parameter.0",
                      "action": "consume", "when": "call-enter"}
        props = {**properties(), "provider_parameter_modes": "in", "provider_parameter_owners": "trivial"}
        declaration = parse({**props, "provider_resources": json.dumps([transition])}, ("i64",))
        self.assertEqual("call-enter", declaration.logical.resources[0].when)
        for key, value in (("when", "result-true"), ("action", "acquire"), ("value", "parameter.1")):
            with self.subTest(key=key), self.assertRaisesRegex(SystemExit, "invalid parameter token transition"):
                parse({**props, "provider_resources": json.dumps([{**transition, key: value}])}, ("i64",))

    def test_inventory_retains_undeclared_and_unadmitted_leaves(self):
        def entry(name, declaration):
            return SimpleNamespace(is_internal=True, name=name, symbol="sample." + name,
                                   signature="(): i64", provider_declaration=declaration)
        rows = [entry("__available", parse()), entry("__missing", None),
                entry("__future", parse({**properties(), "provider_adapter": "future-adapter",
                                         "provider_operation":
                                         "xray.runtime.provider-operation.v1/sample/future"}))]
        inventory = declaration_inventory(rows)
        self.assertEqual(3, inventory["leaf_count"])
        states = {row["symbol"]: (row["declared"], row["admitted"])
                  for row in inventory["leaves"]}
        self.assertEqual({"sample.__available": (True, True), "sample.__missing": (False, False),
                          "sample.__future": (True, False)}, states)
        self.assertTrue(all(row["binding"]["state"] == "NOT_VERIFIED"
                            and row["testing"]["state"] == "NOT_VERIFIED"
                            for row in inventory["leaves"]))
        rows.append(entry("__duplicate", parse()))
        with self.assertRaisesRegex(SystemExit, "duplicate provider operation identity"):
            declaration_inventory(rows)

    def test_storage_identity_and_recursive_wire_have_independent_framing(self):
        framed = (b"xray-stdlib-resource-v1\0\x03\0\0\0\0\0\0\0mem"
                  b"\x0f\0\0\0\0\0\0\0__BufferStorage")
        identity = hashlib.sha256(framed).digest()[:16]
        self.assertEqual(identity, native_resource_id("mem", "__BufferStorage"))
        self.assertNotEqual(identity, native_resource_id("other", "__BufferStorage"))
        encoded, affine = logical_type("(i64, (bool, resource<mem.__BufferStorage>)?)")
        self.assertEqual(b"\x05\x02\x03\x06\x05\x02\x02\x07" + identity, encoded)
        self.assertTrue(affine)
        self.assertEqual((b"\x06\x05\x02\x03\x02", False), logical_type("(i64, bool)?"))

    def test_byte_array_type_is_distinct_and_affine(self):
        self.assertEqual((b"\x08", True), logical_type("Array<u8>"))
        self.assertEqual((b"\x05\x02\x08\x06\x08", True), logical_type("(Array<u8>, Array<u8>?)"))
        self.assertNotEqual(logical_type("string"), logical_type("Array<u8>"))
        for spelling in ("Array<i64>", "Array<u16>", "Array<bool>", "ref Array<u8>"):
            with self.subTest(spelling=spelling), self.assertRaises(ValueError):
                logical_type(spelling)

    def test_storage_declarations_have_exact_ownership_and_error_authority(self):
        storage = {entry.name: entry for entry in parse_defs(ROOT)
                   if entry.module == "mem" and entry.provider_declaration}
        self.assertEqual({"__alloc", "__allocZeroed", "__allocAligned", "__bufferLength"},
                         set(storage))
        for name, entry in storage.items():
            declaration = entry.provider_declaration
            self.assertEqual("nothrow", entry.effect)
            self.assertEqual("typed", declaration.host.adapter)
            self.assertEqual("none", declaration.logical.error)
            if name == "__bufferLength":
                self.assertEqual("borrow", declaration.logical.parameters[0].owner)
                self.assertEqual("resource<mem.__BufferStorage>",
                                 declaration.logical.parameters[0].type)
                self.assertEqual("trivial", declaration.logical.result_owner)
            else:
                self.assertEqual("owned", declaration.logical.result_owner)
                self.assertEqual("resource<mem.__BufferStorage>", declaration.logical.result_type)
                self.assertEqual(2 if name == "__allocAligned" else 1,
                                 len(declaration.logical.parameters))

    def test_recursive_types_fail_closed_at_transport_boundaries(self):
        for spelling in ("unknown", "resource<mem.Missing", "(i64,)", "(i64,,bool)",
                         "i64" + "?" * 33, "(" + ",".join(["i64"] * 63) + ")"):
            with self.subTest(spelling=spelling), self.assertRaises(ValueError):
                logical_type(spelling)
        self.assertEqual("(resource<mem.__BufferStorage>, Missing)?",
                         resolve_native_types("(__BufferStorage, Missing)?", "mem",
                                              {"__BufferStorage"}))


if __name__ == "__main__":
    unittest.main()
