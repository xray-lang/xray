"""Read a completed local smoke run and derive paired fixed-input scores."""
from __future__ import annotations

from collections import Counter
import hashlib
import json
from pathlib import Path

from acceptance_inputs import _bytes, _git, checkout, digest, run_smoke as smoke, smoke_manifest
import suite_catalog as testing
from xray_progress import present
import xray_crypto_suite as crypto


def _require(condition: bool, reason: str) -> None:
    if not condition:
        raise ValueError(reason)


def _bound_inputs(root, core, sources, cases, original):
    active = {case["id"]: case for case in cases}
    fixed = {case["id"]: case for case in present(original["cases"])}
    programs = [p for p in core["programs"] if p["smoke_ids"] or p["fixed_ids"]]
    for key, table in (("smoke_ids", active), ("fixed_ids", fixed)):
        _require(Counter(k for p in programs for k in p[key]) == Counter(table.keys()),
                 f"incomplete or repeated {key}")
    by_name = {}
    for program in programs:
        names = {active[k]["path"] for k in program["smoke_ids"]}
        _require(len(names) == 1 and len(program["smoke_ids"]) == 2, "missing source companion")
        name, = names
        spec = sources[name]
        _require(name not in by_name and all(fixed[k]["path"] == name for k in program["fixed_ids"]),
                 f"wrong fixed source mapping for {name}")
        key = "import:" + Path(name).stem if spec.group == "stdlib" else name
        path = None if spec.text is not None else name
        data = spec.text.encode() if spec.text is not None else _bytes(root, name)
        _require((program["id"], program["group"], program["path"], program["text"], program["sha256"])
                 == (key, spec.group, path, spec.text, digest(data)), f"source identity changed for {name}")
        by_name[name] = program
    for item in core["support"]:
        _require(digest(_bytes(root, item["path"])) == item["sha256"],
                 f"changed compiler or library input: {item['path']}")
    return by_name


def _commands(case, row, logs):
    native = case["mode"] == "build-run"
    stages = ["build"] if native else []
    if not native or case["expect"] == "pass" or case.get("gap", {}).get("stage") == "suite":
        stages.append("run")
    if "run" in stages and case["path"] in smoke.SINGLE_WORKER_BYTE_CASES:
        stages.append("single-worker")
    if case.get("gap", {}).get("stage") == "suite":
        stages.append("suite")
    elif "suite" in case:
        stages.extend(["suite-compile", "suite-native"] if native else ["suite-vm"])
    if "crypto_suite" in case and case["expect"] == "pass":
        stages.extend(crypto.command_stages(case["mode"]))
    _require([c["stage"] for c in row["commands"]] == stages, f"{case['id']}: incomplete command sequence")
    commands = {}
    for command in row["commands"]:
        stage = command["stage"]
        label = f"{case['id']}/{stage}"
        _require(command["timed_out"] is False and type(command["exit_code"]) is int
                 and isinstance(command["argv"], list) and command["argv"]
                 and all(isinstance(arg, str) for arg in command["argv"]),
                 f"{label}: missing command or timeout")
        streams = []
        for stream in ("stdout", "stderr"):
            data = _bytes(logs, f"{stage}.{stream}")
            _require(digest(data) == command[stream + "_sha256"], f"{label}: stale {stream}")
            streams.append(data)
        result = smoke.proc.ProcResult(tuple(command["argv"]), command["exit_code"], *streams, False)
        if stage not in {"run", "build", "suite"} or (stage == "build" and "run" in stages):
            _require(result.ok, f"{label}: command failed")
        commands[stage] = result
    return commands


def _ordinary(root, binary, case, spec, row, commands, output):
    name = case["path"]
    native = case["mode"] == "build-run"
    first = commands["build" if native else "run"].argv
    _require(len(first) == (5 if native else 3) and Path(first[0]) == binary
             and first[1] == ("build" if native else "run"), f"{name}: wrong executable or operation")
    source = Path(first[2])
    # A server example runs as a copy that names a free port.
    copied = spec.text is not None or case.get("session") is not None
    if not copied:
        _require(source == root / name, f"{name}: wrong source")
    else:
        _require(source.name == "source.xr" and source.parent.parent == output
                 and source.parent.name.startswith("case-"), f"{name}: wrong generated source")
    if native:
        executable = Path(first[4])
        _require(first[3] == "-o" and executable.name in {"program", "program.exe"}
                 and executable.parent.parent == output and executable.parent.name.startswith("case-"),
                 f"{name}: wrong native target")
        if copied:
            _require(executable.parent == source.parent, f"{name}: different generated source directory")
        if "run" in commands:
            _require(commands["run"].argv == (str(executable),), f"{name}: wrong native run")
    stage = "suite" if "suite" in commands else "run" if "run" in commands else "build"
    result = commands[stage]
    stdout = smoke.rooted_file(root, case["stdout"]).read_bytes()
    if stage == "suite":
        _require(result.argv == (str(binary), "test", str(source)), f"{name}: wrong suite input")
        init = commands["run"]
        _require(init.ok and init.stdout == stdout and not init.stderr, f"{name}: broken initializer")
    expected = smoke.expected_traces(case, root) or smoke.expected_channels(case, root) or stdout
    diagnostic = smoke.first_diagnostic(result.stderr, root, source, name)
    status, reason = smoke.classify(case, result, diagnostic, expected, stage)
    _require(status == row["status"] == case["expect"] and diagnostic == row["first_diagnostic"]
             and row["exit_code"] == result.returncode, f"{name}: {reason}")
    if "single-worker" in commands:
        single = commands["single-worker"]
        actual, _ = smoke.classify(case, single, smoke.first_diagnostic(single.stderr, root, source, name),
                                   stdout, "run")
        receipt = row["byte_receipt"]
        _require(single.argv == commands["run"].argv and receipt["workers"] == 1
                 and receipt["stage"] == "single-worker" and receipt["status"] == actual == "pass",
                 f"{name}: failed single-worker byte check")
    return stage


def _suite_product(root, logs, native, commands, name, source, report, emitted):
    """Bind the two executions to the same emitted catalog and requested source."""
    if not native:
        argv = commands[name + "-vm"].argv
        _require(len(argv) == 6 and Path(argv[0]).stem == "lir_test_suite_vm" and
                 argv[1:] == tuple(map(str, (root, root / "stdlib", source, emitted, report))),
                 f"{source}: wrong test driver inputs or projection")
        return
    build = commands["suite-compile" if name == "suite" else name + "-build"].argv
    argv = commands[name + "-native"].argv
    executable = Path(argv[0])
    stem = "suite-native" if name == "suite" else emitted.stem
    _require(len(argv) == 2 and Path(argv[1]) == report and executable.parent == logs
             and executable.stem == stem and str(emitted) in build
             and (str(executable) in build or "/Fe:" + str(executable) in build),
             f"{source}: native catalog does not use its VM projection")


def _suite(root, case, row, logs, emitted, commands):
    native = case["mode"] == "build-run"
    engine = "native" if native else "vm"
    key = "suite" if "suite" in case else "crypto_suite"
    receipt = row[key]
    report = Path(receipt["report"])
    prefix = "suite" if key == "suite" else "crypto"
    _require(report == logs / f"{prefix}-{engine}.json" and receipt["executed"] is True
             and receipt["engine"] == engine and receipt["matches_vm"] is native
             and receipt["status"] == "pass", f"{case['id']}: invalid suite receipt")
    raw = _bytes(logs, report.name)
    _require(receipt["report_sha256"] == digest(raw) and receipt["catalog"] == json.loads(raw),
             f"{case['id']}: invalid suite report")
    if native:
        _require(_bytes(emitted, f"{prefix}-vm.json") == raw, f"{case['id']}: catalog bytes differ")
    if key == "suite":
        _suite_product(root, logs, native, commands, "suite", case["path"], report, emitted / "suite.c")
        actual = testing.validate_catalog(receipt["catalog"])
        wanted = smoke.expected_catalog(case, root)
        entries = [{k: v for k, v in e.items() if k != "function"} for e in actual["entries"]]
        _require(dict(actual, entries=entries) == wanted, "wrong testing catalog")
        result = commands[f"suite-{engine}"]
        expected = [f"TEST {e['name']} PASS" for e in entries if e["role"] == 1]
        expected.append("original catalog: 6 PASS, 1 SKIP")
        _require(not result.stderr and result.stdout == ("\n".join(expected) + "\n").encode(),
                 "testing suite did not report each passing test")
        generated = {"suite.c": receipt["generated_c_sha256"]}
    else:
        actual = crypto.validate_catalog(receipt["catalog"])
        wanted = smoke.expected_crypto_catalog(case, root)
        for i, original in enumerate(wanted["suites"]):
            part = logs / f"crypto_suite_{i}-{engine}.json"
            _suite_product(root, logs, native, commands, f"crypto-suite-{i}", original["source"],
                           part, emitted / f"crypto_suite_{i}.c")
            result = commands[f"crypto-suite-{i}-{engine}"]
            suite = crypto.read_suite(part, result, original, engine)
            _require(suite == actual["suites"][i] and suite["sourceSha256"] == original["sourceSha256"],
                     f"crypto result differs for {original['source']}")
            if native:
                _require(_bytes(emitted, f"crypto_suite_{i}-vm.json") == part.read_bytes(),
                         f"crypto catalog bytes differ for {original['source']}")
        _require(crypto.passed(case, row), "incomplete crypto suite")
        generated = receipt["generated_c_sha256"]
    for filename, sha in generated.items():
        data = _bytes(emitted, filename)
        _require(data and digest(data) == sha, f"{case['id']}: generated C differs")


def read_smoke(root: Path, core: dict, binary: Path, report: Path, identity: dict) -> dict:
    """Validate a local receipt against its checkout and original per-command logs."""
    root = checkout(root)
    binary, report = binary.resolve(strict=True), report.resolve(strict=True)
    encoded = report.read_bytes()
    payload = json.loads(encoded)
    _require(payload.get("schema") == 1 and payload.get("gate") == "pass",
             f"smoke cannot be credited: {payload.get('gate', 'missing gate')}")
    _require(identity["commit"] == core["head"] == _git(root, "rev-parse", "HEAD").strip()
             and identity["product"] == "xray-lang" and identity["dirty"] is False
             and {"vm", "aot"} <= set(identity["features"]) and payload["identity"] == identity
             and Path(payload["binary"]) == binary and binary.stat().st_mtime_ns <= report.stat().st_mtime_ns,
             "smoke report is from a different source or build")
    with binary.open("rb") as stream:
        binary_sha = hashlib.file_digest(stream, "sha256").hexdigest()
    _require(payload.get("binary_sha256") == binary_sha, "smoke executable changed")
    directory = root / "tests/smoke"
    for key, filename in (("manifest_sha256", "cases.json"),
                          ("original_baseline_sha256", "original-baseline.json")):
        _require(payload.get(key) == digest(_bytes(directory, filename)), f"wrong smoke {key}")
    sources, cases, original = smoke_manifest(root)
    programs = _bound_inputs(root, core, sources, cases, original)
    rows = payload["cases"]
    _require([r["id"] for r in rows] == [c["id"] for c in cases], "incomplete or reordered smoke run")
    counts = Counter(r["status"] for r in rows)
    _require(payload["counts"] == {k: counts[k] for k in ("pass", "fail", "gap", "not_run")}
             and payload["single_worker_byte_failures"] == 0, "wrong smoke tally")
    run_dir = Path(rows[0]["log_directory"]).parent
    _require(run_dir.parent == report.parent and run_dir.name.startswith("run-")
             and run_dir.resolve(strict=True) == run_dir, "wrong smoke log root")
    vm_logs = {}
    paired = {}
    for index, (case, row) in enumerate(zip(cases, rows)):
        name = case["path"]
        spec = sources[name]
        program = programs[name]
        native = case["mode"] == "build-run"
        logs = run_dir / f"{index:03d}"
        _require(Path(row["log_directory"]) == logs and row["executed"] is True
                 and row["group"] == ("native" if native else spec.group), f"{case['id']}: wrong execution")
        _require(row.get("source_sha256") == program["sha256"], f"{case['id']}: stale source digest")
        commands = _commands(case, row, logs)
        stage = _ordinary(root, binary, case, spec, row, commands, report.parent)
        if not native:
            vm_logs[name] = logs
        if row["status"] == "pass" and ("suite" in case or "crypto_suite" in case):
            _suite(root, case, row, logs, vm_logs[name], commands)
        pair = paired.setdefault(program["id"], {"sha256": program["sha256"], "fixed_ids": program["fixed_ids"]})
        pair["native" if native else "vm"] = dict(id=row["id"], status=row["status"], stage=stage,
                                                 first_diagnostic=row["first_diagnostic"],
                                                 commands=row["commands"])
    _require(not smoke.verify_pairs(cases, rows), "failed smoke companion checks")
    metrics = smoke.fixed_metrics(original, cases, rows)
    _require(metrics == payload["metrics"], "reported and independently derived smoke metrics differ")
    return dict(metrics=metrics, counts=payload["counts"], programs=paired, report_sha256=digest(encoded),
                binary_sha256=binary_sha, identity=identity, binary_hash_recorded=True, source_hashes_recorded=True,
                manifest_sha256=payload["manifest_sha256"], original_baseline_sha256=payload["original_baseline_sha256"])
