"""Strict, independent seven-file crypto VM/native catalog acceptance."""
from __future__ import annotations
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
from typing import Callable

SOURCE = "demos/07-advanced/crypto_entropy.xr"
# Derived from the independently sealed original inputs, never a runtime report.
ORIGINAL = (('tests/regression/10_stdlib/1400_crypto_hash.xr',
  ('test_md5_empty_string',
   'test_md5_hello',
   'test_md5_hello_world',
   'test_md5_numbers',
   'test_md5_long_string',
   'test_sha1_empty_string',
   'test_sha1_hello',
   'test_sha1_hello_world',
   'test_sha1_long_string',
   'test_sha256_empty_string',
   'test_sha256_hello',
   'test_sha256_hello_world',
   'test_sha256_long_string',
   'test_hash_lengths')),
 ('tests/regression/10_stdlib/1401_crypto_hmac.xr',
  ('test_hmac_sha256_basic',
   'test_hmac_sha256_empty_message',
   'test_hmac_sha256_complex_key',
   'test_hmac_sha256_rfc4231_jefe_vector',
   'test_hmac_sha256_long_data',
   'test_hmac_sha1_basic',
   'test_hmac_sha1_empty_message',
   'test_hmac_sha1_length',
   'test_hmac_md5_basic',
   'test_hmac_md5_empty_message',
   'test_hmac_md5_length',
   'test_hmac_unsupported_algorithm_returns_null')),
 ('tests/regression/10_stdlib/1402_crypto_random.xr',
  ('test_random_bytes_length_8',
   'test_random_bytes_length_16',
   'test_random_bytes_length_32',
   'test_random_bytes_uniqueness',
   'test_random_bytes_hex_format',
   'test_uuid_length',
   'test_uuid_format',
   'test_uuid_parts_length',
   'test_uuid_uniqueness',
   'test_uuid_multiple_uniqueness')),
 ('tests/regression/10_stdlib/1403_crypto_sha512.xr',
  ('test_sha512_empty_string',
   'test_sha512_hello',
   'test_sha512_hello_world',
   'test_sha512_length',
   'test_sha512_long_string',
   'test_hmac_sha512_basic',
   'test_hmac_sha512_empty_message',
   'test_hmac_sha512_known_vector')),
 ('tests/regression/10_stdlib/1404_crypto_aes.xr',
  ('test_encrypt_decrypt_basic',
   'test_encrypt_decrypt_empty',
   'test_encrypt_decrypt_long_text',
   'test_encrypt_output_is_hex',
   'test_encrypt_different_each_time',
   'test_decrypt_wrong_key',
   'test_encrypt_decrypt_exactly_16_bytes',
   'test_encrypt_decrypt_unicode')),
 ('tests/regression/10_stdlib/1405_crypto_utils.xr',
  ('test_timing_safe_equal_same',
   'test_timing_safe_equal_different',
   'test_timing_safe_equal_different_length',
   'test_timing_safe_equal_empty',
   'test_timing_safe_equal_hmac_verify',
   'test_timing_safe_equal_hmac_mismatch',
   'test_all_hash_lengths',
   'test_all_hmac_lengths')),
 ('tests/regression/10_stdlib/1406_crypto_aead.xr',
  ('test_reference_wire_forms_decrypt_to_their_plaintext',
   'test_every_padding_length_round_trips',
   'test_a_different_key_does_not_authenticate',
   'test_two_encryptions_of_one_plaintext_differ',
   'test_tampering_anywhere_is_refused',
   'test_a_wire_form_of_the_wrong_length_is_a_typed_error',
   'test_a_non_hex_wire_form_answers_null')))
REPORT_KEYS = {"schema", "suites", "discovered", "executed", "passed", "skipped", "failed"}
SOURCE_ENTRY_KEYS = {"name", "function", "role", "timeout"}
ENTRY_KEYS = SOURCE_ENTRY_KEYS | {"executed", "passed"}

def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()

def valid_digest(value) -> bool:
    return isinstance(value, str) and len(value) == 64 and all(c in "0123456789abcdef" for c in value)

def validate_catalog(value: dict, *, expected: bool = False) -> dict:
    keys = {"schema", "suites"} if expected else REPORT_KEYS
    if not isinstance(value, dict) or set(value) != keys or type(value["schema"]) is not int or value["schema"] != 1:
        raise ValueError("crypto suite requires its exact catalog schema")
    suites = value["suites"]
    if not isinstance(suites, list) or len(suites) != 7:
        raise ValueError("crypto suite requires seven complete source inputs")
    for suite, (path, names) in zip(suites, ORIGINAL):
        hash_key = "sourceCanonicalSha256" if expected else "sourceSha256"
        if not isinstance(suite, dict) or set(suite) != {"source", hash_key, "entries"} or suite["source"] != path or not valid_digest(suite[hash_key]):
            raise ValueError("crypto suite source identity differs")
        entries = suite["entries"]
        if not isinstance(entries, list) or len(entries) != len(names):
            raise ValueError("crypto suite is missing original test entries")
        functions = set()
        for entry, name in zip(entries, names):
            keys = {"name", "role", "timeout"} if expected else ENTRY_KEYS
            if not isinstance(entry, dict) or set(entry) != keys or entry["name"] != name or type(entry["role"]) is not int or entry["role"] != 1 or type(entry["timeout"]) is not int or entry["timeout"] != 0:
                raise ValueError("crypto suite names, roles or timeouts differ")
            if not expected:
                function = entry["function"]
                if type(function) is not int or not 0 <= function <= 0xffffffff or function in functions:
                    raise ValueError("crypto suite needs distinct actual uint32 function IDs per Program")
                functions.add(function)
                if entry["executed"] is not True or entry["passed"] is not True:
                    raise ValueError("crypto suite did not execute every test successfully")
    if not expected and (any(type(value[key]) is not int for key in REPORT_KEYS - {"schema", "suites"}) or
                         tuple(value[key] for key in ("discovered", "executed", "passed", "skipped", "failed")) != (67, 67, 67, 0, 0)):
        raise ValueError("crypto suite requires 67 discovered, executed and passing tests without skips")
    return value

def expected_catalog(case: dict, root: Path) -> dict | None:
    selected = case.get("crypto_suite")
    if selected is None:
        if case.get("path") == SOURCE and case.get("expect") == "pass":
            raise ValueError("crypto demo also requires its complete seven-file test suite")
        return None
    if case.get("path") != SOURCE or case.get("mode") not in ("run", "build-run") or selected != {"schema": 1, "catalog": "tests/smoke/expected/crypto-catalog.json"} or type(selected.get("schema")) is not int:
        raise ValueError("crypto suite mode is restricted to the original crypto demo")
    expected = validate_catalog(json.loads((root / selected["catalog"]).read_text(encoding="utf-8")), expected=True)
    for suite in expected["suites"]:
        raw = (root / suite["source"]).read_bytes()
        if hashlib.sha256(raw.replace(b"\r\n", b"\n")).hexdigest() != suite.pop("sourceCanonicalSha256"):
            raise ValueError("crypto suite source differs from the independent expected input")
        suite["sourceSha256"] = hashlib.sha256(raw).hexdigest()
    return expected

def command_stages(mode: str) -> list[str]:
    phases = ("build", "native") if mode == "build-run" else ("vm",)
    return [f"crypto-suite-{index}-{phase}" for index in range(len(ORIGINAL)) for phase in phases]


def read_suite(report: Path, result, expected: dict, engine: str) -> dict:
    if not result.ok or result.stderr or not report.is_file():
        raise ValueError(f"{expected['source']}: crypto {engine} did not publish successful execution")
    value = json.loads(report.read_bytes())
    count = len(expected["entries"])
    counts = ("passed", "skipped", "failed")
    if (not isinstance(value, dict) or set(value) != {"schema", "source", "sourceSha256", "entries", *counts}
            or type(value["schema"]) is not int or value["schema"] != 1
            or any(type(value[key]) is not int for key in counts)
            or tuple(value[key] for key in counts) != (count, 0, 0)
            or not isinstance(value["entries"], list) or len(value["entries"]) != count
            or any(not isinstance(entry, dict) or set(entry) != SOURCE_ENTRY_KEYS for entry in value["entries"])):
        raise ValueError(f"{expected['source']}: crypto {engine} reported an incomplete suite")
    prefix = "VM" if engine == "vm" else "native"
    lines = [f"{prefix} {entry['name']} PASS" for entry in expected["entries"]]
    lines.append(f"original catalog: {count} PASS, 0 SKIP")
    if result.stdout.decode("utf-8").splitlines() != lines:
        raise ValueError(f"{expected['source']}: crypto {engine} did not report each original test")
    return {"source": value["source"], "sourceSha256": value["sourceSha256"],
            "entries": [dict(entry, executed=True, passed=True) for entry in value["entries"]]}


@dataclass
class CryptoCommands:
    vm: Path | None = None
    native_command: Callable | None = None
    verified_vm: tuple[dict, dict, Path] | None = None

    def execute(self, case: dict, root: Path, logs: Path, invoke: Callable) -> dict:
        expected = expected_catalog(case, root)
        if expected is None:
            raise ValueError("crypto suite is not configured")
        engine = "native" if case["mode"] == "build-run" else "vm"
        if engine == "vm":
            self.verified_vm = None
            if self.vm is None or not self.vm.is_file():
                raise ValueError("crypto suite requires its register test driver")
            generated = logs
            hashes = {}
        else:
            if self.verified_vm is None or self.native_command is None:
                raise ValueError("crypto native suite requires verified VM products and a C compiler")
            _, hashes, generated = self.verified_vm
            if any(not (generated / name).is_file() or digest(generated / name) != value
                   for name, value in hashes.items()):
                raise ValueError("crypto native suite C differs from the actual VM SourceProducts")
        report = logs / f"crypto-{engine}.json"
        suites = []
        for index, original in enumerate(expected["suites"]):
            stem = f"crypto_suite_{index}"
            per_file = logs / f"{stem}-{engine}.json"
            source = generated / f"{stem}.c"
            stage = f"crypto-suite-{index}"
            if engine == "vm":
                result = invoke(f"{stage}-vm", [self.vm, root, root / "stdlib", original["source"], source, per_file])
                if not source.is_file() or not source.stat().st_size:
                    raise ValueError(f"{original['source']}: missing crypto C projection")
                hashes[source.name] = digest(source)
            else:
                executable = logs / (stem + (".exe" if os.name == "nt" else ""))
                compiled = invoke(f"{stage}-build", self.native_command(source, executable), cwd=logs)
                if not compiled.ok or not executable.is_file():
                    raise ValueError(f"{original['source']}: crypto native suite did not build")
                result = invoke(f"{stage}-native", [executable, per_file])
            suites.append(read_suite(per_file, result, original, engine))
            if engine == "native" and per_file.read_bytes() != (generated / f"{stem}-vm.json").read_bytes():
                raise ValueError(f"{original['source']}: crypto VM/native catalog bytes differ")

        count = sum(len(suite["entries"]) for suite in suites)
        actual = validate_catalog({"schema": 1, "suites": suites, "discovered": count, "executed": count,
                                   "passed": count, "skipped": 0, "failed": 0})
        logical = {"schema": 1, "suites": [dict(suite, entries=[{key: row[key] for key in ("name", "role", "timeout")}
                                                              for row in suite["entries"]]) for suite in actual["suites"]]}
        if logical != expected:
            raise ValueError("crypto suite source or catalog differs from its independent inputs")
        if engine == "native" and actual != self.verified_vm[0]:
            raise ValueError("crypto VM/native actual catalog IDs or outcomes differ")
        report.write_text(json.dumps(actual, indent=2) + "\n", encoding="utf-8")
        if engine == "vm":
            self.verified_vm = (actual, hashes, generated)
        return {"status": "pass", "engine": engine, "executed": True, "catalog": actual,
                "report": str(report), "report_sha256": digest(report), "generated_c_sha256": hashes,
                "matches_vm": engine == "native"}


def passed(case: dict, row: dict) -> bool:
    if case.get("path") != SOURCE:
        return case.get("crypto_suite") is None
    suite = row.get("crypto_suite", {})
    engine = "native" if case.get("mode") == "build-run" else "vm"
    commands = [item for item in row.get("commands", []) if str(item.get("stage")).startswith("crypto-suite-")]
    if (not case.get("crypto_suite") or row.get("executed") is not True
            or [item["stage"] for item in commands] != command_stages(case.get("mode"))
            or any(item.get("exit_code") != 0 or item.get("timed_out") is not False for item in commands)):
        return False
    try:
        validate_catalog(suite.get("catalog"))
    except (ValueError, KeyError, TypeError):
        return False
    hashes = suite.get("generated_c_sha256", {})
    return (suite.get("status") == "pass" and suite.get("executed") is True and suite.get("engine") == engine and
            (engine != "native" or suite.get("matches_vm") is True) and
            isinstance(hashes, dict) and set(hashes) == {f"crypto_suite_{i}.c" for i in range(len(ORIGINAL))}
            and all(valid_digest(value) for value in hashes.values()))
