#!/usr/bin/env python3
"""Measure the current hosted VM and native stdlib contracts.

The fixed stdlib score uses the original smoke denominator and the published
current contract probes. Every native observation comes from an executable.
AOT refusals are measurements and leave the census exit status unchanged.
Missing probes or failure of the import-free control invalidate the census.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import json
import os
import re
import sys
import tempfile
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Any

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tests/lib"))

from xraytest import proc  # noqa: E402
from stdlib_manifest import load_manifest, load_toml  # noqa: E402
from stdlib_legacy_oracle import parse_observations  # noqa: E402


SCHEMA = 4
PROBE_ROOT = Path("tests/stdlib/contracts")
FIXED_BASELINE = Path("tests/smoke/original-baseline.json")
PROBE_RELATIVE = Path("probes/current.xr")
WORKSPACE_PLACEHOLDER = "<probe-workspace>"
CAPTURE_CHARS = 4000
TIMEOUT = 30.0
BASELINE_SOURCE = 'print("baseline")\n'
DIAGNOSTIC_CODE = re.compile(r"\b(?:[A-Z]\d{4}|XR_[A-Z][A-Z0-9]*_\d+)\b")


@dataclass
class SemanticVerdict:
    ok: bool
    observations: int
    required_observations: list[str]
    errors: list[str]


@dataclass
class CommandResult:
    argv: list[str]
    ok: bool
    returncode: int
    timed_out: bool
    stdout: str
    stderr: str
    stdout_sha256: str
    stderr_sha256: str
    stdout_bytes: int
    stderr_bytes: int
    semantic: SemanticVerdict | None = None


@dataclass
class GeneratedC:
    identical: bool | None
    first_sha256: str
    second_sha256: str
    first: CommandResult
    second: CommandResult | None


@dataclass
class FirstRefusal:
    diagnostic: str
    code: str
    stage: str


@dataclass
class ModuleResult:
    module: str
    probe: str
    probe_present: bool
    check: CommandResult | None = None
    vm: CommandResult | None = None
    native_build: CommandResult | None = None
    aot: CommandResult | None = None
    parity: bool | None = None
    first_refusal: FirstRefusal | None = None
    generated_c: GeneratedC | None = None

    @property
    def passed(self) -> bool:
        return self.parity is True and all(
            stage is not None and stage.ok
            for stage in (self.check, self.vm, self.native_build, self.aot)
        )


def fixed_modules(root: Path, manifest_modules: set[str]) -> list[str]:
    rows = json.loads((root / FIXED_BASELINE).read_text(encoding="utf-8"))["cases"]
    names = {Path(row["id"]).parts[1]: "removed" in row for row in rows if row["id"].startswith("stdlib/")}
    present = {name for name, removed in names.items() if not removed}
    if len(names) != 28 or names.keys() & manifest_modules != present:
        raise ValueError("the fixed baseline must name exactly 28 stdlib modules, "
                         "and those not removed must be in the manifest")
    return sorted(present)


def required_observation_ids(root: Path, module: str) -> tuple[set[str], list[str]]:
    path = root / PROBE_ROOT / module / "contract.toml"
    try:
        contract = load_toml(path)
    except (OSError, ValueError) as exc:
        return set(), [f"{path}: cannot read observation contract: {exc}"]
    rows = contract.get("legacy_behavior")
    if not isinstance(rows, list):
        return set(), [f"{path}: legacy_behavior must be an array"]
    required: set[str] = set()
    errors: list[str] = []
    for index, row in enumerate(rows, 1):
        if not isinstance(row, dict):
            errors.append(f"{path}: legacy_behavior row {index} must be an object")
            continue
        if row.get("classification") != "required":
            continue
        case = row.get("id")
        if not isinstance(case, str) or not case:
            errors.append(f"{path}: required legacy_behavior row {index} has no id")
            continue
        if case in required:
            errors.append(f"{path}: duplicate required observation {case!r}")
            continue
        required.add(case)
    return required, errors


def probe_semantic_verdict(
    stdout: bytes, required: set[str], source: str, contract_errors: list[str] | None = None
) -> SemanticVerdict:
    errors = list(contract_errors or ())
    try:
        observations = parse_observations(stdout, source)
    except ValueError as exc:
        errors.append(str(exc))
        observations = []
    observed = {str(row["case"]) for row in observations}
    for row in observations:
        if row["outcome"] == "value" and row["value"] is False:
            errors.append(f"{source}: observation {row['case']!r} reported value false")
    for case in sorted(required - observed):
        errors.append(f"{source}: required observation {case!r} was not emitted")
    return SemanticVerdict(not errors, len(observations), sorted(required), errors)


def run_command(argv: list, root: Path, timeout: float) -> tuple[CommandResult, proc.ProcResult]:
    environment = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
    result = proc.run(argv, cwd=root, env=environment, timeout=timeout)
    return CommandResult(
        argv=list(map(str, argv)), ok=result.ok, returncode=result.returncode,
        timed_out=result.timed_out,
        stdout=result.stdout_text("replace")[:CAPTURE_CHARS],
        stderr=result.stderr_text("replace")[:CAPTURE_CHARS],
        stdout_sha256=hashlib.sha256(result.stdout).hexdigest(),
        stderr_sha256=hashlib.sha256(result.stderr).hexdigest(),
        stdout_bytes=len(result.stdout), stderr_bytes=len(result.stderr),
    ), result


def first_refusal(stage: str, record: CommandResult, result: proc.ProcResult) -> FirstRefusal:
    diagnostic = next((line for line in result.stderr_text("replace").splitlines() if line.strip()), "")
    if not diagnostic and record.semantic:
        diagnostic = next(iter(record.semantic.errors), "")
    if not diagnostic:
        diagnostic = "timed out" if record.timed_out else f"exit {record.returncode}"
    code = DIAGNOSTIC_CODE.search(diagnostic)
    return FirstRefusal(diagnostic, code.group() if code else "", stage)


def verify_execution(
    record: CommandResult, result: proc.ProcResult, probe: str,
    required: set[str], contract_errors: list[str], expected: bytes | None,
) -> None:
    if expected is None:
        verdict = probe_semantic_verdict(result.stdout, required, probe, contract_errors)
    else:
        errors = [] if result.stdout == expected else [f"{probe}: unexpected control output"]
        verdict = SemanticVerdict(not errors, 0, [], errors)
    if not result.ok:
        verdict.errors.insert(0, "probe did not exit successfully")
    if result.stderr:
        verdict.errors.append("probe wrote to stderr")
    verdict.ok = not verdict.errors
    record.semantic = verdict
    record.ok = verdict.ok


def measure_products(
    module: str, root: Path, xray: Path, workspace: Path, source: Path, timeout: float,
    required: set[str], contract_errors: list[str], expected: bytes | None = None,
) -> ModuleResult:
    result = ModuleResult(module, str(source), source.is_file())
    if not result.probe_present:
        return result
    workspace.mkdir(parents=True, exist_ok=True)
    executable = workspace / ("program.exe" if os.name == "nt" else "program")
    result.check, checked = run_command([xray, "check", source], root, timeout)
    result.vm, vm = run_command([xray, "run", source], root, timeout)
    verify_execution(result.vm, vm, result.probe, required, contract_errors, expected)
    result.native_build, built = run_command(
        [xray, "build", "--native", source, "-o", executable], root, timeout
    )
    stages = [("check", result.check, checked), ("vm", result.vm, vm),
              ("native_build", result.native_build, built)]
    if built.ok and executable.is_file():
        result.aot, aot = run_command([executable], root, timeout)
        verify_execution(result.aot, aot, result.probe, required, contract_errors, expected)
        if vm.ok and aot.ok:
            result.parity = (vm.stdout, vm.stderr) == (aot.stdout, aot.stderr)
        stages.append(("native_run", result.aot, aot))
    elif built.ok:
        result.native_build.ok = False
    for stage, record, raw in stages:
        if not record.ok:
            result.first_refusal = first_refusal(stage, record, raw)
            if stage == "native_build" and built.ok:
                result.first_refusal.diagnostic = "successful build produced no executable"
            break
    return result


def measure_generated_c(
    root: Path, xray: Path, source: Path, output: Path, timeout: float,
) -> GeneratedC:
    # Reusing the path excludes the source and output locations as variables.
    argv = [xray, "build", "-c", source, "-o", output]
    first, _ = run_command(argv, root, timeout)
    if not first.ok or not output.is_file():
        return GeneratedC(None, "", "", first, None)
    before = output.read_bytes()
    output.unlink()
    second, _ = run_command(argv, root, timeout)
    before_hash = hashlib.sha256(before).hexdigest()
    if not second.ok or not output.is_file():
        return GeneratedC(None, before_hash, "", first, second)
    after = output.read_bytes()
    return GeneratedC(before == after, before_hash, hashlib.sha256(after).hexdigest(), first, second)


def measure_module(module: str, root: Path, xray: Path, workspace: Path, timeout: float) -> ModuleResult:
    source = root / PROBE_ROOT / module / PROBE_RELATIVE
    required, errors = required_observation_ids(root, module)
    scratch = workspace / module
    result = measure_products(module, root, xray, scratch, source, timeout, required, errors)
    if result.probe_present:
        result.generated_c = measure_generated_c(root, xray, source, scratch / "program.c", timeout)
    return result


def summarize(results: list[ModuleResult]) -> dict[str, int]:
    return {
        "modules": len(results),
        "probes_missing": sum(not row.probe_present for row in results),
        "vm_ok": sum(row.vm is not None and row.vm.ok for row in results),
        "aot_ok": sum(row.aot is not None and row.aot.ok for row in results),
        "passed": sum(row.passed for row in results),
        "generated_c_identical": sum(
            row.generated_c is not None and row.generated_c.identical is True for row in results
        ),
        "generated_c_divergent": sum(
            row.generated_c is not None and row.generated_c.identical is False for row in results
        ),
    }


def redact_paths(payload: Any, workspace: Path, root: Path, xray: Path) -> Any:
    if isinstance(payload, dict):
        return {key: redact_paths(value, workspace, root, xray) for key, value in payload.items()}
    if isinstance(payload, list):
        return [redact_paths(value, workspace, root, xray) for value in payload]
    if isinstance(payload, str):
        for path, label in ((xray, "<xray-binary>"), (workspace, WORKSPACE_PLACEHOLDER),
                            (root, "<repo-root>")):
            payload = payload.replace(str(path), label).replace(path.as_posix(), label)
    return payload


def source_identity(root: Path, timeout: float) -> dict[str, Any]:
    def git(*args: str) -> str:
        result = proc.run(["git", *args], cwd=root, timeout=timeout, check=True)
        return result.stdout_text().strip()

    return {
        "commit": git("rev-parse", "HEAD"),
        "tree": git("rev-parse", "HEAD^{tree}"),
        "dirty": bool(git("status", "--porcelain", "--untracked-files=normal")),
    }


def compiler_identity(root: Path, xray: Path, timeout: float) -> dict[str, Any]:
    result = proc.run([xray, "--version", "--json"], cwd=root, timeout=timeout, check=True)
    identity = json.loads(result.stdout)
    if not isinstance(identity, dict):
        raise ValueError("compiler identity is not an object")
    return identity


def identity_errors(source: dict[str, Any], compiler: dict[str, Any]) -> list[str]:
    errors = []
    for key in ("commit", "tree"):
        value = source.get(key)
        if not isinstance(value, str) or not re.fullmatch(r"[0-9a-f]{40}", value):
            errors.append(f"source {key} is not a full Git identity")
    if compiler.get("commit") != source.get("commit"):
        errors.append("source and compiler commits differ")
    if source.get("dirty") is not False or compiler.get("dirty") is not False:
        errors.append("source or compiler identity is dirty")
    if compiler.get("schema") != 1 or compiler.get("product") != "xray-lang":
        errors.append("compiler does not identify the current Xray product")
    target = compiler.get("target")
    if compiler.get("buildProfile") != "Release" or not isinstance(target, str) or not target:
        errors.append("compiler does not identify a Release build and host target")
    features = compiler.get("features")
    if not isinstance(features, list) or "vm" not in features or "aot" not in features:
        errors.append("compiler does not identify both vm and aot")
    return errors


def result_record(result: ModuleResult) -> dict[str, Any]:
    return {**asdict(result), "ok": result.passed}


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path("."))
    parser.add_argument("--xray", type=Path, help="Release compiler binary")
    parser.add_argument("--json", type=Path, dest="json_path")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--timeout", type=float, default=TIMEOUT)
    args = parser.parse_args(argv)
    if args.jobs < 1 or not 0 < args.timeout <= TIMEOUT:
        parser.error("jobs must be positive and timeout must be positive and at most 30 seconds")
    root = args.root.resolve()
    xray = args.xray or root / "build" / ("xray.exe" if os.name == "nt" else "xray")
    xray = xray.resolve()
    try:
        source = source_identity(root, args.timeout)
        compiler = compiler_identity(root, xray, args.timeout)
        errors = identity_errors(source, compiler)
        if errors:
            raise ValueError("; ".join(errors))
        manifest = {str(row["name"]) for row in load_manifest(root).modules}
        fixed = fixed_modules(root, manifest)
    except (OSError, ValueError, proc.CommandError) as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        return 1

    with tempfile.TemporaryDirectory(prefix="xray-backend-probe-") as tmp:
        workspace = Path(tmp)
        baseline_source = workspace / "baseline.xr"
        baseline_source.write_text(BASELINE_SOURCE, encoding="utf-8", newline="\n")
        baseline = measure_products("baseline", root, xray, workspace / "baseline",
                                    baseline_source, args.timeout, set(), [], b"baseline\n")
        combined_source = workspace / "combined.xr"
        combined_source.write_text(
            "".join(f"import {module}\n" for module in fixed) + BASELINE_SOURCE,
            encoding="utf-8", newline="\n",
        )
        combined = None
        rows = []
        if baseline.passed:
            combined = measure_products("all-import", root, xray, workspace / "all-import",
                                        combined_source, args.timeout, set(), [], b"baseline\n")
            with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
                futures = [
                    pool.submit(measure_module, module, root, xray, workspace, args.timeout)
                    for module in sorted(manifest)
                ]
                rows = [future.result() for future in futures]
        fixed_rows = [row for row in rows if row.module in fixed]
        payload = redact_paths({
            "schema": SCHEMA, "authority": {"source": source, "compiler": compiler},
            "baseline": result_record(baseline),
            "all_import": result_record(combined) if combined is not None else None,
            "fixed_modules": fixed, "fixed_counts": summarize(fixed_rows),
            "counts": summarize(rows), "modules": [result_record(row) for row in rows],
        }, workspace, root, xray)

    if args.json_path:
        args.json_path.write_text(json.dumps(payload, indent=2, ensure_ascii=False) + "\n",
                                  encoding="utf-8", newline="\n")
    if not baseline.passed:
        print(f"FAIL: import-free control: {baseline.first_refusal}", file=sys.stderr)
        return 1
    print(f"stdlib: {sum(row.passed for row in fixed_rows)}/{len(fixed)} fixed suites passed")
    print(f"all {len(fixed)} imports: {'PASS' if combined.passed else 'GAP'}")
    if combined.first_refusal:
        print(f"  {combined.first_refusal.stage}: {combined.first_refusal.diagnostic}")
    for row in rows:
        state = "PASS" if row.passed else "GAP"
        print(f"{state} {row.module}")
        if row.first_refusal:
            print(f"  {row.first_refusal.stage}: {row.first_refusal.diagnostic}")
        elif row.parity is False:
            print("  VM and native output bytes differ")
    return int(any(not row.probe_present for row in rows))


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
