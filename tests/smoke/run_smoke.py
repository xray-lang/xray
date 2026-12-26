"""Run public examples with explicit, shrinking known-feature gaps."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import sys
import tempfile
import time
from dataclasses import dataclass
from functools import partial
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.artifacts import attempt_folder, run_attempt
from xraytest import lir_refusal, proc
from xraytest.native_suite import native_suite_command
from xraytest.overflow import overflow_checks
from xraytest.toolchain import add_native_sanitizers
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from xray_progress import SINGLE_WORKER_BYTE_CASES, fixed_metrics
from suite_catalog import SOURCE as TESTING_SOURCE, SuiteCommands, expected_catalog
from xray_crypto_suite import CryptoCommands, expected_catalog as expected_crypto_catalog
import server_session
from trace_oracle import ChannelTrace, expected_channels, expected_traces, verify_pairs


@dataclass(frozen=True)
class Source:
    path: str
    group: str
    mode: str
    text: str | None = None


def readme_blocks(text: str) -> list[str]:
    """Extract every Xray fence, rejecting an unterminated example."""
    blocks, current, fence = [], None, None
    indentation = 0
    for line in text.splitlines(keepends=True):
        if fence is None:
            opener = re.fullmatch(r"( {0,3})(`{3,}|~{3,})([^\r\n]*)", line.rstrip("\r\n"))
            if opener:
                fence = opener[2]
                indentation = len(opener[1])
                language = opener[3].strip().split()
                current = [] if language and language[0] in {"xray", "xr"} else None
        elif re.fullmatch(r" {0,3}" + re.escape(fence[0]) + "{" + str(len(fence)) + r",}[ \t]*",
                          line.rstrip("\r\n")):
            if current is not None:
                blocks.append("".join(current))
            current, fence = None, None
        elif current is not None:
            removed = min(indentation, len(line) - len(line.lstrip(" ")))
            current.append(line[removed:])
    if current is not None:
        raise ValueError("unterminated Xray README fence")
    return blocks


def discover(root: Path) -> dict[str, Source]:
    sources = {}
    for path in sorted((root / "demos").rglob("*.xr")):
        relative = path.relative_to(root).as_posix()
        mode = "check" if "06-networking" in path.parts else "run"
        sources[relative] = Source(relative, "demos", mode)
    for name in ("README.md", "README_CN.md"):
        for number, block in enumerate(readme_blocks((root / name).read_text(encoding="utf-8")), 1):
            key = f"{name}#xray-{number}"
            sources[key] = Source(key, "readme", "run", block)
    for directory in sorted((root / "stdlib").iterdir()):
        if directory.name == "_probe" or not directory.is_dir():
            continue
        entry = directory / f"{directory.name}.xr"
        if entry.is_file():
            key = entry.relative_to(root).as_posix()
            sources[key] = Source(key, "stdlib", "run", f"import {directory.name}\nprint(1)\n")
    for path in sorted((root / "tests/smoke/inputs").glob("*.xr")):
        relative = path.relative_to(root).as_posix()
        sources[relative] = Source(relative, "combined", "run")
    return sources


def rooted_file(root: Path, relative: str) -> Path:
    path = (root / relative).resolve()
    if not path.is_relative_to(root.resolve()) or not path.is_file():
        raise ValueError(f"missing or out-of-tree file: {relative}")
    return path


def load_cases(manifest: Path, root: Path, sources: dict[str, Source]) -> list[dict]:
    data = json.loads(manifest.read_text(encoding="utf-8"))
    if data.get("schema") != 1 or not isinstance(data.get("cases"), list):
        raise ValueError("expected smoke manifest schema 1 and cases array")
    cases = data["cases"]
    ids, primary, native = set(), {}, {}
    for case in cases:
        for key in ("id", "path", "mode", "expect", "exit_code", "stdout"):
            if key not in case:
                raise ValueError(f"missing {key} in case {case!r}")
        name = case["id"]
        if not isinstance(name, str) or not name or name in ids:
            raise ValueError(f"empty or duplicate case id: {name}")
        ids.add(name)
        source = sources.get(case["path"])
        if source is None:
            raise ValueError(f"{name}: source is absent from discovery: {case['path']}")
        if case["mode"] not in {source.mode, "build-run"}:
            raise ValueError(f"{name}: mode does not match the recorded source identity")
        target = native if case["mode"] == "build-run" else primary
        if source.path in target:
            raise ValueError(f"duplicate source/mode: {source.path}")
        target[source.path] = case
        rooted_file(root, case["stdout"])
        traces = expected_traces(case, root) or expected_channels(case, root)
        if traces is not None and rooted_file(root, case["stdout"]).read_bytes() not in traces:
            raise ValueError(f"{name}: stdout oracle is absent from the complete trace set")
        expected_catalog(case, root)
        expected_crypto_catalog(case, root)
        server_session.load(case, root)
        if case["expect"] == "pass":
            if case["exit_code"] != 0 or "gap" in case:
                raise ValueError(f"{name}: pass must exit zero without a gap allowance")
        elif case["expect"] == "gap":
            gap = case.get("gap", {})
            if gap.get("deferred"):
                raise ValueError(f"{name}: both engines must execute; deferred gaps are forbidden")
            if case["exit_code"] != 1 or not gap.get("first_diagnostic"):
                raise ValueError(f"{name}: gap requires exit 1 and its first diagnostic")
            feature = gap.get("feature", "")
            if not re.fullmatch(r"F\d{2}|Task339 M[1-5]", feature):
                raise ValueError(f"{name}: gap requires a feature or target milestone")
            if gap.get("stage") is not None and (gap["stage"] != "suite" or
                    case["path"] != TESTING_SOURCE or case.get("suite") is None):
                raise ValueError(f"{name}: suite gaps require the original testing catalog")
        else:
            raise ValueError(f"{name}: expect must be pass or gap")
    if set(primary) != set(sources):
        raise ValueError(f"unregistered sources: {sorted(set(sources) - set(primary))}")
    required_native = set(primary)
    if set(native) != required_native:
        raise ValueError(f"native companions differ: missing={sorted(required_native - set(native))}, "
                         f"extra={sorted(set(native) - required_native)}")
    for path, case in native.items():
        if (case["expect"], case["exit_code"], case.get("gap")) != (
                primary[path]["expect"], primary[path]["exit_code"], primary[path].get("gap")):
            raise ValueError(f"{case['id']}: both engines must share the same verdict and first diagnostic")
        if case["stdout"] != primary[path]["stdout"]:
            raise ValueError(f"{case['id']}: native and VM must share the same stdout oracle")
        if case.get("stdout_traces") != primary[path].get("stdout_traces"):
            raise ValueError(f"{case['id']}: native and VM must share the complete trace set")
        if case.get("stdout_channels") != primary[path].get("stdout_channels"):
            raise ValueError(f"{case['id']}: native and VM must share the complete channel oracle")
        if case.get("suite") != primary[path].get("suite"):
            raise ValueError(f"{case['id']}: native and VM must share the same suite catalog")
        if case.get("session") != primary[path].get("session"):
            raise ValueError(f"{case['id']}: native and VM must share the same server session")
        if case.get("crypto_suite") != primary[path].get("crypto_suite"):
            raise ValueError(f"{case['id']}: native and VM must share the complete crypto suite")
    return sorted(cases, key=lambda case: case["id"])


def first_diagnostic(stderr: bytes, root: Path, source: Path, label: str) -> str:
    lines = stderr.decode("utf-8", errors="replace").splitlines()
    if not lines:
        return ""
    line = lines[0].replace("\\", "/")
    line = line.replace(source.as_posix(), label)
    return line.replace(root.as_posix() + "/", "")


def classify(case: dict, result: proc.ProcResult, diagnostic: str,
             expected: bytes | tuple[bytes, ...] | ChannelTrace,
             stage: str) -> tuple[str, str]:
    if result.timed_out:
        return "fail", f"{stage} timed out"
    if case["expect"] == "gap":
        if result.returncode == 0:
            return "fail", "gap unexpectedly passed; review output and promote the case"
        if result.returncode != case["exit_code"]:
            return "fail", f"{stage} exit {result.returncode}, expected {case['exit_code']}"
        if case["gap"].get("stage") == "suite" and stage != "suite":
            return "fail", "suite gap changed to an initializer failure"
        gap = case["gap"]
        required_stage = gap.get("stage") or "build"
        if case["mode"] == "build-run" and stage != required_stage:
            return "fail", "native build gap changed to an execution failure"
        if diagnostic != gap["first_diagnostic"]:
            return "fail", f"first diagnostic changed: {diagnostic!r}"
        if result.stdout:
            return "fail", "known rejection unexpectedly produced stdout"
        return "gap", case["gap"]["feature"] + ": " + diagnostic
    if result.returncode != case["exit_code"]:
        return "fail", f"{stage} exit {result.returncode}: {diagnostic}"
    if case["mode"] == "build-run" and stage != "run":
        return "fail", "native executable was not produced"
    if isinstance(expected, (tuple, ChannelTrace)) and result.stdout not in expected:
        return "fail", f"stdout is absent from the reviewed complete traces: {result.stdout!r}"
    if isinstance(expected, bytes) and result.stdout != expected:
        return "fail", f"stdout differs: expected {expected!r}, got {result.stdout!r}"
    if result.stderr:
        return "fail", f"unexpected stderr: {diagnostic}"
    return "pass", "output matches"


def check_lowering_gap(case, result, stage, binary, source, root, work, receipt):
    """Prove the registered refusal before removing this command's working directory."""
    key = "smoke/" + case["path"]
    fixture = lir_refusal.additional_refusals()[key]
    diagnostic = case["gap"]["first_diagnostic"]
    origin = case["path"] if fixture["origin"] == "entry" else "stdlib/" + fixture["origin"]
    if (stage != ("build" if case["mode"] == "build-run" else "run")
            or case["exit_code"] != 1 or case["gap"].get("stage") is not None
            or source != root / fixture["entry"] or fixture["entry"] != case["path"]
            or diagnostic != origin + fixture["diagnostic"]):
        return "fail", "lowering gap changed its program, stage or diagnostic"
    try:
        lir_refusal.require_refusal(binary, key, source, fixture["diagnostic"].encode(), [result],
                                     (work / "program", work / "program.exe", work / "program.c"),
                                     stdlib=root / "stdlib", report=receipt.append)
    except (AssertionError, OSError, ValueError) as error:
        return "fail", str(error)
    return "gap", case["gap"]["feature"] + ": " + diagnostic


def report_refusals(cases, rows, report=print):
    """Publish one checked site only after both engines agreed on the complete refusal."""
    pairs = {}
    for case, row in zip(cases, rows, strict=True):
        if row["status"] == "gap" and "lowering_refusal" in row:
            pairs.setdefault(case["path"], []).append(row)
    failures = []
    for pair in pairs.values():
        if (len(pair) == 2 and {row["commands"][0]["stage"] for row in pair} == {"run", "build"}
                and len({(row["source_sha256"], row["commands"][0]["stderr_sha256"],
                          row["lowering_refusal"]) for row in pair}) == 1):
            report(pair[0]["lowering_refusal"])
        else:
            for row in pair:
                row.update(status="fail", reason="missing or inconsistent lowering refusal")
                failures.append(row)
    return failures


def execute(case: dict, spec: Source, binary: Path, root: Path, work: Path,
            logs: Path, timeout: float, suites: SuiteCommands | None = None,
            crypto_suites: CryptoCommands | None = None, checked: bool = False) -> dict:
    source = root / spec.path
    if spec.text is not None:
        source = work / "source.xr"
        source.write_text(spec.text, encoding="utf-8", newline="\n")
    source_sha256 = hashlib.sha256(source.read_bytes()).hexdigest()
    session, port = server_session.load(case, root), 0
    if session is not None:
        port = server_session.free_port()
        text = server_session.on_port(session, source.read_text(encoding="utf-8"), port)
        source = work / "source.xr"
        source.write_text(text, encoding="utf-8", newline="\n")
    environment = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
    commands = []
    checks = [overflow_checks(source)] if checked else []

    def invoke(stage: str, command: list, *, cwd=root, workers: int | None = None) -> proc.ProcResult:
        started_command = time.monotonic()
        env = environment if workers is None else dict(environment, XRAY_WORKERS=str(workers))
        if stage == "run" and session is not None:
            result = server_session.run(session, port, command, cwd=cwd, env=env, timeout=timeout)
        else:
            result = proc.run(command, cwd=cwd, env=env, timeout=timeout)
        (logs / f"{stage}.stdout").write_bytes(result.stdout)
        (logs / f"{stage}.stderr").write_bytes(result.stderr)
        commands.append({"stage": stage, "argv": [str(arg) for arg in command],
                         "exit_code": result.returncode, "timed_out": result.timed_out,
                         "seconds": time.monotonic() - started_command,
                         "stdout_sha256": hashlib.sha256(result.stdout).hexdigest(),
                         "stderr_sha256": hashlib.sha256(result.stderr).hexdigest()})
        return result

    started = time.monotonic()
    if case["mode"] == "build-run":
        executable = work / ("program.exe" if os.name == "nt" else "program")
        stage = "build"
        result = invoke(stage, [binary, "build", *checks, source, "-o", executable])
        if result.ok and executable.is_file():
            stage = "run"
            program = [executable]
            result = invoke(stage, program)
        elif result.ok:
            return {"id": case["id"], "source_sha256": source_sha256, "group": "native", "status": "fail",
                    "reason": "successful build produced no executable", "commands": commands,
                    "log_directory": str(logs)}
    else:
        # Historical check labels remain part of the fixed denominator only.
        stage = "run"
        program = [binary, stage, *checks, source]
        result = invoke(stage, program)
    byte_receipt = None
    if stage == "run" and spec.path in SINGLE_WORKER_BYTE_CASES:
        ordered = invoke("single-worker", program, workers=1)
        expected = rooted_file(root, case["stdout"]).read_bytes()
        diagnostic = first_diagnostic(ordered.stderr, root, source, spec.path)
        byte_status, byte_reason = classify(case, ordered, diagnostic, expected, stage)
        byte_receipt = {"workers": 1, "stage": "single-worker", "status": byte_status, "reason": byte_reason}
    gap = case.get("gap", {})
    gap_stage = gap.get("stage")
    label = spec.path
    if gap_stage == "suite" and result.ok:
        group = "native" if case["mode"] == "build-run" else spec.group
        failure = {"id": case["id"], "source_sha256": source_sha256, "group": group, "status": "fail", "executed": True,
                   "commands": commands, "log_directory": str(logs)}
        original_stdout = rooted_file(root, case["stdout"]).read_bytes()
        if result.stdout != original_stdout or result.stderr:
            return dict(failure, reason="initializer changed before the known suite gap")
        stage = gap_stage
        result = invoke(stage, [binary, "test", *checks, source])
    diagnostic = first_diagnostic(result.stderr, root, source, label)
    expected = expected_traces(case, root) or expected_channels(case, root) or rooted_file(root, case["stdout"]).read_bytes()
    receipt = []
    if case["expect"] == "gap" and "smoke/" + spec.path in lir_refusal.additional_refusals():
        status, reason = check_lowering_gap(case, result, stage, binary, source, root, work, receipt)
    else:
        status, reason = classify(case, result, diagnostic, expected, stage)
    suite = None
    if case.get("suite") is not None and result.ok and stage in ("run",):
        try:
            suite = (suites or SuiteCommands()).execute(case, root, logs, invoke)
        except (OSError, ValueError, KeyError, TypeError) as error:
            status, reason = "fail", str(error)
            suite = {"status": "fail", "reason": reason, "executed": False}
    row = {"id": case["id"], "source_sha256": source_sha256,
            "group": "native" if case["mode"] == "build-run" else spec.group,
            "status": status, "reason": reason, "executed": True, "exit_code": result.returncode,
            "first_diagnostic": diagnostic, "commands": commands,
            "seconds": round(time.monotonic() - started, 3), "log_directory": str(logs)}
    if receipt:
        row["lowering_refusal"], = receipt
    if byte_receipt is not None:
        row["byte_receipt"] = byte_receipt
    if suite is not None:
        row["suite"] = suite
    if case.get("crypto_suite") is not None and row["status"] == "pass" and stage == "run":
        try:
            row["crypto_suite"] = (crypto_suites or CryptoCommands()).execute(case, root, logs, invoke)
        except (OSError, ValueError, KeyError, TypeError) as error:
            row.update(status="fail", reason=str(error))
            row["crypto_suite"] = {"status": "fail", "reason": str(error), "executed": False}
        row["seconds"] = round(time.monotonic() - started, 3)
    return row


def summary(results: list[dict], metrics: dict) -> str:
    fields = []
    for group in ("demos", "stdlib", "readme", "native", "combined"):
        selected = [row for row in results if row["group"] == group]
        fields.append(f"{group} {sum(row['status'] == 'pass' for row in selected)}/{len(selected)}")
    total = metrics["original_total"]
    fields.extend((
        f"original {metrics['original_pass']}/{total}",
        f"paired {metrics['original_paired_pass']}/{total}",
        f"run-bytes-equal {metrics['original_bytes_equal']}/{total}",
        f"original-failed-demos-repaired {metrics['original_failed_demo_repaired']}/{metrics['original_failed_demo_total']}",
    ))
    return "smoke: " + " ".join(fields)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--root", dest="source_root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--manifest", type=Path)
    parser.add_argument("--timeout", type=float, default=30)
    parser.add_argument("--overflow-checks", action="store_true",
                        help="End a program at an integer overflow; its compiler must know the option")
    parser.add_argument("--suite-vm", type=Path, required=True)
    parser.add_argument("--compiler", type=Path, required=True)
    parser.add_argument("--kind", choices=("msvc", "gnu"), required=True)
    parser.add_argument("--include", type=Path, required=True)
    parser.add_argument("--library", nargs="+", required=True)
    parser.add_argument("--msvc-runtime", default="MultiThreaded")
    add_native_sanitizers(parser)
    args = parser.parse_args()
    root, binary, output = args.source_root.resolve(), args.binary.resolve(), args.output.resolve()
    args.source_root = root
    if not 0 < args.timeout <= 30:
        parser.error("--timeout must be positive and at most 30 seconds")
    manifest = args.manifest or root / "tests/smoke/cases.json"
    baseline_path = root / "tests/smoke/original-baseline.json"
    inputs = {"binary_sha256": binary, "manifest_sha256": manifest, "original_baseline_sha256": baseline_path}

    def fingerprints():
        hashes = {}
        for name, path in inputs.items():
            with path.open("rb") as stream:
                hashes[name] = hashlib.file_digest(stream, "sha256").hexdigest()
        return hashes

    output.mkdir(parents=True, exist_ok=True)
    report = output / "results.json"
    report.write_text(json.dumps({"schema": 1, "gate": "running", "binary": str(binary)}) + "\n",
                      encoding="utf-8")
    try:
        hashes = fingerprints()
        sources = discover(root)
        cases = load_cases(manifest, root, sources)
        baseline = json.loads(baseline_path.read_bytes())
        version = proc.run([binary, "--version", "--json"], cwd=root, timeout=args.timeout)
        if not version.ok:
            raise ValueError("could not identify the smoke executable")
        identity = json.loads(version.stdout)
    except (OSError, ValueError, KeyError, TypeError) as error:
        report.write_text(json.dumps({"schema": 1, "gate": "fail", "error": str(error)}) + "\n",
                          encoding="utf-8")
        print(f"smoke: FAIL manifest: {error}", file=sys.stderr)
        return 1
    log_root = attempt_folder("run-", output)
    results = []
    suite_driver = args.suite_vm.resolve()
    compile_native = partial(native_suite_command, args, optimize=False)
    suites = SuiteCommands(suite_driver, compile_native)
    crypto_suites = CryptoCommands(suite_driver, compile_native)
    for index, case in enumerate(cases):
        logs = log_root / f"{index:03d}"
        logs.mkdir()
        with tempfile.TemporaryDirectory(prefix="case-", dir=output) as directory:
            row = execute(case, sources[case["path"]], binary, root, Path(directory), logs,
                          args.timeout, suites, crypto_suites, args.overflow_checks)
        results.append(row)
        print(f"{row['status'].upper()} {row['id']}: {row['reason']}", flush=True)
    for row in verify_pairs(cases, results) + report_refusals(cases, results):
        print(f"FAIL {row['id']}: {row['reason']}", flush=True)
    byte_failures = 0
    for case, row in zip(cases, results):
        if case["path"] not in SINGLE_WORKER_BYTE_CASES:
            continue
        receipt = row.get("byte_receipt", {"status": "missing", "reason": "could not execute the original program"})
        if receipt["status"] != "pass":
            byte_failures += 1
            print(f"FAIL {row['id']} single-worker bytes: {receipt['reason']}", flush=True)
    metrics = fixed_metrics(baseline, cases, results)
    line = summary(results, metrics)
    counts = {status: sum(row["status"] == status for row in results) for status in ("pass", "gap", "fail")}
    counts["not_run"] = sum(row.get("executed") is False for row in results)
    failed = bool(counts["fail"] or byte_failures)
    if fingerprints() != hashes:
        print("smoke: executable or test inputs changed during the run", file=sys.stderr)
        failed = True
    report.write_text(json.dumps({"schema": 1, "gate": "fail" if failed else "pass", "binary": str(binary),
        **hashes,
        "identity": identity, "summary": line, "counts": counts, "metrics": metrics,
        "single_worker_byte_failures": byte_failures, "cases": results}, indent=2) + "\n", encoding="utf-8")
    print(line)
    print(f"smoke gate: pass={counts['pass']} gap={counts['gap']} fail={counts['fail']} "
          f"not_run={counts['not_run']}")
    return int(failed)


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
