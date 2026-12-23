#!/usr/bin/env python3
"""Fail-closed contracts for stdlib source/provider bridge metadata."""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools" / "stdlibgen"))

from stdlibgen import parse_def_metadata  # noqa: E402


def write_fixture(root: Path, definition: str, source: str, module: str = "sample") -> None:
    defs = root / "stdlib" / "defs"
    defs.mkdir(parents=True)
    (defs / "core.def").write_text(definition, encoding="utf-8")
    source_dir = root / "stdlib" / module
    source_dir.mkdir(parents=True)
    (source_dir / f"{module}.xr").write_text(source, encoding="utf-8")


PROVIDER_DEF = """module sample {
  native_class __BoxStorage {
    core_slot: "boxStorageClass"
    native_body_expr: "&box_body"
    visibility: "internal"
    source_wrapper: "Box"
    source_storage_field: "_storage"
  }
}
"""


GOOD_SOURCE = """export final class Box {
    private _storage: __BoxStorage

    private constructor(storage: __BoxStorage) { this._storage = storage }
}
"""


class SourceProviderBridgeTests(unittest.TestCase):
    def parse(self, source: str = GOOD_SOURCE) -> None:
        with tempfile.TemporaryDirectory(prefix="xray-source-provider.") as tmp:
            root = Path(tmp)
            write_fixture(root, PROVIDER_DEF, source)
            parse_def_metadata(root)

    def test_valid_private_same_module_bridge(self) -> None:
        self.parse()

    def test_wrapper_may_have_additional_source_fields(self) -> None:
        self.parse(
            source="""export final class Box {
    private _tag: i64
    private _storage: __BoxStorage
    private _cached: bool
}
"""
        )

    def test_wrapper_can_implement_interfaces(self) -> None:
        self.parse(source=GOOD_SOURCE.replace("class Box {", "class Box implements Lengthable, Display {"))

    def test_nonfinal_wrapper_with_interfaces_is_rejected(self) -> None:
        with self.assertRaisesRegex(SystemExit, "expected exactly one exported final source class"):
            self.parse(source=GOOD_SOURCE.replace("final class Box {", "class Box implements Lengthable {"))

    def test_missing_storage_field_is_rejected(self) -> None:
        with self.assertRaisesRegex(SystemExit, "exactly one _storage storage field"):
            self.parse(source="export final class Box {}\n")

    def test_duplicate_storage_field_is_rejected(self) -> None:
        with self.assertRaisesRegex(SystemExit, "exactly one _storage storage field"):
            self.parse(
                source="""export final class Box {
    private _storage: __BoxStorage
    private _storage: __BoxStorage
}
"""
            )

    def test_wrong_storage_type_is_rejected(self) -> None:
        with self.assertRaisesRegex(SystemExit, "exact storage type __BoxStorage"):
            self.parse(source="export final class Box {\n    private _storage: i64\n}\n")

    def test_non_private_storage_field_is_rejected(self) -> None:
        with self.assertRaisesRegex(SystemExit, "must be private"):
            self.parse(source="export final class Box {\n    _storage: __BoxStorage\n}\n")

    def test_static_storage_field_is_rejected(self) -> None:
        with self.assertRaisesRegex(SystemExit, "must be an instance field"):
            self.parse(
                source="export final class Box {\n    private static _storage: __BoxStorage\n}\n"
            )

if __name__ == "__main__":
    unittest.main()
