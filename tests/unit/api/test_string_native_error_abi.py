#!/usr/bin/env python3
"""Focused task-198 VM/native-AOT typed string error ABI gate."""

from __future__ import annotations

import argparse
import os
import subprocess
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[3]

FIXTURE = ROOT / "tests/aot/basic/string_utf8_conversion.xr"
STRING_DECL = ROOT / "stdlib/types/string.xr"
EXPECTED_OUTPUT = (
    "hi\n"
    "hé\n"
    "true\n"
    "Utf8Error.InvalidUtf8\n"
    "true\n"
    "true\n"
    "true\n"
    "true\n"
    "true\n"
    "A�B\n"
    "�(�\n"
    "�\n"
    "A€����B\n"
    "��������A\n"
    "���A\n"
    "����A\n"
    "[104, 105]\n"
    "é\n"
    "🙂\n"
    "a|β|中\n"
    "aβ中\n"
    "A\n"
    "é\n"
    "中\n"
    "true\n"
    "true\n"
    "true\n"
    "StringSliceError.InvalidByteRange\n"
    "true\n"
    "StringSliceError.InvalidByteRange\n"
).encode()


class StringNativeErrorAbiTest(unittest.TestCase):
    xray: Path

    @staticmethod
    def normalized_output(output: bytes) -> bytes:
        return output.replace(b"\r\n", b"\n")

    def run_checked(
        self, args: list[str], *, stdout: int = subprocess.PIPE
    ) -> subprocess.CompletedProcess[bytes]:
        return subprocess.run(
            args,
            cwd=ROOT,
            stdout=stdout,
            stderr=subprocess.STDOUT,
            check=True,
            timeout=60,
        )

    def run_raw(self, args: list[str]) -> subprocess.CompletedProcess[bytes]:
        return subprocess.run(
            args,
            cwd=ROOT,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            check=False,
            timeout=60,
        )

    def test_public_declaration_is_typed_and_non_nullable(self) -> None:
        declaration = STRING_DECL.read_text(encoding="utf-8")
        self.assertIn("static fromUtf8(bytes: Slice<u8>) throws(Utf8Error) -> string\n", declaration)
        self.assertIn("sliceBytes(start: i64, end: i64) -> string\n", declaration)

    def assert_uncaught_pending_error(
        self, source_text: str, native_stem: str, forbidden_fragments: list[bytes]
    ) -> None:
        output_dir = ROOT / "build" / ".xray-test-tmp"
        output_dir.mkdir(parents=True, exist_ok=True)
        source = output_dir / f"{native_stem}_{os.getpid()}.xr"
        native = output_dir / f"{native_stem}_{os.getpid()}"
        source.write_text(source_text, encoding="utf-8")
        try:
            vm = self.run_raw([str(self.xray), "run", str(source)])
            self.assertNotEqual(vm.returncode, 0, vm.stdout.decode("utf-8", "replace"))
            for fragment in forbidden_fragments:
                self.assertNotIn(fragment, vm.stdout)

            self.run_checked(
                [
                    str(self.xray),
                    "build",
                    "--native",
                    str(source),
                    "-o",
                    str(native),
                ],
                stdout=subprocess.DEVNULL,
            )
            aot = self.run_raw([str(native)])
            self.assertNotEqual(aot.returncode, 0, aot.stdout.decode("utf-8", "replace"))
            for fragment in forbidden_fragments:
                self.assertNotIn(fragment, aot.stdout)
        finally:
            native.unlink(missing_ok=True)
            source.unlink(missing_ok=True)

    def test_uncaught_invalid_utf8_fails_instead_of_returning_null(self) -> None:
        valid_source = "var valid: Array<u8> = [111, 107]\nprint(string.fromUtf8(valid[:]))\n"
        output_dir = ROOT / "build" / ".xray-test-tmp"
        output_dir.mkdir(parents=True, exist_ok=True)
        valid = output_dir / f"task-198-valid-utf8_{os.getpid()}.xr"
        valid.write_text(valid_source, encoding="utf-8")
        try:
            output = self.run_checked([str(self.xray), "run", str(valid)]).stdout
        finally:
            valid.unlink(missing_ok=True)
        self.assertEqual(self.normalized_output(output), b"ok\n")

        self.assert_uncaught_pending_error(
            "var invalid: Array<u8> = [255]\nprint(string.fromUtf8(invalid[:]))\n",
            "task-198-uncaught-invalid-utf8",
            [b"null\n", b"string.fromUtf8 invalid UTF-8"],
        )

    def test_uncaught_invalid_slice_byte_range_fails_instead_of_returning_null(self) -> None:
        self.assert_uncaught_pending_error(
            'var s = "Aé中"\nprint(s.sliceBytes(2, 3))\n',
            "task-198-uncaught-invalid-slice",
            [b"null\n", b"string.sliceBytes invalid byte range"],
        )

    def test_vm_native_aot_typed_catch_parity(self) -> None:
        vm = self.normalized_output(
            self.run_checked([str(self.xray), "run", str(FIXTURE)]).stdout
        )
        self.assertEqual(EXPECTED_OUTPUT, vm)

        output_dir = ROOT / "build" / ".xray-test-tmp"
        output_dir.mkdir(parents=True, exist_ok=True)
        native = output_dir / f"string_native_error_{os.getpid()}"
        try:
            self.run_checked(
                [
                    str(self.xray),
                    "build",
                    "--native",
                    str(FIXTURE),
                    "-o",
                    str(native),
                ],
                stdout=subprocess.DEVNULL,
            )
            aot = self.normalized_output(self.run_checked([str(native)]).stdout)
        finally:
            native.unlink(missing_ok=True)

        self.assertEqual(vm, aot)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--xray", type=Path, default=ROOT / "build/xray")
    args, unittest_args = parser.parse_known_args()
    StringNativeErrorAbiTest.xray = args.xray.resolve()
    unittest.main(argv=[__file__, *unittest_args])


if __name__ == "__main__":
    main()
