"""Count how many of the original smoke programs both engines run."""

import hashlib
import re
import xray_crypto_suite


SINGLE_WORKER_BYTE_CASES = frozenset((
    "demos/05-concurrency/channels.xr",
    "demos/05-concurrency/goroutines.xr",
    "demos/05-concurrency/shared_data.xr",
))


def present(original: list[dict]) -> list[dict]:
    """The programs of the first measurement that still exist.

    A program that was removed on purpose keeps its row and names the reason in
    `removed`, so the list never gets shorter.
    """
    for row in original:
        if "removed" in row and (not isinstance(row["removed"], str) or not row["removed"].strip()):
            raise ValueError(f"{row['id']}: a removed case has to name the reason")
    return [row for row in original if "removed" not in row]


def fixed_metrics(baseline: dict, cases: list[dict], results: list[dict]) -> dict:
    """Keep the original denominator and require real VM/native paired repairs."""
    listed = baseline["cases"]
    if len(listed) != 59 or len({row["id"] for row in listed}) != 59:
        raise ValueError("original smoke baseline must contain exactly 59 unique cases")
    failed = {row["id"] for row in listed if row["group"] == "demos" and row["expect"] == "gap"}
    if len(failed) != 20:
        raise ValueError("original smoke baseline must contain 20 failed demos")
    original = present(listed)
    failed &= {row["id"] for row in original}
    current = {row["id"]: row for row in cases}
    actual = {row["id"]: row for row in results}
    if len(current) != len(cases) or len(actual) != len(results):
        raise ValueError("duplicate smoke case or result")
    if not {row["id"] for row in original} <= current.keys() or set(current) != set(actual):
        raise ValueError("original case removed or smoke results incomplete")
    gone = {row["id"] for row in listed} - {row["id"] for row in original}
    if gone & current.keys():
        raise ValueError(f"cases listed as removed still run: {sorted(gone & current.keys())}")
    for row in original:
        now = current[row["id"]]
        if row["path"] != now["path"] or row["mode"] != now["mode"]:
            raise ValueError(f"original smoke identity changed: {row['id']}")
        # Historical verdicts define the denominator. The current manifest owns
        # the architecture's expectations and smoke_ratchet protects its passes.

    def suite_passed(name: str) -> bool:
        case, row = current.get(name, {}), actual.get(name, {})
        if case.get("path") != "demos/07-advanced/testing.xr" and case.get("suite") is None:
            return True
        suite = row.get("suite", {})
        engine = "native" if case.get("mode") == "build-run" else "vm"
        executions = [item for item in row.get("commands", []) if item.get("stage") == "suite-" + engine]
        if (row.get("executed") is not True or len(executions) != 1 or
                executions[0].get("exit_code") != 0 or executions[0].get("timed_out") is not False):
            return False
        catalog = suite.get("catalog", {})
        entries = catalog.get("entries", [])
        if (not isinstance(entries, list) or len(entries) != 7 or any(not isinstance(item, dict) or
                set(item) != {"name", "function", "role", "timeout"} for item in entries)):
            return False
        if (any(not isinstance(item["name"], str) or not item["name"] or
                any(type(item[key]) is not int for key in ("function", "role", "timeout")) or
                not 0 <= item["function"] <= 0xffffffff or item["timeout"] < 0 for item in entries) or
                len({item["name"] for item in entries}) != 7 or len({item["function"] for item in entries}) != 7 or
                sum(item["role"] == 1 for item in entries) != 6 or sum(item["role"] == 2 for item in entries) != 1):
            return False
        return (case.get("suite") is not None and suite.get("status") == "pass"
                and suite.get("executed") is True and suite.get("engine") == engine
                and (engine != "native" or suite.get("matches_vm") is True)
                and type(catalog.get("schema")) is int and catalog["schema"] == 1 and catalog.get("source") == case.get("path")
                and isinstance(catalog.get("sourceSha256"), str) and re.fullmatch(r"[0-9a-f]{64}", catalog["sourceSha256"]) is not None
                and all(type(catalog.get(key)) is int for key in ("passed", "skipped", "failed"))
                and (catalog.get("passed"), catalog.get("skipped"), catalog.get("failed")) == (6, 1, 0)
                and isinstance(catalog.get("entries"), list) and len(catalog["entries"]) == 7
                and isinstance(suite.get("generated_c_sha256"), str) and re.fullmatch(r"[0-9a-f]{64}", suite["generated_c_sha256"]) is not None)

    def paired_suite(name: str) -> bool:
        if current[name].get("crypto_suite") is not None:
            vm = actual.get(name, {}).get("crypto_suite", {})
            native = actual.get("native:" + name, {}).get("crypto_suite", {})
            return (vm.get("catalog") == native.get("catalog") and
                    vm.get("generated_c_sha256") == native.get("generated_c_sha256"))
        if current[name].get("suite") is None:
            return True
        vm = actual.get(name, {}).get("suite", {})
        native = actual.get("native:" + name, {}).get("suite", {})
        return (vm.get("catalog") == native.get("catalog") and
                vm.get("generated_c_sha256") == native.get("generated_c_sha256"))

    def passed(name: str, stages: list[str]) -> bool:
        row = actual.get(name, {})
        commands = row.get("commands", [])
        if current.get(name, {}).get("path") in SINGLE_WORKER_BYTE_CASES:
            receipt = row.get("byte_receipt", {})
            if (receipt.get("stage") != "single-worker" or receipt.get("workers") != 1
                    or receipt.get("status") != "pass"):
                return False
            stages = stages + ["single-worker"]
        if current.get(name, {}).get("suite") is not None:
            stages = stages + (["suite-compile", "suite-native"] if current[name]["mode"] == "build-run"
                               else ["suite-vm"])
        if current.get(name, {}).get("crypto_suite") is not None:
            stages = stages + xray_crypto_suite.command_stages(current[name]["mode"])
        return (current.get(name, {}).get("expect") == "pass" and row.get("status") == "pass"
                and suite_passed(name)
                and xray_crypto_suite.passed(current.get(name, {}), row)
                and row.get("executed") is True and [item.get("stage") for item in commands] == stages
                and all(item.get("exit_code") == 0 and item.get("timed_out") is False for item in commands))

    def paired(name: str) -> bool:
        native = "native:" + name
        return (passed(name, ["run"]) and passed(native, ["build", "run"])
                and current[name]["mode"] in ("run", "check")
                and current[native]["path"] == current[name]["path"]
                and current[native]["mode"] == "build-run" and paired_suite(name))

    def run_hash(name: str) -> str | None:
        # Only the normal execution represents the product's scheduling policy.
        command = next(item for item in actual[name]["commands"] if item["stage"] == "run")
        digest = command.get("stdout_sha256")
        if (isinstance(digest, str) and re.fullmatch(r"[0-9a-f]{64}", digest)
                and command.get("stderr_sha256") == hashlib.sha256(b"").hexdigest()):
            return digest
        return None

    # Three original native entries share their input with a VM entry.
    pairs = {row["path"] for row in original if paired(row["path"])}
    repaired = sorted(failed & pairs)
    different, unavailable = [], []
    for row in original:
        path = row["path"]
        if path not in pairs:
            unavailable.append(row["id"])
            continue
        vm, native = run_hash(path), run_hash("native:" + path)
        if vm is None or native is None:
            unavailable.append(row["id"])
        elif vm != native:
            different.append(row["id"])
    return {"original_pass": sum(current[row["id"]]["expect"] == "pass" and actual[row["id"]]["status"] == "pass" and suite_passed(row["id"]) and
                                 xray_crypto_suite.passed(current[row["id"]], actual[row["id"]]) for row in original),
            "original_paired_pass": sum(row["path"] in pairs for row in original),
            "original_bytes_equal": len(original) - len(different) - len(unavailable),
            "original_bytes_different_ids": different, "original_bytes_unavailable_ids": unavailable,
            "original_total": len(original), "original_failed_demo_repaired": len(repaired),
            "original_failed_demo_total": len(failed), "repaired_demo_ids": repaired}
