#!/usr/bin/env python3
"""Capture and independently compare the frozen stdlib product lanes."""
from __future__ import annotations

import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, field
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import platform
import re
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import tomllib

sys.dont_write_bytecode = True
SCHEMA = 1
BASELINE = "tests/smoke/original-baseline.json"
BASELINE_SHA = "f623f9bf7a99791cc8a9f5c88c8d8ad64518a0d42d2063b59a57b6f368c1d576"
ALL29_SHA = "2214bfd3a30b78e313eab71cad4ee93dffc4034ba50f6a3c9007b991191b429e"
BASE64_BUG = "canonical-trailing-bits"
HOST_FORMAT = {"macos": "mach-o", "windows": "pe"}
SHA = re.compile(r"[0-9a-f]{64}")
COMMIT = re.compile(r"[0-9a-f]{40}")


def need(condition, reason):
    if not condition:
        raise ValueError(reason)


def digest(raw):
    return hashlib.sha256(raw).hexdigest()


def file_digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def canonical_json(value):
    return json.dumps(value, sort_keys=True, ensure_ascii=False, allow_nan=False)


def save_json(path, value):
    with path.open("x", encoding="utf-8", newline="\n") as stream:
        json.dump(value, stream, indent=2, ensure_ascii=False, allow_nan=False)
        stream.write("\n")


class Checkout:
    """Verify checked-out raw inputs against the index of the requested commit."""

    def __init__(self, root, commit):
        self.root = root.resolve(strict=True)
        self.commit = commit
        self.recheck()
        self.tree = self.git("rev-parse", "HEAD^{tree}").decode().strip()
        need(COMMIT.fullmatch(self.tree), "expected a Git SHA-1 tree")
        self.blobs = {}
        for row in self.git("ls-files", "--stage", "-z").split(b"\0"):
            if not row:
                continue
            header, path = row.split(b"\t", 1)
            mode, blob, stage = header.split()
            if stage == b"0" and mode in {b"100644", b"100755"}:
                self.blobs[path.decode("utf-8")] = blob.decode()

    def git(self, *args):
        return subprocess.check_output(["git", *args], cwd=self.root, timeout=30)

    def recheck(self):
        need(COMMIT.fullmatch(self.commit), "supply the full expected commit")
        need(self.git("rev-parse", "HEAD").decode().strip() == self.commit, "checkout commit differs")
        status = self.git("status", "--porcelain", "--untracked-files=normal").decode("utf-8").strip()
        need(not status, f"checkout must be clean:\n{status}")

    def read(self, relative):
        path = PurePosixPath(relative)
        need(not path.is_absolute() and ".." not in path.parts and "\\" not in relative,
             f"expected repo-relative path: {relative}")
        tracked_blob = self.blobs.get(relative)
        need(tracked_blob, f"missing or non-regular tracked input: {relative}")
        source = self.root / path
        need(source.resolve(strict=True).is_relative_to(self.root), f"input escapes the checkout: {relative}")
        raw = source.read_bytes()
        blob = hashlib.sha1(f"blob {len(raw)}\0".encode() + raw).hexdigest()
        need(blob == tracked_blob, f"checkout bytes differ from Git blob: {relative}")
        return raw

    def optional(self, relative):
        source = self.root / PurePosixPath(relative)
        if relative not in self.blobs and not source.exists():
            return None
        return self.read(relative)


@dataclass
class Case:
    source: str
    source_sha256: str
    args: list[str] = field(default_factory=list)
    stdin: bytes = b""
    expected_stdout: bytes | None = None
    required: dict = field(default_factory=dict)
    captured: dict = field(default_factory=dict)
    base64_policy_required: bool = False
    required_oracle_complete: bool = True
    native_rejection: str = ""

    def identity(self):
        return {
            "source": self.source, "source_sha256": self.source_sha256,
            "args": self.args, "stdin_sha256": digest(self.stdin),
            "stdout_oracle_sha256": None if self.expected_stdout is None else digest(self.expected_stdout),
            "native_rejection": self.native_rejection,
        }


def repo_helpers(checkout):
    sys.path[:0] = [str(checkout.root / "scripts"), str(checkout.root / "tests/lib")]
    from stdlib_legacy_oracle import canonical_observation, parse_observations
    from xraytest import proc
    return canonical_observation, parse_observations, proc


def inventory(checkout, all29_raw, allow_base64, canonical_observation, parse_observations):
    baseline = checkout.read(BASELINE)
    need(digest(baseline) == BASELINE_SHA, "original fixed manifest changed")
    rows = json.loads(baseline)["cases"]
    modules = {
        PurePosixPath(row["id"]).parts[1]: row["path"]
        for row in rows if row["id"].startswith("stdlib/")
    }
    need(len(rows) == len({r["id"] for r in rows}) == 60 and len(modules) == 29,
         "expected the original 60 entries and 29 stdlib modules")
    need(digest(all29_raw) == ALL29_SHA and all29_raw == (
        "".join(f"import {name}\n" for name in sorted(modules)) + "print(42)\n"
    ).encode(), "all29 must be the canonical print(42) fixture")
    governed = Path(__file__).with_name("frozen-diff-manifests.json")
    frozen = json.loads(governed.read_bytes())["manifests"]
    need(set(frozen) == {f"tests/stdlib/contracts/{name}/diff_cases.txt" for name in modules},
         "frozen differential lists do not match the original module set")
    cases = {"all29": Case("all29.xr", ALL29_SHA, expected_stdout=b"42\n")}
    suites = {}
    assets = {BASELINE: BASELINE_SHA}
    for name, original in sorted(modules.items()):
        directory = f"tests/stdlib/contracts/{name}"
        contract_path = f"{directory}/contract.toml"
        contract_raw = checkout.read(contract_path)
        contract = tomllib.loads(contract_raw.decode("utf-8"))
        need(contract["module"] == name and contract["legacy_oracle"] == "executable",
             f"expected the executable oracle for {name}")
        assets[contract_path] = digest(contract_raw)
        oracle_path = contract["legacy_cases_manifest"]
        oracle = checkout.read(oracle_path)
        assets[oracle_path] = digest(oracle)
        captured = {row["case"]: row for row in parse_observations(oracle, oracle_path)}
        required = {
            item["case"]: canonical_observation(item)
            for line in oracle.splitlines() if line.strip()
            for item in [json.loads(line)] if item["classification"] == "required"
        }
        declared = {item["id"]: item for item in contract["legacy_behavior"]}
        current_required = {key for key, item in declared.items() if item["classification"] == "required"}
        source = f"{directory}/probes/current.xr"
        expected_path = source + ".expected"
        expected = checkout.optional(expected_path)
        if expected is not None:
            need(bool(expected), f"empty current stdout oracle: {expected_path}")
            assets[expected_path] = digest(expected)
        has_legacy_or_current_oracle = bool(required) or expected is not None
        complete_oracle = has_legacy_or_current_oracle and current_required == required.keys()
        if name == "base64" and allow_base64:
            bug = declared[BASE64_BUG]
            row = captured[BASE64_BUG]
            need(bug["classification"] == "bug" and bug["new_behavior"].startswith(
                "decoding rejects non-zero unused bits") and row["outcome"] == "value" and row["value"] is False,
                 "Base64 correction requires the exact documented legacy observation")
            required[BASE64_BUG] = dict(row, value=True)
        primary = f"primary/{name}"
        cases[primary] = Case(source, digest(checkout.read(source)), expected_stdout=expected,
                              required=required, captured=captured,
                              base64_policy_required=name == "base64" and not allow_base64,
                              required_oracle_complete=complete_oracle)
        manifest_path = contract["diff_cases_manifest"]
        manifest = checkout.read(manifest_path)
        assets[manifest_path] = digest(manifest)
        need(manifest_path in frozen and assets[manifest_path] == frozen[manifest_path],
             f"original differential list changed: {manifest_path}")
        references = []
        for line in manifest.decode("utf-8").splitlines():
            source = line.strip()
            if not source or source.startswith("#"):
                continue
            key = f"diff/{source}"
            need(key not in references, f"duplicate case in {manifest_path}: {source}")
            references.append(key)
            if key in cases:
                continue
            path = PurePosixPath(source)
            args_raw = checkout.optional(str(path.with_suffix(".args")))
            stdin = checkout.optional(str(path.with_suffix(".stdin")))
            expected = checkout.optional(source + ".expected")
            policy = checkout.optional(source + ".backends.json")
            args = args_raw.decode("utf-8").splitlines()[0].split() if args_raw and args_raw.splitlines() else []
            for sidecar, content in (
                (str(path.with_suffix(".args")), args_raw), (str(path.with_suffix(".stdin")), stdin),
                (source + ".expected", expected), (source + ".backends.json", policy),
            ):
                if content is not None:
                    assets[sidecar] = digest(content)
            if policy is not None:
                policy_data = json.loads(policy)
                policy_lanes = policy_data.get("backends") if isinstance(policy_data, dict) else None
                need(isinstance(policy_lanes, list) and 1 <= len(policy_lanes) <= 2 and
                     all(lane in ("vm", "aot") for lane in policy_lanes) and len(set(policy_lanes)) == len(policy_lanes)
                     and set(policy_data) <= {"backends", "aot_reject"}, f"invalid backend policy for {source}")
                reject = policy_data.get("aot_reject", "")
                need(isinstance(reject, str) and (not reject or policy_data["backends"] == ["vm"]),
                     f"invalid AOT refusal policy for {source}")
            else:
                reject = ""
            cases[key] = Case(source, digest(checkout.read(source)), args, stdin or b"", expected,
                              native_rejection=reject)
        need(references, f"empty differential list for {name}")
        suites[name] = {"fixed_example": original, "primary": primary, "diff": references,
                        "declared_lanes": contract.get("backends", ["vm", "aot"])}
    return cases, suites, assets


def image_identity(header):
    """Read a thin Mach-O or PE image header without platform-specific tools."""
    if header[:4] == b"\xcf\xfa\xed\xfe" and len(header) >= 32:
        cpu, _, kind = struct.unpack_from("<III", header, 4)
        arch = {0x01000007: "x64", 0x0100000C: "arm64"}.get(cpu)
        need(arch and kind == 2, "expected a thin 64-bit Mach-O executable")
        return {"format": "mach-o", "arch": arch}
    if header[:2] == b"MZ" and len(header) >= 64:
        at = struct.unpack_from("<I", header, 60)[0]
        need(64 <= at <= len(header) - 26 and header[at:at + 4] == b"PE\0\0", "invalid PE header")
        machine = struct.unpack_from("<H", header, at + 4)[0]
        characteristics, optional_magic = struct.unpack_from("<HH", header, at + 22)
        arch = {0x8664: "x64", 0xAA64: "arm64"}.get(machine)
        need(arch and optional_magic == 0x20B and characteristics & 2 and not characteristics & 0x2000,
             "expected a PE32+ executable")
        return {"format": "pe", "arch": arch}
    raise ValueError("unrecognized executable image")


def stage_file(tag, stage, stream):
    return f"raw/{tag}.{stage}.{stream}"


def file_receipt(output, filename, raw):
    (output / filename).write_bytes(raw)
    return {"path": filename, "sha256": digest(raw), "size": len(raw)}


def capture_stage(proc, checkout, output, tag, stage, argv, source=None, stdin=None, timeout=30):
    checksum = file_digest(source) if source else None
    environment = dict(os.environ, XRAY_STDLIB_PATH=str(checkout.root / "stdlib"), NO_COLOR="1")
    result = proc.run(argv, cwd=checkout.root, env=environment, stdin=stdin, timeout=timeout)
    need(not source or file_digest(source) == checksum, f"input changed while running {tag}/{stage}")
    record = {"argv": list(map(str, argv)), "source_sha256": checksum, "stdin_sha256": digest(stdin or b""),
              "exit": result.returncode, "timeout": result.timed_out, "timeout_seconds": timeout}
    for stream, raw in (("stdout", result.stdout), ("stderr", result.stderr)):
        record[stream] = file_receipt(output, stage_file(tag, stage, stream), raw)
    return record, result.stdout


def binary_receipt(output, tag, binary, expected):
    with binary.open("rb") as stream:
        raw = stream.read(65536)
    actual = image_identity(raw)
    need(actual == expected, f"native image target differs: {actual}")
    return {"sha256": file_digest(binary), "image": actual,
            "header": file_receipt(output, stage_file(tag, "image", "header"), raw)}


def capture_case(proc, checkout, output, tag, case, binary, image, timeout, build_timeout):
    source = (output if case.source == "all29.xr" else checkout.root) / case.source
    need(file_digest(source) == case.source_sha256, f"input digest changed: {case.source}")
    record = {"source_sha256": case.source_sha256}
    with TemporaryDirectory(prefix="xray-stdlib-native-") as temporary:
        program = Path(temporary) / ("program.exe" if image["format"] == "pe" else "program")
        command = [binary, "run", source]
        if case.args:
            command += ["--", *case.args]
        record["vm"], _ = capture_stage(proc, checkout, output, tag, "vm", command, source, case.stdin, timeout)
        record["build"], _ = capture_stage(
            proc, checkout, output, tag, "build", [binary, "build", "--native", source, "-o", program],
            source, timeout=build_timeout)
        if record["build"]["exit"] == 0 and not record["build"]["timeout"]:
            try:
                record["binary"] = binary_receipt(output, tag, program, image)
            except (OSError, ValueError) as error:
                record["native_failure"] = str(error)
            else:
                record["native"], _ = capture_stage(
                    proc, checkout, output, tag, "native", [program, *case.args], source, case.stdin, timeout)
                need(file_digest(program) == record["binary"]["sha256"], "native executable changed during run")
    return record


def compiler_authority(version, commit, host):
    need(isinstance(version, dict), "invalid compiler version object")
    target = version.get("target", "")
    features = version.get("features", [])
    need(version.get("schema") == 1 and version.get("product") == "xray-lang"
         and version.get("dirty") is False and version.get("buildProfile") == "Release"
         and version.get("commit") == commit and isinstance(target, str) and target.startswith(host + "-")
         and isinstance(features, list) and all(item in features for item in ("vm", "aot")),
         "compiler must be a clean Release of the requested commit with register VM and AOT")
    arches = {"x86_64": "x64", "x64": "x64", "amd64": "x64", "aarch64": "arm64", "arm64": "arm64"}
    arch = arches.get(target.split("-", 1)[1])
    need(arch, "unknown compiler target architecture")
    return arch


def tag_for(index):
    return f"{index:04}"


def capture(args, checkout, cases, suites, assets, all29, proc):
    host = {"darwin": "macos", "win32": "windows"}.get(sys.platform)
    need(host, "capture requires a Windows or macOS runner")
    build_timeout = args.timeout if args.build_timeout is None else args.build_timeout
    need(1 <= args.jobs <= 8 and 0 < args.timeout <= 300 and 0 < build_timeout <= 300,
         "invalid jobs or timeout")
    binary = args.binary.resolve(strict=True)
    output = args.output.resolve()
    output.mkdir()
    (output / "raw").mkdir()
    (output / "all29.xr").write_bytes(all29)
    with binary.open("rb") as stream:
        image = image_identity(stream.read(65536))
    need(image["format"] == HOST_FORMAT[host], "compiler format differs from runner OS")
    version_record, raw = capture_stage(proc, checkout, output, "tool", "version",
                                        [binary, "--version", "--json"], timeout=args.timeout)
    need(version_record["exit"] == 0 and not version_record["timeout"] and not version_record["stderr"]["size"],
         "compiler version command failed")
    version = json.loads(raw)
    need(compiler_authority(version, checkout.commit, host) == image["arch"], "compiler architecture differs")
    compiler_binary = binary_receipt(output, "tool", binary, image)

    def measure(item):
        index, (key, case) = item
        return key, capture_case(proc, checkout, output, tag_for(index), case, binary, image,
                                 args.timeout, build_timeout)

    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        observations = dict(pool.map(measure, enumerate(cases.items())))
    checkout.recheck()
    need(file_digest(binary) == compiler_binary["sha256"], "compiler changed while collecting")
    receipt = {
        "schema": SCHEMA, "host": host, "platform": platform.platform(),
        "commit": checkout.commit, "tree": checkout.tree, "version": version,
        "compiler": compiler_binary, "version_stage": version_record,
        "assets": assets, "suites": suites, "inputs": {k: c.identity() for k, c in cases.items()},
        "base64_correction": args.allow_base64_canonical_correction, "observations": observations,
    }
    save_json(output / "receipt.json", receipt)
    print(f"{host}: recorded {len(observations)} observations")


def read_stream(folder, record, filename):
    need(record["path"] == filename and type(record["size"]) is int and record["size"] >= 0,
         "stream path or size differs")
    path = folder / filename
    need(path.resolve(strict=True).is_relative_to(folder), "artifact file escapes its directory")
    raw = path.read_bytes()
    need(len(raw) == record["size"] and digest(raw) == record["sha256"], f"raw digest differs: {filename}")
    return raw


def verified_binary(folder, binary, tag, host):
    need(SHA.fullmatch(binary["sha256"]), "missing executable digest")
    identity = image_identity(read_stream(folder, binary["header"], stage_file(tag, "image", "header")))
    need(identity == binary["image"] and identity["format"] == HOST_FORMAT[host], "wrong executable image")
    return identity


@dataclass
class Lane:
    exit: int
    timeout: bool
    stdout: bytes
    stderr: bytes


def verified_stage(folder, record, tag, stage, digest_to_check, stdin=b""):
    need(record["source_sha256"] == digest_to_check, "stage source digest differs")
    need(record["stdin_sha256"] == digest(stdin), "stage stdin digest differs")
    need(type(record["exit"]) is int and type(record["timeout"]) is bool, "invalid exit or timeout")
    need(isinstance(record["argv"], list) and record["argv"] and
         all(isinstance(arg, str) and arg for arg in record["argv"]), "missing process arguments")
    streams = [read_stream(folder, record[x], stage_file(tag, stage, x)) for x in ("stdout", "stderr")]
    return Lane(record["exit"], record["timeout"], *streams)


def expected_commands(vm, build, native, compiler, case, host):
    def normalized(path):
        return path.replace("\\", "/")
    run, compile = vm["argv"], build["argv"]
    need(len(run) >= 3 and run[:2] == [compiler, "run"] and
         run[3:] == (["--", *case.args] if case.args else []) and
         ("/" + normalized(run[2])).endswith("/" + case.source),
         "unexpected register VM invocation")
    need(len(compile) == 6 and compile[:3] == [compiler, "build", "--native"] and
         compile[3:5] == [run[2], "-o"], "unexpected native build invocation")
    need(normalized(compile[5]).endswith("/program.exe" if host == "windows" else "/program"),
         "wrong native executable name")
    if native is not None:
        need(native["argv"] == [compile[5], *case.args], "native invocation differs from built image")


@dataclass
class Outcome:
    status: str
    streams: tuple[bytes, bytes] | None = None
    detail: object = None


def evaluate(case, vm, build, native, parse_observations):
    if any(lane and lane.timeout for lane in (vm, build, native)):
        return Outcome("timeout")
    if case.native_rejection:
        return Outcome("declared_native_rejection")
    if build.exit:
        return Outcome("native_build_failed", detail=build.exit)
    if native is None:
        return Outcome("missing_native_execution")
    if vm.exit or native.exit:
        return Outcome("execution_failed", detail=[vm.exit, native.exit])
    if (vm.stdout, vm.stderr) != (native.stdout, native.stderr):
        return Outcome("within_host_difference")
    if vm.stderr:
        return Outcome("unexpected_stderr")
    if case.expected_stdout is not None and vm.stdout != case.expected_stdout:
        return Outcome("stdout_oracle_disagreement")
    if case.base64_policy_required:
        return Outcome("base64_correction_requires_authorization")
    if not case.required_oracle_complete:
        return Outcome("required_oracle_incomplete")
    deltas = None
    if case.required:
        try:
            rows = {row["case"]: row for row in parse_observations(vm.stdout, case.source)}
            wrong = {
                key: {"actual": rows.get(key), "expected": value}
                for key, value in case.required.items()
                if canonical_json(value) != canonical_json(rows.get(key))
            }
        except (ValueError, TypeError) as error:
            return Outcome("invalid_semantic_observation", detail=str(error))
        if wrong:
            return Outcome("semantic_oracle_disagreement", detail=wrong)
        deltas = {
            key: {"actual": value, "legacy": case.captured[key]}
            for key, value in rows.items()
            if key in case.captured and canonical_json(value) != canonical_json(case.captured[key])
        }
    return Outcome("pass", (vm.stdout, vm.stderr), deltas)


def host_outcomes(folder, host, checkout, cases, suites, assets, correction, parse_observations):
    if folder is None:
        return "missing", {}
    folder = folder.resolve()
    if not (folder / "receipt.json").is_file():
        return "missing", {}
    try:
        receipt_file = folder / "receipt.json"
        need(receipt_file.resolve(strict=True).is_relative_to(folder), "receipt file escapes its directory")
        receipt = json.loads(receipt_file.read_bytes())
        need(type(receipt["schema"]) is int and receipt["schema"] == SCHEMA and receipt["host"] == host and
             receipt["commit"] == checkout.commit and receipt["tree"] == checkout.tree,
             "receipt schema, host or exact Git authority differs")
        need(receipt["assets"] == assets and receipt["suites"] == suites and
             receipt["base64_correction"] is correction and
             receipt["inputs"] == {k: c.identity() for k, c in cases.items()},
             "receipt inputs differ from the independently rebuilt manifest")
        all29_copy = folder / "all29.xr"
        need(all29_copy.resolve(strict=True).is_relative_to(folder) and file_digest(all29_copy) == ALL29_SHA,
             "all29 artifact source differs")
        version_stage = receipt["version_stage"]
        lane = verified_stage(folder, version_stage, "tool", "version", None)
        version = json.loads(lane.stdout)
        need(not lane.timeout and lane.exit == 0 and not lane.stderr and version == receipt["version"]
             and len(version_stage["argv"]) == 3 and version_stage["argv"][1:] == ["--version", "--json"],
             "compiler version execution differs")
        compiler = version_stage["argv"][0]
        image = verified_binary(folder, receipt["compiler"], "tool", host)
        need(compiler_authority(version, checkout.commit, host) == image["arch"], "compiler architecture differs")
        need(isinstance(receipt["platform"], str) and receipt["platform"], "missing runner identity")
        records = receipt["observations"]
        need(isinstance(records, dict) and records.keys() <= cases.keys(), "unexpected observation key")
    except (KeyError, IndexError, TypeError, ValueError, OSError) as error:
        return f"invalid: {error}", {}
    outcomes = {}
    for index, (key, case) in enumerate(cases.items()):
        if key not in records:
            continue
        try:
            tag = tag_for(index)
            record = records[key]
            need(record["source_sha256"] == case.source_sha256, "case source digest differs")
            vm = verified_stage(folder, record["vm"], tag, "vm", case.source_sha256, case.stdin)
            build = verified_stage(folder, record["build"], tag, "build", case.source_sha256)
            native = None
            expected_commands(record["vm"], record["build"], record.get("native"), compiler, case, host)
            if "native" in record:
                need(not build.timeout and not build.exit, "native execution without successful build")
                need(verified_binary(folder, record["binary"], tag, host) == image,
                     "native executable architecture differs from compiler")
                native = verified_stage(folder, record["native"], tag, "native", case.source_sha256, case.stdin)
            outcomes[key] = evaluate(case, vm, build, native, parse_observations)
        except (KeyError, IndexError, TypeError, ValueError, OSError) as error:
            outcomes[key] = Outcome("invalid", detail=str(error))
    return "verified", outcomes


def cross_host(macos, windows):
    if macos is None or windows is None:
        return "missing"
    if macos.status != "pass" or windows.status != "pass":
        return "unqualified"
    return "pass" if macos.streams == windows.streams else "cross_host_difference"


def reduce_cases(cases, suites, outcomes):
    def describe(outcome):
        if outcome is None:
            return {"status": "missing"}
        return {"status": outcome.status, "detail": outcome.detail}

    rows = {}
    for key in cases:
        macos, windows = (outcomes[host].get(key) for host in ("macos", "windows"))
        rows[key] = {
            "macos": describe(macos),
            "windows": describe(windows),
            "cross_host": cross_host(macos, windows),
        }
    local = {}
    for host, results in outcomes.items():
        passes = {key for key, result in results.items() if result.status == "pass"}
        local[host] = {
            "primary": sum(suite["primary"] in passes for suite in suites.values()),
            "full_suites": sum({suite["primary"], *suite["diff"]} <= passes for suite in suites.values()),
            "all29": "all29" in passes,
        }
    passed = {name for name, row in rows.items() if row["cross_host"] == "pass"}
    full = [name for name, suite in suites.items() if {suite["primary"], *suite["diff"]} <= passed]
    return {
        "hosts": local, "case_status": dict(Counter(row["cross_host"] for row in rows.values())),
        "primary_passed": [name for name, suite in suites.items() if suite["primary"] in passed],
        "full_suites_passed": full, "denominator": len(suites), "all29_passed": "all29" in passed,
        "complete": len(full) == len(suites) and "all29" in passed, "cases": rows,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    operations = parser.add_subparsers(dest="operation", required=True)
    record = operations.add_parser("capture")
    record.add_argument("--binary", type=Path, required=True)
    record.add_argument("--jobs", type=int, default=3)
    record.add_argument("--timeout", type=float, default=30, help="per-command timeout in seconds")
    record.add_argument("--build-timeout", type=float, help="native compiler timeout in seconds")
    compare = operations.add_parser("reduce")
    compare.add_argument("--macos", type=Path)
    compare.add_argument("--windows", type=Path)
    for command in (record, compare):
        command.add_argument("--checkout", type=Path, required=True)
        command.add_argument("--commit", required=True)
        command.add_argument("--all29", type=Path, required=True)
        command.add_argument("--output", type=Path, required=True)
        command.add_argument("--allow-base64-canonical-correction", action="store_true")
    args = parser.parse_args()
    try:
        checkout = Checkout(args.checkout, args.commit)
        all29 = args.all29.read_bytes()
        canonical, parse, proc = repo_helpers(checkout)
        cases, suites, assets = inventory(checkout, all29, args.allow_base64_canonical_correction, canonical, parse)
        if args.operation == "capture":
            capture(args, checkout, cases, suites, assets, all29, proc)
            return 0
        outcomes = {}
        controls = {}
        for host in HOST_FORMAT:
            controls[host], outcomes[host] = host_outcomes(
                getattr(args, host), host, checkout, cases, suites, assets,
                args.allow_base64_canonical_correction, parse)
        report = reduce_cases(cases, suites, outcomes)
        report.update(commit=checkout.commit, tree=checkout.tree, receipt_authority=controls)
        save_json(args.output, report)
        print(f"Cross-host full suites {len(report['full_suites_passed'])}/{len(suites)}, all29={report['all29_passed']}")
        return 0 if report["complete"] else 1
    except (KeyError, IndexError, TypeError, ValueError, OSError, subprocess.SubprocessError) as error:
        print(f"stdlib receipt setup failed: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
