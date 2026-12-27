#!/usr/bin/env python3
"""Measure from the checkout root, then compare two sealed local observations."""

from __future__ import annotations

import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests/smoke"))
import acceptance_inputs as inputs
import check_regression_corpus as regression
import acceptance_reviews as reviews
import acceptance_runner as runner
import acceptance_smoke
from xray_progress import fixed_metrics, present

SCHEMA = 1
STRENGTH = ("check", "vm", "build", "native", "agreement", "equal")
EMPTY = inputs.digest(b"")


def encoded(value) -> bytes:
    return (json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"),
                       allow_nan=False) + "\n").encode("utf-8")


def sha256(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def require(condition, message: str) -> None:
    if not condition:
        raise ValueError(message)


def clean_head(root: Path) -> str:
    if inputs._git(root, "status", "--porcelain", "--untracked-files=normal").strip():
        raise ValueError(f"acceptance requires a clean checkout: {root}")
    return inputs._git(root, "rev-parse", "HEAD").strip()


def validate_product(cli: dict, head: str) -> None:
    identity = cli["identity"]
    require(identity["product"] == "xray-lang" and identity["dirty"] is False
            and identity["commit"] == head and re.fullmatch("[0-9a-f]{40}", head)
            and {"vm", "aot"} <= set(identity["features"])
            and identity["target"] and identity["buildProfile"]
            and re.fullmatch("[0-9a-f]{64}", cli["sha256"]),
            "expected the clean checkout's VM and native compiler")


def product(root: Path, binary: Path) -> dict:
    result = subprocess.run([binary, "--version", "--json"], check=True, cwd=root,
                            capture_output=True, timeout=30)
    require(not result.stderr, "unexpected version diagnostics")
    cli = {"identity": json.loads(result.stdout), "sha256": sha256(binary)}
    validate_product(cli, clean_head(root))
    return cli


def validate_stage(row: dict, stage: str, checkout: Path, trace=None, reviewed_key=None, host_plan=None) -> None:
    record = row[stage]
    key = f"{row['id']}: {stage}"
    if stage == "native" and row["build"]["status"] != "pass":
        require(record == {"status": "not_run", "reason": "build failed"},
                f"{key} executed after a failed build")
        return
    status, rc, first = record["status"], record["exit_code"], record["first_diagnostic"]
    require(isinstance(first, str) and math.isfinite(record["seconds"]) and record["seconds"] >= 0
            and (type(rc) is int or rc is None), f"{key} invalid observation")
    for channel in ("stdout", "stderr"):
        size, digest = record[channel + "_bytes"], record[channel + "_sha256"]
        require(type(size) is int and size >= 0 and re.fullmatch("[0-9a-f]{64}", digest)
                and (size == 0) == (digest == EMPTY), f"{key} invalid {channel}")
    if stage == "test" and "file" not in record:
        # A killed process cannot publish a report. Keep the failed observation
        # but never certify a regression file without its per-test results.
        require(row["group"] not in runner.REGRESSION and status in {"timeout", "crash", "sanitizer"},
                f"{key} missing test report")
    elif stage == "test":
        require(status in {"pass", "failure"} and "file" in record, f"{key} missing test report")
        file = record["file"]
        if row["path"] is not None:
            require(Path(file["path"]) == checkout / row["path"], f"{key} wrong test source")
        cases = file["cases"]
        names = {case["name"] for case in cases}
        planned = file["tests"]
        # Session creation and module initialization can fail after discovery.
        # The report counts the full plan but omits pending cases.
        setup_failed = (status == "failure" and file.get("errors") == 1
                        and isinstance(file.get("error"), str) and file["error"]
                        and not any(file.get(field) for field in ("passed", "failed", "timeouts"))
                        and file.get("skipped", 0) == len(cases)
                        and all(case["status"] == "skipped" for case in cases))
        counts = Counter(case["status"] for case in cases)
        if counts["not_run"] or "notRun" in file:
            # An interrupted file lists every unstarted test. Do not let
            # a skip, an omitted result or an unexplained exit stand in for it.
            expected = {"passed": counts["passed"], "failed": counts["failed"],
                        "errors": counts["error"] + bool(file.get("error")),
                        "timeouts": counts["timeout"], "skipped": counts["skipped"],
                        "notRun": counts["not_run"]}
            require(all(type(file.get(k)) is int and file[k] == v for k, v in expected.items()),
                    f"{key} inconsistent interrupted test counts")
            if counts["not_run"]:
                require(status == "failure" and planned == len(cases)
                        and (counts["failed"] or counts["error"] or counts["timeout"]
                             or (isinstance(file.get("error"), str) and file["error"].strip())),
                        f"{key} unexplained unstarted tests")
        require(isinstance(cases, list) and len(names) == len(cases) and all(names)
                and type(planned) is int and (planned == len(cases) or (planned > len(cases) and setup_failed))
                and counts.keys() <= {"passed", "failed", "skipped", "timeout", "error", "not_run"},
                f"{key} invalid test cases")
        if status == "pass":
            require("error" not in file and all(c["status"] in {"passed", "skipped"} for c in cases),
                    f"{key} successful exit contradicts test report")
    if rc is None:
        require(status in {"timeout", "host_error"}, f"{key} missing exit")
    elif "sanitizer" in record:
        require(status == "sanitizer" and record["sanitizer"], f"{key} hidden sanitizer failure")
    elif stage == "build" and rc == 0 and first == "successful build produced no executable":
        require(status == "host_error", f"{key} missing executable")
    else:
        derived = dict(record, status=runner._classify(stage, rc, first))
        if stage in {"vm", "native"}:
            runner._apply_oracle(derived, row.get("oracle"), trace, reviewed_key=reviewed_key, stage=stage,
                                 host_plan=host_plan)
        require(status == derived["status"], f"{key} inconsistent status or oracle")
    if status == "rejected":
        require(first and record["stderr_bytes"], f"{key} missing refusal diagnostic")


def validate_trace_calls(row: dict, root: Path, binary: Path, trace, target=None, host_plan=None) -> None:
    key = row["id"]
    compiler, source = str(binary), str(root / row["path"])
    build = row["build"]["argv"]
    require(row["check"]["argv"] == [compiler, "check", source]
            and row["vm"]["argv"] == [compiler, "run", source]
            and len(build) == 5 and build[:4] == [compiler, "build", source, "-o"]
            and Path(build[4]).is_absolute() and Path(build[4]).stem == "program",
            f"{key}: wrong trace command")
    if row["build"]["status"] == "pass":
        require(row["native"]["argv"] == [build[4]], f"{key}: wrong native trace product")
    if host_plan is not None:
        work = Path(build[4]).parent.parent
        require(work.name.startswith("xa-") and Path(build[4]).parent.name.startswith("link-"),
                f"{key}: wrong host fixture product")
        for stage in ("vm", "native"):
            if row[stage]["status"] == "not_run":
                continue
            proof = row[stage]["host_observation"]
            require(proof["stage"] == stage and proof["cwd"] == str(work / "cwd")
                    and type(proof["start_ns"]) is int and proof["start_ns"] > 0,
                    f"{key}: wrong host observation")
        if row["build"]["status"] == "pass":
            require(row["vm"]["host_observation"]["start_ns"] < row["native"]["host_observation"]["start_ns"],
                    f"{key}: reused host observation")
    elif trace is None:
        runner.semantics.validate_pair(row, target)
    for stage in ("vm", "native"):
        if stage == "native" and row["build"]["status"] != "pass":
            continue
        if trace is None:
            runner.semantics.raw_streams(row[stage])
        else:
            runner.trace_matches(row[stage], trace)


def validate(scope: dict, rows: list[dict], checkout: Path, binary: Path | None = None, target=None) -> dict:
    """Bind every observation to one program, including its invocation and oracle."""
    programs = scope["programs"]
    require(programs and len(programs) == len(rows)
            and scope["groups"] == Counter(p["group"] for p in programs),
            "incomplete acceptance observations")
    for source, row in zip(programs, rows, strict=True):
        key = source["id"]
        expected = {k: v for k, v in source.items() if k not in {"text", "test"}}
        expected.update(has_tests=source["test"], workers=source.get("workers", 2))
        observed = {k: v for k, v in row.items() if k not in (*runner.STAGES, "test")}
        require(observed == expected and re.fullmatch("[0-9a-f]{64}", source["sha256"])
                and re.fullmatch("[0-9a-f]{64}", source["stdin_sha256"]),
                f"{key}: unexpected input, oracle or workers")
        if source["path"] is None:
            require(inputs.digest(source["text"].encode()) == source["sha256"],
                    f"{key}: changed generated source")
        test = source["test"] or source["group"] in runner.REGRESSION
        require(test == ("test" in row), f"{key}: unexpected test coverage")
        trace = runner.trace_rule(row)
        reviewed = runner.semantics.reviewed(row)
        if "probe_root" in row or (key in runner.refusals.RULES and row["group"] != "ports"):
            # `check` knows which of the two reports is the candidate.
            runner.refusals.verify_program(row, checkout, binary, earlier=True)
        system = sys.platform if target is None else {
            "linux": "linux", "macos": "darwin", "windows": "win32"
        }.get(target.partition("-")[0])
        plan = inputs.host_plan(row, system)
        if trace is not None or reviewed or plan is not None:
            require(binary is not None, f"{key}: missing compiler for trace")
            validate_trace_calls(row, checkout, binary, trace, target, plan)
        for stage in runner.STAGES + (("test",) if test else ()):
            validate_stage(row, stage, checkout, trace, key if reviewed else None, plan)
    return runner.summarize(rows)


def regression_evidence(directory: Path, root: Path, core: dict, rows: list[dict], *, write=False) -> dict:
    baseline = directory / "xir_passing.txt"
    raw = directory / "regression.json"
    corpus = root / "tests/regression"
    if write:
        shutil.copyfile(corpus / baseline.name, baseline)
    recorded = regression.read_baseline(baseline)
    require(recorded and len(recorded) == len(set(recorded))
            and sorted(recorded) == core["regression_baseline"], "invalid regression baseline")
    if write:
        status = regression.check_results(core, rows, root=root, baseline=baseline, report=raw)
    payload = json.loads(raw.read_bytes())
    require(payload == runner.regression_report(rows), "regression report differs from test observations")
    expected = {root / p["path"] for p in core["programs"] if p["group"] in runner.REGRESSION}
    passing, failing, files = regression.collect(payload, expected, corpus=corpus)
    missing = sorted(set(recorded) - passing)
    unrecorded = sorted(passing - set(recorded))
    gate = int(bool(missing or unrecorded))
    require(files and (not write or status == gate), "invalid regression gate result")
    return dict(files=files, passed=len(passing), failed=len(failing), missing=missing,
                unrecorded=unrecorded, gate=gate, sha256=sha256(raw), baseline_sha256=sha256(baseline))


def capture_smoke(root: Path, core: dict, binary: Path, report: Path, cli: dict, archive: Path) -> dict:
    """Validate original commands and catalogs before archiving their actual inputs and outputs."""
    verified = acceptance_smoke.read_smoke(root, core, binary, report, cli["identity"])
    require(verified["binary_sha256"] == cli["sha256"], "smoke executable changed")
    data = report.read_bytes()
    require(inputs.digest(data) == verified["report_sha256"], "smoke report changed")
    artifacts = {}
    with zipfile.ZipFile(archive, "x", compression=zipfile.ZIP_DEFLATED) as dest:
        dest.writestr("results.json", data)
        for name in ("cases.json", "original-baseline.json"):
            dest.write(root / "tests/smoke" / name, name)
        for i, row in enumerate(json.loads(data)["cases"]):
            logs = Path(row["log_directory"])
            for path in sorted(logs.iterdir()):
                if path.suffix in {".stdout", ".stderr", ".c", ".json"}:
                    name = f"{i:03d}/{path.name}"
                    raw = inputs._bytes(logs, path.name)
                    dest.writestr(name, raw)
                    if path.suffix in {".c", ".json"}:
                        artifacts[name] = inputs.digest(raw)
    return {k: v for k, v in verified.items() if k != "programs"} | dict(
        sha256=sha256(archive), catalog_artifacts=artifacts)


def validate_smoke_trace(row: dict, case: dict, binary: str, checkout: Path) -> None:
    name = case["path"]
    source = str(checkout / name)
    expected = ["run"]
    commands = row["commands"]
    command = [binary, "run", source]
    if case["mode"] == "build-run":
        expected.insert(0, "build")
        build = commands[0]["argv"]
        require(len(build) == 5 and build[:4] == [binary, "build", source, "-o"]
                and Path(build[4]).stem == "program"
                and Path(build[4]).parent.parent == Path(row["log_directory"]).parent.parent,
                f"{name}: wrong archived native product")
        command = [build[4]]
    if name in inputs.run_smoke.SINGLE_WORKER_BYTE_CASES:
        expected.append("single-worker")
    require(row["status"] == "pass" and [c["stage"] for c in commands] == expected
            and all(c["exit_code"] == 0 and (c["stage"] == "build" or c["argv"] == command)
                    for c in commands), f"{name}: wrong archived trace command")


def load_smoke(directory: Path, report: dict, core: dict, checkout: Path) -> dict:
    """Recompute fixed scores from the archived reports, never from progress counters."""
    info = report["smoke"]
    archive = directory / "smoke.zip"
    require(sha256(archive) == info["sha256"], "smoke originals changed")
    with zipfile.ZipFile(archive) as stored:
        require(len(stored.namelist()) == len(set(stored.namelist())), "duplicate smoke originals")
        for name, digest in info["catalog_artifacts"].items():
            require(inputs.digest(stored.read(name)) == digest, f"{name}: stale smoke catalog evidence")
        data = stored.read("results.json")
        payload = json.loads(data)
        manifest = stored.read("cases.json")
        baseline = stored.read("original-baseline.json")
        cases = json.loads(manifest)["cases"]
        original = json.loads(baseline)
        rows = payload["cases"]
        require(inputs.digest(data) == info["report_sha256"] and payload["gate"] == "pass"
                and payload["identity"] == report["compiler"]["identity"] == info["identity"]
                and info["binary_sha256"] == report["compiler"]["sha256"]
                and payload["binary_sha256"] == info["binary_sha256"]
                and inputs.digest(manifest) == payload["manifest_sha256"] == info["manifest_sha256"]
                and inputs.digest(baseline) == payload["original_baseline_sha256"] == info["original_baseline_sha256"]
                and payload["single_worker_byte_failures"] == 0, "invalid smoke identity")
        programs = core["programs"]
        by_id = {k: p for p in programs for k in p["smoke_ids"]}
        fixed = Counter(k for p in programs for k in p["fixed_ids"])
        require(len(by_id) == sum(len(p["smoke_ids"]) for p in programs)
                and set(by_id) == {c["id"] for c in cases}
                and [r["id"] for r in rows] == sorted(by_id)
                and fixed == Counter(c["id"] for c in present(original["cases"])), "incomplete smoke coverage")
        counts = Counter(row["status"] for row in rows)
        require(info["counts"] == payload["counts"] == {k: counts[k] for k in ("pass", "fail", "gap", "not_run")}
                and counts["pass"] + counts["gap"] == len(rows), "invalid smoke totals")
        current = {c["id"]: c for c in cases}
        trusted = {c["id"]: c for c in json.loads(inputs._bytes(ROOT, "tests/smoke/cases.json"))["cases"]}
        for i, row in enumerate(rows):
            name = row["id"]
            source = by_id[name]
            case = current[name]
            key = "import:" + Path(case["path"]).stem if source["group"] == "stdlib" else case["path"]
            require(source["id"] == key and (name in source["fixed_ids"]) == (name in fixed),
                    f"{name}: wrong smoke input mapping")
            require(row["executed"] is True and row["commands"] and row["status"] == case["expect"]
                    and row["exit_code"] == case["exit_code"]
                    and row["first_diagnostic"] == case.get("gap", {}).get("first_diagnostic", "")
                    and row["source_sha256"] == source["sha256"],
                    f"{name}: incomplete smoke observation")
            trace = runner.trace_rule(source)
            if trace is not None:
                require(case["path"] == key and case == trusted[name], f"{name}: changed smoke trace input")
                validate_smoke_trace(row, case, payload["binary"], checkout)
            for cmd in row["commands"]:
                stage = cmd["stage"]
                require(cmd["timed_out"] is False and cmd["argv"] and type(cmd["exit_code"]) is int,
                        f"{name}: invalid smoke command")
                for stream in ("stdout", "stderr"):
                    raw = stored.read(f"{i:03d}/{stage}.{stream}")
                    require(inputs.digest(raw) == cmd[stream + "_sha256"], f"{name}: stale smoke {stream}")
                if trace is not None and stage in {"run", "single-worker"}:
                    stdout = stored.read(f"{i:03d}/{stage}.stdout")
                    expected = (stdout in trace[1] if stage == "run"
                                else stdout == inputs._bytes(ROOT, case["stdout"]))
                    require(expected and cmd["exit_code"] == 0 and cmd["stderr_sha256"] == EMPTY,
                            f"{name}: invalid archived {stage} trace")
            for suite in ("suite", "crypto_suite"):
                if suite in case and row["status"] == "pass":
                    receipt = row[suite]
                    catalog = stored.read(f"{i:03d}/{Path(receipt['report']).name}")
                    require(inputs.digest(catalog) == receipt["report_sha256"]
                            and json.loads(catalog) == receipt["catalog"], f"{name}: missing suite proof")
        require(fixed_metrics(original, cases, rows) == payload["metrics"] == info["metrics"],
                "wrong fixed smoke metrics")
    return {"original": original, "cases": current, "rows": {r["id"]: r for r in rows}, "binary": payload["binary"]}


def measure(root: Path, binary: Path, output: Path, jobs: int, ports: Path | None,
            scratch: Path | None, smoke_report: Path) -> int:
    cli = product(root, binary)
    if ports:
        clean_head(ports)
    inventory = inputs.discover(root, ports)
    if inventory["core"]["head"] == inputs._git(ROOT, "rev-parse", "HEAD").strip():
        # These tools also measure the baseline, which may hold earlier versions of the programs.
        runner.semantics.require_inventory(inventory["core"]["programs"])
    validate_product(cli, inventory["core"]["head"])
    output.mkdir(parents=True, exist_ok=False)
    manifest = output / "inputs.json"
    manifest.write_bytes(encoded(inventory))
    report = {"schema": SCHEMA, "compiler": cli, "inputs_sha256": sha256(manifest), "scopes": {}}
    report["smoke"] = capture_smoke(root, inventory["core"], binary, smoke_report, cli, output / "smoke.zip")
    load_smoke(output, report, inventory["core"], root)
    print("smoke", json.dumps(report["smoke"]["metrics"], sort_keys=True), flush=True)
    for group, checkout in (("core", root), ("ports", ports)):
        if checkout is None:
            continue
        scope = inventory[group]
        programs = scope["programs"]
        with (output / f"{group}.progress.jsonl").open("xb") as log:
            count = 0

            def save(key, value):
                nonlocal count
                if isinstance(value, Exception):
                    print(f"{key}: {value}", file=sys.stderr, flush=True)
                    return
                log.write(encoded(value))
                log.flush()
                count += 1
                if count % 100 == 0:
                    print(f"{group} {count}/{len(programs)}", flush=True)

            rows = runner.run_programs(checkout, programs, binary, jobs=jobs, scratch=scratch,
                                       stdlib=root / "stdlib", on_done=save)
        summary = validate(scope, rows, checkout, binary, cli["identity"]["target"])
        require(count == len(rows) and clean_head(checkout) == scope["head"]
                and product(root, binary) == cli, "incomplete run, changed checkout or binary")
        observations = output / f"{group}.jsonl"
        with observations.open("xb") as stream:
            for row in rows:
                stream.write(encoded(row))
        report["scopes"][group] = dict(summary=summary, sha256=sha256(observations), root=str(checkout))
        if group == "core":
            report["regression"] = regression_evidence(output, root, scope, rows, write=True)
        print(group, json.dumps(summary, sort_keys=True), flush=True)
    # Complete observations survive a stale ratchet. Partial runs never acquire a report.
    (output / "report.json").write_bytes(encoded(report))
    return report["regression"]["gate"]


def load(directory: Path, *, earlier=False) -> tuple[dict, dict]:
    """With `earlier` the programs with their own rules may be those of before their last change."""
    report = json.loads((directory / "report.json").read_bytes())
    manifest = directory / "inputs.json"
    require(report["schema"] == SCHEMA and report["inputs_sha256"] == sha256(manifest),
            f"{directory}: invalid manifest")
    inventory = json.loads(manifest.read_bytes())
    core = inventory["core"]
    if not earlier:
        runner.semantics.require_inventory(core["programs"])
    runner.refusals.require_inventory(core["programs"])
    validate_product(report["compiler"], core["head"])
    expected = {"core"} if inventory["ports"] is None else {"core", "ports"}
    require(inventory["schema"] == 1 and set(report["scopes"]) == expected,
            f"{directory}: invalid coverage")
    report["smoke_evidence"] = load_smoke(directory, report, core, Path(report["scopes"]["core"]["root"]))
    binary = Path(report["smoke_evidence"]["binary"])
    groups = {}
    for group, evidence in report["scopes"].items():
        path = directory / f"{group}.jsonl"
        require(sha256(path) == evidence["sha256"], f"{group}: observation digest mismatch")
        with path.open("rb") as stream:
            rows = [json.loads(line) for line in stream]
        root = Path(evidence["root"])
        require(root.is_absolute() and validate(inventory[group], rows, root, binary,
                                               report["compiler"]["identity"]["target"]) == evidence["summary"],
                f"{group}: summary mismatch")
        if group == "core":
            require(regression_evidence(directory, root, core, rows) == report["regression"],
                    "regression summary mismatch")
        groups[group] = rows
    report["recorded_tests"] = core["regression_baseline"]
    return report, groups


def _retired(before: dict, after: dict, removed: set[str]) -> tuple[set[str], list[str]]:
    """The cases of the first measurement that this change removes, and what is wrong with their rows."""
    old, new = before["cases"], after["cases"]
    if (before | dict(cases=[]) != after | dict(cases=[]) or len(old) != len(new)
            or any(a != b and a != {k: v for k, v in b.items() if k != "removed"} for a, b in zip(old, new))):
        return set(), ["smoke: original denominator changed"]
    retired = {b["id"] for a, b in zip(old, new) if a != b}
    return retired, [f"smoke: {key}: removed without a review" for key in sorted(retired - removed)]


def compare_smoke(prior: dict, actual: dict, accepted=frozenset(), removed=frozenset()) -> list[str]:
    """`removed` holds the cases of the programs whose removal was reviewed."""
    before, after = prior["smoke_evidence"], actual["smoke_evidence"]
    retired, failures = _retired(before["original"], after["original"], removed)
    earlier = prior["smoke"]["metrics"]
    if retired and not failures:
        # A program that is gone must not hide or explain a change of any other one.
        left = [key for key in before["rows"] if key not in removed]
        earlier = fixed_metrics(after["original"], [before["cases"][key] for key in left],
                                [before["rows"][key] for key in left])
        print(f"smoke removed: {sorted(removed)}")
    for field in ("binary_hash_recorded", "source_hashes_recorded"):
        if prior["smoke"][field] and not actual["smoke"][field]:
            failures.append(f"smoke: lost {field}")
    for key, old in before["rows"].items():
        new = after["rows"].get(key)
        case = before["cases"][key]
        if not new:
            if key not in removed:
                failures.append(f"smoke: {key}: missing execution")
            continue
        if old["status"] == "gap" and new["status"] == "pass":
            continue
        if (old["status"], old["exit_code"], old["first_diagnostic"]) != (
                new["status"], new["exit_code"], new["first_diagnostic"]):
            failures.append(f"smoke: {key}: result or first diagnostic changed")
        if old["status"] != "pass":
            continue
        if case != after["cases"][key]:
            failures.append(f"smoke: {key}: passing case or oracle changed")
        if case["path"] in accepted:
            # The new text was run against its own expected output before archiving.
            continue
        for cmd in old["commands"]:
            stage = cmd["stage"]
            if stage == "run" and (case.get("stdout_traces") or case.get("stdout_channels")):
                # Both schedules were checked against the full trace oracle before archiving.
                continue
            if stage not in {"run", "single-worker"}:
                continue
            other = next((c for c in new["commands"] if c["stage"] == stage), None)
            if not other or runner._observable(cmd) != runner._observable(other):
                failures.append(f"smoke: {key}: {stage} output changed")
    for field in ("original_pass", "original_paired_pass", "original_bytes_equal",
                  "original_failed_demo_repaired"):
        previous, current = earlier[field], actual["smoke"]["metrics"][field]
        print(f"smoke {field}: {previous} -> {current}")
        if current < previous and field != "original_bytes_equal":
            failures.append(f"smoke: {field} fell from {previous} to {current}")
    return failures


def verify_refusal_origins(revision: str, rows: list[dict]) -> None:
    """Determine which inputs were borrowed from the tools checkout from the pinned tree."""
    rules = runner.refusals.RULES
    reviewed = {r["id"]: r for r in rows if r["id"] in rules}
    if not reviewed:
        return
    require(re.fullmatch("[0-9a-f]{40}", revision) and reviewed.keys() == rules.keys(),
            "invalid revision or incomplete refusal inventory")
    files = inputs._git(ROOT, "ls-tree", "-rz", "--full-tree", revision, "--", *sorted(rules))
    objects = {}
    for entry in filter(None, files.split("\0")):
        meta, key = entry.split("\t", 1)
        mode, kind, oid = meta.split()
        require(mode in {"100644", "100755"} and kind == "blob" and key in rules,
                f"{key}: expected an ordinary refusal source")
        objects[key] = oid
    for key, row in reviewed.items():
        data = inputs._bytes(ROOT, key)
        require(inputs.digest(data) == rules[key]["sha256"], f"{key}: changed reference source")
        if key in objects:
            oid = hashlib.sha1(f"blob {len(data)}\0".encode() + data).hexdigest()
            require(objects[key] == oid and "probe_root" not in row,
                    f"{key}: refusal input differs from the measured commit")
        else:
            require(row.get("probe_root") == str(ROOT), f"{key}: missing original refusal probe")


def _others(rows: dict, accepted: set[str], verified: set[str]) -> dict:
    rest = {key: row for key, row in rows.items() if key not in accepted}
    return runner.paired_summary(runner.summarize(list(rest.values())), rest, verified & rest.keys())


def _unreviewed(changes: list[dict], accepted: dict) -> list[dict]:
    """The gate confirms a new program that carries its own expectations by running it."""
    return [c for c in changes if c["id"] not in accepted
            and not (c["change"] == "added" and c["after"]["oracle"])]


def check(baseline: Path, candidate: Path, records: dict[str, dict] | None = None) -> list[str]:
    prior, before = load(baseline, earlier=True)
    actual, after = load(candidate)
    for report, groups in ((prior, before), (actual, after)):
        verify_refusal_origins(report["compiler"]["identity"].get("commit"), groups["core"])
    runner.refusals.require_current(after["core"])
    for field in ("target", "buildProfile"):
        require(prior["compiler"]["identity"][field] == actual["compiler"]["identity"][field],
                f"cannot compare different {field} values")
    # Reviews cover this repository's own programs. The ports have their own history.
    changes = runner.input_changes(before["core"], after["core"])
    accepted = reviews.accepted(changes, records or {})
    stated = runner.stated_refusals(runner._index(after["core"]), records or {})
    moved = runner.moved_refusals(before["core"], after["core"], {})
    restated = {key for key, entry in moved.items() if stated.get(key) == entry["refusal"]}
    tests = {row["id"]: runner._cases(row) for row in after["core"]}
    removed = {case for change in changes if change["change"] == "removed" and change["id"] in accepted
               for case in change["before"]["smoke_ids"]}
    failures = compare_smoke(prior, actual, accepted, removed)
    for name in sorted(set(prior["recorded_tests"]) - set(actual["recorded_tests"])):
        file, _, test = ("tests/regression/" + name).partition("::")
        # A reviewed file may drop a test, but not keep one that stopped passing.
        if file not in accepted or test in tests.get(file, {}):
            failures.append(f"regression: {name}: removed from pass baseline")
    for field in ("missing", "unrecorded"):
        for name in sorted(set(actual["regression"][field]) - set(prior["regression"][field])):
            failures.append(f"regression: {name}: newly {field}")
    print("regression gate:", prior["regression"]["gate"], "->", actual["regression"]["gate"])
    for group in sorted(before):
        if group not in after:
            failures.append(f"{group}: missing inventory")
            continue
        approved = (accepted.keys() | restated) if group == "core" else set()
        failures.extend(f"{group}: {error}" for error in runner.compare(
            before[group], after[group], records if group == "core" else None))
        old, new = runner._index(before[group]), runner._index(after[group])
        differences = runner.schedule_changes(old, new)
        verified = runner.verified_semantics(old, new)
        drops = {k for k in differences | verified if runner._verdict(old[k]) == "equal"
                 and runner._verdict(new[k]) in {"reviewed_trace", "semantic_pair"}}
        if differences:
            print(f"{group} reviewed schedule changes: {sorted(differences)}")
        left = runner.paired_summary(prior["scopes"][group]["summary"], old, verified)
        right = runner.paired_summary(actual["scopes"][group]["summary"], new, verified)
        print(f"{group} verified four-way inputs: {sorted(verified)}, lost byte equality: {sorted(drops)}")
        for metric in ("reviewed_trace", "reviewed_semantic"):
            print(f"{group} {metric}: {left[metric]} -> {right[metric]}")
        for field in STRENGTH:
            print(f"{group} {field}: {left[field]} -> {right[field]}")
        if approved:
            # A reviewed program was judged on its own. Its gain or loss must not
            # move the totals that stand for every other program.
            print(f"{group} reviewed inputs: {sorted(accepted)}")
            print(f"{group} reviewed refusals: {sorted(restated)}")
            left, right = (_others(rows, approved, verified) for rows in (old, new))
        for field in STRENGTH:
            previous, current = left[field], right[field]
            if current < previous and not (field == "equal" and previous - current <= len(drops)):
                failures.append(f"{group}: {field} fell from {previous} to {current}")
    failing = runner.failing_exits(before["core"], after["core"], records or {})
    if failing:
        print(f"{len(failing)} changed programs fail alike on both backends. Before merging, add each one that has to "
              f"fail to {reviews.FILE.name}:\n{reviews.render(failing).decode()}", end="")
    pending = _unreviewed(changes, accepted)
    if pending:
        print(f"{len(pending)} input changes have no review. Before merging, look at each one, then run\n"
              f"  python3 scripts/acceptance_corpus.py review --baseline "
              f"{prior['compiler']['identity'].get('commit')} --record")
    unstated = {key: entry for key, entry in moved.items() if key not in restated}
    if unstated:
        print(f"{len(unstated)} unchanged programs are refused with another diagnostic. Before merging, add each "
              f"one that is intended to {reviews.FILE.name}:\n{reviews.render(unstated).decode()}", end="")
    return failures


def _snapshot(revision: str, folder: Path) -> list[dict]:
    """Read the committed bytes. A working tree can hold converted line endings."""
    subprocess.run(["git", "clone", "--quiet", "--shared", "--no-tags", "--no-checkout", str(ROOT), str(folder)],
                   check=True)
    subprocess.run(["git", "-C", str(folder), "-c", "core.autocrlf=false", "checkout", "--quiet", "--detach",
                    revision], check=True)
    # The gate measures on Linux, where some host fixtures have other expectations.
    return inputs.discover(folder.resolve(strict=True), platform="linux")["core"]["programs"]


def _refusals(root: Path, programs: list[dict], binary: Path, jobs: int) -> dict[str, str]:
    """Find the refused programs quickly. Writing C needs neither a C compiler nor a run."""
    env = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")

    def first(row: dict) -> str | None:
        with tempfile.TemporaryDirectory(prefix="xr-review-") as directory:
            source = root / row["path"] if row["path"] else Path(directory).resolve() / "source.xr"
            if not row["path"]:
                source.write_bytes(row["text"].encode("utf-8"))
            result = subprocess.run([binary, "build", "-c", source, "-o", Path(directory) / "program.c"], env=env,
                                    cwd=directory, stdin=subprocess.DEVNULL, capture_output=True, timeout=60)
            message = result.stderr.decode("utf-8", "replace")
            return runner._first(message, source, root, row["id"]) if result.returncode else None

    with ThreadPoolExecutor(jobs) as pool:
        lines = zip(programs, pool.map(first, programs), strict=True)
        return {row["id"]: line for row, line in lines if line is not None}


def _moved_refusals(folders: list[Path], programs: list[list[dict]], compilers: list[Path], jobs: int,
                    records: dict[str, dict]) -> dict[str, dict]:
    """Run the programs that are refused with another diagnostic exactly as the gate does."""
    for folder, binary in zip(folders, compilers, strict=True):
        product(folder, binary)
    before, after = ({row["id"]: row for row in rows if row["id"] not in runner.refusals.RULES} for rows in programs)
    current = _refusals(folders[1], [row for key, row in after.items() if key in before], compilers[1], jobs)
    previous = _refusals(folders[0], [before[key] for key in current], compilers[0], jobs)
    keys = sorted(key for key, line in previous.items() if line != current[key])
    if not keys:
        return {}
    old, new = (runner.run_programs(folder, [rows[key] for key in keys], binary, jobs=jobs)
                for folder, rows, binary in zip(folders, (before, after), compilers, strict=True))
    return runner.moved_refusals(old, new, records)


def _require_native(root: Path, binary: Path) -> None:
    """A compiler that was copied out of its build folder runs programs but links none."""
    env = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
    with tempfile.TemporaryDirectory(prefix="xr-review-") as directory:
        source = Path(directory).resolve() / "source.xr"
        source.write_bytes(b"print(1)\n")
        result = subprocess.run([binary, "build", source, "-o", source.with_name("program")], env=env, cwd=directory,
                                stdin=subprocess.DEVNULL, capture_output=True, timeout=60)
    first = runner._first(result.stderr.decode("utf-8", "replace"), source, root, "source.xr")
    require(result.returncode == 0, f"{binary} builds no native program: {first}")


def _measured(folders: list[Path], programs: list[list[dict]], changes: list[dict], compilers: list[Path],
              jobs: int) -> list[list[dict]]:
    """Run the added and changed programs on both sides exactly as the gate does."""
    keys = {c["id"] for c in changes if c["change"] != "removed"} - set(runner.refusals.RULES)
    rows = [[row for row in rows if row["id"] in keys] for rows in programs]
    for folder, group, binary in zip(folders, rows, compilers, strict=True):
        if group:
            _require_native(folder, binary)
    return [runner.run_programs(folder, group, binary, jobs=jobs) if group else []
            for folder, group, binary in zip(folders, rows, compilers, strict=True)]


def _stated_exit(root: Path, change: dict) -> dict:
    """A test that has to end with an error states its exit beside the program."""
    path = root / f"{change['after']['path']}.death.json"
    return {"exit": json.loads(path.read_bytes())["exit"]} if path.is_file() else {}


def review(baseline: str, candidate: str, *, write=False, path: Path = reviews.FILE,
           compilers: list[Path] | None = None, jobs: int = 4) -> int:
    """List the changes that a branch makes and the gate would refuse."""
    target = inputs._git(ROOT, "rev-parse", "--verify", candidate + "^{commit}").strip()
    origin = inputs._git(ROOT, "merge-base", baseline, target).strip()
    records = reviews.load(path)
    with tempfile.TemporaryDirectory(prefix="xr-review-") as directory:
        folders = [Path(directory).resolve() / name for name in ("before", "after")]
        before, after = (_snapshot(revision, folder) for revision, folder in zip((origin, target), folders))
        changes = runner.input_changes(before, after)
        accepted = reviews.accepted(changes, records)
        pending = _unreviewed(changes, accepted)
        moved, old, new = {}, [], []
        if compilers:
            runner.semantics.require_inventory(after)
            moved = _moved_refusals(folders, [before, after], compilers, jobs, records)
            old, new = _measured(folders, [before, after], changes, compilers, jobs)
        proposed = dict(records)
        for change in pending:
            key, exits = change["id"], {}
            if change["change"] != "removed":
                previous = records.get(key, {})
                exits = {"exit": previous["exit"]} if "exit" in previous else _stated_exit(folders[1], change)
            proposed[key] = reviews.record(change) | exits
        # What the program does now outweighs what an earlier version of it did.
        failing = runner.failing_exits(old, new, records)
        for row in new:
            entry = proposed.get(row["id"], {})
            if "exit" in entry and not runner.fails_as_reviewed(row, entry):
                proposed[row["id"]] = {"input": entry["input"]}
        proposed.update(moved | failing)
        errors = runner.reviewed_errors(old, new, proposed)
    print(f"{origin[:10]}..{target[:10]}: {len(changes)} input changes, {len(accepted)} reviewed, "
          f"{len(pending)} to review")
    for change in pending:
        detail = f" ({', '.join(change['fields'])})" if change["fields"] else ""
        print(f"  {change['change']} {change['id']}{detail}")
    if compilers:
        print(f"{len(moved)} unchanged programs refused with another diagnostic to review")
        for key, entry in moved.items():
            print(f"  {key} now says: {entry['refusal']}")
        says = {row["id"]: row["vm"]["first_diagnostic"] for row in new}
        print(f"{len(failing)} changed programs fail alike on both backends to review")
        for key, entry in failing.items():
            print(f"  {key} exits with {entry['exit']}: {says[key]}")
        if errors:
            print(f"{len(errors)} errors that no review covers")
            for error in errors:
                print(f"  {error}")
    differs = sorted(key for key in proposed if proposed[key] != records.get(key))
    if not write:
        return int(bool(differs or errors))
    if differs:
        path.write_bytes(reviews.render(proposed))
        print(f"recorded {len(differs)} in {path.name}")
        if not compilers:
            print("Pass --compilers to run the changed programs and to record the exit of those that have to fail.")
    return int(bool(errors))


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    listing = commands.add_parser("list", help="write the complete program inventory to stdout")
    run = commands.add_parser("measure", help="collect observations in a fresh directory")
    for command in (listing, run):
        command.add_argument("--root", type=Path, default=ROOT)
        command.add_argument("--ports", type=Path)
    run.add_argument("--xray", required=True, type=Path)
    run.add_argument("--smoke-report", required=True, type=Path)
    run.add_argument("--output", required=True, type=Path)
    run.add_argument("--jobs", type=int, default=4)
    run.add_argument("--scratch", type=Path)
    compare = commands.add_parser("check", help="fail if any accepted input regresses")
    compare.add_argument("--baseline", type=Path, required=True)
    compare.add_argument("--candidate", type=Path, required=True)
    audit = commands.add_parser("review", help="list the changes between two commits that need a review")
    audit.add_argument("--baseline", default="origin/main", help="commit to compare with, from their merge base")
    audit.add_argument("--candidate", default="HEAD", help="commit that holds the changes")
    audit.add_argument("--record", action="store_true", help="record every listed change as reviewed")
    audit.add_argument("--compilers", nargs=2, type=Path, metavar=("BEFORE", "AFTER"),
                       help="compilers built from the two commits, to run the changed programs and to list "
                            "those that fail and the unchanged ones that are refused with another diagnostic")
    audit.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args(argv)
    try:
        if args.action == "list":
            sys.stdout.buffer.write(encoded(inputs.discover(args.root.resolve(strict=True), args.ports)))
            return 0
        if args.action == "measure":
            return measure(args.root.resolve(strict=True), args.xray.resolve(strict=True), args.output.resolve(), args.jobs,
                           args.ports.resolve(strict=True) if args.ports else None, args.scratch,
                           args.smoke_report.resolve(strict=True))
        if args.action == "review":
            compilers = args.compilers and [binary.resolve(strict=True) for binary in args.compilers]
            return review(args.baseline, args.candidate, write=args.record, compilers=compilers, jobs=args.jobs)
        failures = check(args.baseline, args.candidate, reviews.load())
        for error in failures:
            print(error, file=sys.stderr)
        return int(bool(failures))
    except (OSError, ValueError, KeyError, TypeError, AttributeError, RuntimeError, subprocess.SubprocessError,
            zipfile.BadZipFile) as error:
        print(f"invalid acceptance evidence: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
