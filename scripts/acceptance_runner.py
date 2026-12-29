"""Measure identical source inputs through check, the VM and a real native link."""
from __future__ import annotations

import base64
from collections import Counter
from functools import partial
import hashlib
import json
import os
from pathlib import Path, PurePosixPath, PureWindowsPath
import re
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tests/lib"))
from xraytest import platform, scheduler
from xraytest.overflow import overflow_checks
from xray_process import run_child
import acceptance_inputs as inputs
import acceptance_refusals as refusals
import acceptance_reviews as reviews
import acceptance_semantics as semantics
import acceptance_usage as usage
import trace_oracle


STAGES = ("check", "vm", "build", "native")
REGRESSION = {"regression", "regression_fixture"}
ACCEPTED = {"pass", "expected_exception"}
DIAGNOSTIC = re.compile(r"\b(?:E\d{4}|XR_[A-Z][A-Z0-9]*_\d+)\b")
SANITIZER = re.compile(rb"(?:^==\d+==ERROR: (?:Address|Leak)Sanitizer:|^WARNING: ThreadSanitizer:|"
                       rb"^SUMMARY: \w+Sanitizer:|:\d+:\d+: runtime error:)")


def _file(root: Path, name: str) -> Path:
    path = root / name
    if (not name or Path(name).anchor or PurePosixPath(name).as_posix() != name or "\\" in name
            or PurePosixPath(name).is_absolute() or ".." in PurePosixPath(name).parts
            or not path.is_relative_to(root) or path.resolve(strict=True) != path
            or not path.is_file()):
        raise ValueError(f"unsafe corpus path: {name!r}")
    return path


def _first(raw: str, source: Path, root: Path, key: str) -> str:
    """Preserve the entire first diagnostic, including locations and spelling."""
    first = next((line for line in raw.splitlines() if line.strip()), "")
    for spelling in (str(source), source.as_posix()):
        first = first.replace(spelling, key)
    # A diagnostic can point into an imported file instead of the input.
    # Keep its repository path in the same form as the input key. Restrict
    # separator conversion to that location, never the diagnostic text.
    if isinstance(root, PureWindowsPath) and first.startswith(str(root) + "\\"):
        relative = first[len(str(root)) + 1:]
        location = re.match(r"[^:]+\.xr(?=:\d+:\d+:)", relative)
        if location:
            first = location[0].replace("\\", "/") + relative[location.end():]
    return first.replace(str(root) + os.sep, "").replace(root.as_posix() + "/", "")


def _classify(stage: str, rc: int, first: str) -> str:
    if rc < 0 or rc >= 0xC0000000:
        return "crash"
    if not rc:
        return "pass"
    if stage in ("vm", "native") and first.startswith(("[Uncaught Panic]", "[Uncaught Error]")):
        return "exception"
    if stage == "build" and first.startswith(("host compiler discovery failed", "cannot resolve native ",
                                              "cannot create native ", "cannot stage generated C",
                                              "cannot read linked ", "clang-cl was not found")):
        return "host_error"
    if stage in ("vm", "check", "build") and re.search(r":\d+:\d+: error[:\[]", first):
        return "rejected"
    return "failure"


def trace_rule(row: dict, root: Path = inputs.ROOT):
    """Only the original, unmodified paired smoke inputs have a schedule oracle."""
    key = row["id"]
    if row["group"] != "demos" or (key != trace_oracle.CHANNELS and key not in trace_oracle.SOURCES):
        return None
    manifest = json.loads(inputs._bytes(root, "tests/smoke/cases.json"))
    pair = [case for case in manifest["cases"] if case["path"] == key]
    field = "stdout_channels" if key == trace_oracle.CHANNELS else "stdout_traces"
    if (row["path"] != key or row["sha256"] != inputs.digest(inputs._bytes(root, key))
            or row["args"] or row["stdin"] is not None or row["stdin_sha256"] != inputs.digest(b"")
            or row.get("oracle") is not None or len(pair) != 2
            or sorted(c["id"] for c in pair) != row["smoke_ids"]
            or {c["mode"] for c in pair} != {"run", "build-run"}
            or any(c["expect"] != "pass" or c["exit_code"] != 0 for c in pair)
            or pair[0][field] != pair[1][field]):
        raise ValueError(f"{key}: wrong reviewed trace input")
    case = pair[0]
    allowed = trace_oracle.expected_channels(case, root) or trace_oracle.expected_traces(case, root)
    return inputs.digest(inputs._bytes(root, case[field])), allowed


def trace_matches(record: dict, rule) -> bool:
    """Recompute an engine verdict from the complete original streams."""
    digest, allowed = rule
    if record["trace_catalog_sha256"] != digest:
        raise ValueError("different trace catalog")
    raw = semantics.raw_streams(record)
    return record["exit_code"] == 0 and not raw["stderr"] and raw["stdout"] in allowed


def _invoke(stage: str, command: list, env: dict, work: Path, data: bytes, timeout: float,
            source: Path, root: Path, key: str, jobs: int, trace=None, reviewed=False, host_plan=None) -> dict:
    # Recreate the same working directory for each engine, including its temp area.
    cwd = work / "cwd"
    cwd.mkdir()
    temp = cwd / "tmp"
    temp.mkdir()
    env = dict(env, TMP=str(temp), TEMP=str(temp), TMPDIR=str(temp), PWD=str(cwd))
    before = usage.start(jobs)
    started = time.perf_counter_ns()
    with (tempfile.TemporaryFile(dir=work) as stdin, tempfile.TemporaryFile(dir=work) as stdout,
          tempfile.TemporaryFile(dir=work) as stderr):
        stdin.write(data)
        stdin.seek(0)
        rc, status, first = None, "", ""
        argv = list(map(str, command))
        refusal = key in refusals.RULES
        children = []
        observation = {} if reviewed and stage in {"vm", "native"} else None
        fixture = host_plan is not None and stage in {"vm", "native"}
        proof = {}
        launch = dict(cwd=cwd, env=env, timeout=timeout, stdin=stdin, stdout=stdout, stderr=stderr)
        if refusal:
            launch["on_started"] = children.append
        try:
            if fixture:
                def execute(environment, started_child, seconds):
                    return run_child(argv, **dict(launch, env=environment, timeout=seconds,
                                                  on_started=started_child))

                rc, proof = inputs.host_blocking.run_fixture(host_plan, cwd, env, timeout, execute)
            elif observation is not None:
                rc = semantics.observe(key, stage, argv, temp, observation, run_child, **launch)
            else:
                rc = run_child(argv, **launch)
        except subprocess.TimeoutExpired:
            status = "timeout"
        except OSError as error:
            status, first = "host_error", str(error)
        # The process runner has retired descendants before these files are read.
        wall_ns = time.perf_counter_ns() - started
        delta = usage.interval(before)
        record = {"exit_code": rc, "seconds": wall_ns / 1_000_000_000}
        for channel, stream in (("stdout", stdout), ("stderr", stderr)):
            record[channel + "_bytes"] = stream.seek(0, os.SEEK_END)
            stream.seek(0)
            record[channel + "_sha256"] = hashlib.file_digest(stream, "sha256").hexdigest()
        if stage in {"build", "vm"} and rc == 1 and source == work / "source.xr":
            # Preserve the original spelling for a byte-exact diagnostic replay.
            record["temporary_source"] = str(source)
        if refusal:
            record.update(argv=argv, pid=children[0] if len(children) == 1 else None, start_ns=started)
            if stage == "build":
                record["output_absent"] = not os.path.lexists(argv[-1])
            for channel, stream in (("stdout", stdout), ("stderr", stderr)):
                stream.seek(0)
                record[channel + "_base64"] = base64.b64encode(stream.read()).decode("ascii")
        if trace is not None or reviewed or host_plan is not None:
            record["argv"] = argv
            if stage in {"vm", "native"}:
                if fixture:
                    record["host_observation"] = dict(proof, stage=stage, cwd=str(cwd), start_ns=started)
                elif observation is not None:
                    record["observation"] = observation
                else:
                    record["trace_catalog_sha256"] = trace[0]
                for channel, stream in (("stdout", stdout), ("stderr", stderr)):
                    stream.seek(0)
                    record[channel + "_base64"] = base64.b64encode(stream.read()).decode("ascii")
        stderr.seek(0)
        for line in stderr:
            if rc != 0 and not first and line.strip():
                first = _first(line.decode("utf-8", "replace"), source, root, key)
            if SANITIZER.search(line):
                record["sanitizer"] = _first(line.decode("utf-8", "replace"), source, root, key)
                if not status:
                    status = "sanitizer"
                first = first or record["sanitizer"]
                break
    if cwd.resolve(strict=True) != cwd:
        raise ValueError(f"{key}: invalidated working directory")
    cwd.rename(work / stage)
    status = status or _classify(stage, rc, first)
    operation = "emit" if stage == "build" and argv[1:3] == ["build", "-c"] else stage
    usage.report(delta, key, operation, status, wall_ns)
    return dict(record, status=status, first_diagnostic=first)


def _observable(record: dict) -> tuple:
    return record["exit_code"], record["stdout_sha256"], record["stderr_sha256"]


def _apply_oracle(record: dict, expected: dict | None, trace=None, *, reviewed_key=None, stage=None,
                  host_plan=None) -> None:
    if host_plan is not None and record["status"] != "not_run":
        streams = semantics.raw_streams(record)
        if record["status"] == "pass" and not inputs.host_blocking.verify(
                host_plan, record, streams["stdout"], streams["stderr"]):
            record["status"] = "wrong_output"
        return
    if reviewed_key is not None and record["status"] != "not_run":
        if record["status"] == "pass":
            if not semantics.matches(reviewed_key, stage, record):
                record["status"] = "wrong_output"
        else:
            semantics.raw_streams(record)
        return
    if trace is not None and record["status"] != "not_run":
        if not trace_matches(record, trace) and record["status"] == "pass":
            record["status"] = "wrong_output"
        return
    if expected is None or record["status"] not in {"pass", "failure", "exception"}:
        return
    if _observable(record) != (expected["exit"], expected["stdout_sha256"], expected["stderr_sha256"]):
        record["status"] = "wrong_output"
    elif expected["exit"]:
        record["status"] = "expected_exception"


def _test_report(record: dict, report: Path, source: Path, root: Path, key: str) -> None:
    if record["status"] in {"crash", "host_error", "timeout", "sanitizer"}:
        return
    try:
        payload = json.loads(report.read_bytes())
        entry, = payload["files"]
        if (payload["schema"] != 1 or Path(entry["path"]).resolve() != source
                or not isinstance(entry["cases"], list)):
            raise ValueError("invalid test report identity or schema")
        record["file"] = entry
        if not record["first_diagnostic"]:
            message = entry.get("error") or next(
                (c["message"] for c in entry["cases"] if c.get("message")), "")
            record["first_diagnostic"] = _first(message, source, root, key)
    except (OSError, TypeError, ValueError, KeyError) as error:
        record.update(status="invalid_report", report_error=str(error))


def _run(root: Path, row: dict, binary: Path, stdlib: Path, timeout: float, scratch: Path | None,
         stages: tuple[str, ...], jobs: int, checked: bool = False) -> dict:
    key = row["id"]
    result = {field: value for field, value in row.items() if field not in {"text", "test"}}
    result["has_tests"] = row["test"]
    with tempfile.TemporaryDirectory(prefix="xa-", dir=scratch) as directory:
        work = Path(directory).resolve()
        if row["path"] is None:
            source = work / "source.xr"
            source.write_bytes(row["text"].encode("utf-8"))
        else:
            source_root = root
            if "probe_root" in row:
                if key not in refusals.RULES or row["probe_root"] != str(inputs.ROOT) or (root / key).exists():
                    raise ValueError(f"{key}: invalid supplementary source")
                source_root = inputs.ROOT
            source = _file(source_root, row["path"])
        data = b"" if row["stdin"] is None else _file(root, row["stdin"]).read_bytes()
        if hashlib.sha256(data).hexdigest() != row["stdin_sha256"]:
            raise ValueError(f"{key}: stdin changed")
        args, workers = row["args"], row.get("workers", 2)
        if (not isinstance(args, list) or not all(isinstance(a, str) and "\0" not in a for a in args)
                or type(workers) is not int or not 1 <= workers <= 256):
            raise ValueError(f"{key}: invalid arguments or worker count")
        env = dict(os.environ, XRAY_STDLIB_PATH=str(stdlib), NO_COLOR="1",
                   XRAY_BACKTRACE="0", XRAY_WORKERS=str(workers))
        if platform.IS_WINDOWS:
            env["PATH"] = str(binary.parent) + os.pathsep + env.get("PATH", "")
        result["workers"] = workers
        trace = trace_rule(row, root)
        reviewed = semantics.reviewed(row)
        plan = inputs.host_plan(row, sys.platform)
        run = partial(_invoke, env=env, work=work, timeout=timeout, source=source, root=root,
                      key=key, jobs=jobs, trace=trace, reviewed=reviewed, host_plan=plan)

        def verify_input() -> None:
            if hashlib.sha256(source.read_bytes()).hexdigest() != row["sha256"]:
                raise ValueError(f"{key}: source changed")

        verify_input()
        if stages == STAGES:
            result["check"] = run("check", [binary, "check", source], data=b"")
            result["vm"] = run("vm", [binary, "run", source, *args], data=data,
                               timeout=semantics.vm_limit(key, timeout))
            verify_input()
            # A fresh output name only becomes available after the VM has retired.
            output = Path(tempfile.mkdtemp(prefix="link-", dir=work)) / platform.exe_name("program")
            build = result["build"] = run("build", [binary, "build", source, "-o", output], data=b"")
            if build["status"] == "pass" and (not output.is_file() or output.resolve() != output):
                build.update(status="host_error", first_diagnostic="successful build produced no executable")
            if build["status"] == "pass":
                result["native"] = run("native", [output, *args], data=data)
            else:
                result["native"] = {"status": "not_run", "reason": "build failed"}
            for stage in ("vm", "native"):
                _apply_oracle(result[stage], row.get("oracle"), trace,
                              reviewed_key=key if reviewed else None, stage=stage, host_plan=plan)
        if row["test"] or row["group"] in REGRESSION:
            report = work / "tests.json"
            command = [binary, "test", source, "--jobs", "1", "--quiet", "--report", report]
            if checked:
                command.insert(2, overflow_checks(Path(source)))
            result["test"] = run("test", command, data=data)
            _test_report(result["test"], report, source, root, key)
        verify_input()
    return result


def _index(rows: list[dict]) -> dict[str, dict]:
    items = {item["id"]: item for item in rows}
    if not items or len(items) != len(rows) or not all(isinstance(k, str) and k for k in items):
        raise ValueError("empty or duplicate program identities")
    return items


def run_programs(root: Path, programs: list[dict], xray: Path, *, jobs: int = 4, timeout: float = 30,
                 scratch: Path | None = None, stdlib: Path | None = None, on_done=None) -> list[dict]:
    """Measure every backend and collect test declarations in the same pass."""
    return _schedule(root, programs, xray, STAGES, jobs, timeout, scratch, stdlib, on_done)


def run_regression_tests(root: Path, programs: list[dict], xray: Path, *, jobs: int = 4,
                         timeout: float = 30) -> list[dict]:
    """Run only the test stage for a standalone regression assertion check."""
    if any(row["group"] not in REGRESSION for row in programs):
        raise ValueError("non-regression input to the test stage")
    return _schedule(root, programs, xray, ("test",), jobs, timeout, None, None, None, checked=True)


def _schedule(root, programs, xray, stages, jobs, timeout, scratch, stdlib, on_done, *, checked=False) -> list[dict]:
    if type(jobs) is not int or not 1 <= jobs <= 16 or not 0 < timeout <= 30:
        raise ValueError("expected 1..16 jobs and a timeout up to 30 seconds")
    root, xray = root.resolve(strict=True), xray.resolve(strict=True)
    library = (stdlib or root / "stdlib").resolve(strict=True)
    if not xray.is_file() or not library.is_dir():
        raise ValueError("expected the compiler and its standard library")
    rows = _index(programs)
    # A per-tag semaphore still allows unrelated link jobs to compete with a timed observation.
    observations, tasks = [], []
    for key, row in rows.items():
        measure = partial(_run, root, row, xray, library, timeout, scratch, stages, jobs, checked)
        task = scheduler.Task(key, measure, scheduler.RUN if row.get("exclusive") else scheduler.LINK)
        batch = observations if semantics.reviewed(row) else tasks
        batch.append(task)
    completed = scheduler.run_serial(observations, on_done=on_done)
    pool = scheduler.Scheduler({scheduler.LINK: jobs, scheduler.RUN: 1})
    completed.update(pool.run(tasks, on_done=on_done))
    if set(completed) != set(rows):
        raise ValueError("incomplete program results")
    for key, item in completed.items():
        if isinstance(item, Exception):
            raise RuntimeError(f"{key}: {item}") from item
    return [completed[key] for key in sorted(rows)]


def regression_report(rows: list[dict]) -> dict:
    """Publish only complete per-file results from the real test command."""
    files = []
    for row in rows:
        if row["group"] in REGRESSION:
            if "file" not in row["test"]:
                raise ValueError(f"{row['id']}: missing test report ({row['test']['status']})")
            files.append(row["test"]["file"])
    if not files:
        raise ValueError("empty regression report")
    return {"schema": 1, "files": files}


def _reviewed_pair(row: dict) -> bool:
    rule = trace_rule(row)
    return (rule is not None and all(row[k]["status"] == "pass" for k in STAGES)
            and all(trace_matches(row[k], rule) for k in ("vm", "native")))


def schedule_changes(before: dict, current: dict) -> set[str]:
    """Explain only byte changes for the same complete, accepted input on both sides."""
    return {key for key in before.keys() & current.keys()
            if _reviewed_pair(before[key]) and _reviewed_pair(current[key])
            and _input(before[key]) == _input(current[key])
            and any(_observable(before[key][k]) != _observable(current[key][k]) for k in ("vm", "native"))}


def _semantic_pair(row: dict) -> bool:
    if not semantics.reviewed(row) or not all(row[k]["status"] == "pass" for k in STAGES):
        return False
    semantics.validate_pair(row)
    return all(semantics.matches(row["id"], k, row[k]) for k in ("vm", "native"))


def verified_semantics(before: dict, current: dict) -> set[str]:
    """Credit two distinct, complete observations of the same reviewed input."""
    return {key for key in before.keys() & current.keys()
            if _semantic_pair(before[key]) and _semantic_pair(current[key])
            and _input(before[key]) == _input(current[key])
            and semantics.independent(before[key], current[key])}


def _verdict(row: dict) -> str:
    check, vm, build, native = (row[name] for name in STAGES)
    if semantics.reviewed(row):
        if not _semantic_pair(row):
            return "unmatched"
        return "equal" if _observable(vm) == _observable(native) else "semantic_pair"
    if check["status"] == vm["status"] == build["status"] == "rejected":
        line = check["first_diagnostic"]
        if line and line == vm["first_diagnostic"] == build["first_diagnostic"]:
            return "rejected" if DIAGNOSTIC.search(line) else "unnumbered_rejection"
    if trace_rule(row) is not None:
        if not _reviewed_pair(row):
            return "unmatched"
        return "equal" if _observable(vm) == _observable(native) else "reviewed_trace"
    if check["status"] == build["status"] == "pass" and _observable(vm) == _observable(native):
        if vm["status"] == native["status"] and vm["status"] in ACCEPTED:
            return "equal"
        if vm["status"] == native["status"] and vm["status"] in {"failure", "exception"}:
            return "nonzero"
    return "unmatched"


def summarize(rows: list[dict]) -> dict:
    """Only verified successful executions and oracle-confirmed exceptions earn parity."""
    _index(rows)
    supplemental = [r["id"] for r in rows if "probe_root" in r]
    reviewed = {category: [r["id"] for r in rows if r["group"] != "ports"
                           and r["id"] in refusals.RULES and refusals.kind(r["id"]) == category]
                for category in ("source", "lowering")}
    rows = [r for r in rows if "probe_root" not in r]
    totals = Counter(_verdict(row) for row in rows)
    stages = {stage: Counter(r[stage]["status"] for r in rows if stage in r)
              for stage in (*STAGES, "test")}
    reports = [r["test"]["file"] for r in rows if "file" in r.get("test", {})]
    pending = sum(f["tests"] - len(f["cases"]) + f.get("notRun", 0) for f in reports)
    return {"programs": len(rows), "supplemental": supplemental, "reviewed_refusals": reviewed,
            "check": stages["check"]["pass"],
            "vm": sum(stages["vm"][s] for s in ACCEPTED), "build": stages["build"]["pass"],
            "native": sum(stages["native"][s] for s in ACCEPTED),
            "agreement": totals["equal"] + totals["reviewed_trace"],
            "equal": totals["equal"], "reviewed_trace": totals["reviewed_trace"],
            "semantic_pairs": totals["semantic_pair"],
            "rejected": totals["rejected"],
            "unnumbered_rejection": totals["unnumbered_rejection"],
            "nonzero": totals["nonzero"], "unmatched": totals["unmatched"], "pending_tests": pending,
            "stages": {key: dict(sorted(counts.items())) for key, counts in stages.items()}}


def paired_summary(summary: dict, rows: dict, verified: set[str]) -> dict:
    """A single run records potential pairs. Only the four-way check can award them."""
    credited = sum(_verdict(rows[key]) == "semantic_pair" for key in verified)
    return dict(summary, reviewed_semantic=credited, agreement=summary["agreement"] + credited)


def _cases(row: dict) -> dict[str, str]:
    cases = row.get("test", {}).get("file", {}).get("cases", [])
    entries = {case["name"]: case["status"] for case in cases}
    if len(entries) != len(cases):
        raise ValueError(f"{row['id']}: duplicate test cases")
    return entries


def _input(row: dict) -> dict:
    """Use the same input identity for a program specification and its execution row."""
    key = {name: row[name] for name in ("id", "group", "path", "sha256", "args", "stdin", "stdin_sha256")}
    tests = row["has_tests"] if "has_tests" in row else row["test"]
    if type(tests) is not bool:
        raise ValueError(f"{row['id']}: missing test declaration identity")
    if row.get("text") is not None and hashlib.sha256(row["text"].encode()).hexdigest() != row["sha256"]:
        raise ValueError(f"{row['id']}: generated source differs from its digest")
    return dict(key, has_tests=tests, workers=row.get("workers", 2), exclusive=row.get("exclusive", False),
                host_fixture=row.get("host_fixture"),
                oracle=row.get("oracle"), fixed_ids=row.get("fixed_ids", []), smoke_ids=row.get("smoke_ids", []))


def input_changes(baseline: list[dict], candidate: list[dict]) -> list[dict]:
    """Account for each input once, including both endpoints of a possible rename."""
    before, current = _index(baseline), _index(candidate)
    changes = []
    for key in sorted(before.keys() | current.keys()):
        left = _input(before[key]) if key in before else None
        right = _input(current[key]) if key in current else None
        if left != right:
            kind = "added" if left is None else "removed" if right is None else "changed"
            fields = [k for k in left if left[k] != right[k]] if kind == "changed" else []
            changes.append(dict(id=key, change=kind, before=left, after=right, fields=fields))
    return changes


def _complete_outcome(row: dict) -> tuple:
    """Bind an observation to a whole successful pair, never a mix of two executions."""
    if _verdict(row) != "equal" or row["has_tests"] or row["group"] in REGRESSION:
        raise ValueError(f"{row['id']}: samples require successful, matching backend runs")
    result = []
    for name in STAGES:
        stage = row[name]
        if (stage["status"] != "pass" or stage["exit_code"] != 0 or stage["first_diagnostic"]
                or "sanitizer" in stage):
            raise ValueError(f"{row['id']}: invalid {name} sample")
        for stream in ("stdout", "stderr"):
            size, digest = stage[stream + "_bytes"], stage[stream + "_sha256"]
            if (type(size) is not int or size < 0 or not re.fullmatch("[0-9a-f]{64}", digest)
                    or (size == 0) != (digest == hashlib.sha256(b"").hexdigest())):
                raise ValueError(f"{row['id']}: invalid {name} {stream}")
        if name in ("vm", "native") and row.get("oracle"):
            check = stage.copy()
            _apply_oracle(check, row["oracle"])
            if check["status"] != "pass":
                raise ValueError(f"{row['id']}: sample disagrees with oracle")
        result.append((*_observable(stage), stage["stdout_bytes"], stage["stderr_bytes"]))
    return tuple(result)


def sample_history(samples: list[dict], candidate: dict) -> dict:
    """Explain whole observed pairs from validated JSONL rows without waiving a regression."""
    if len(samples) < 2:
        raise ValueError("expected repeated baseline observations")
    reference = samples[0]
    seen = {}
    receipts = set()
    for index, sample in enumerate([*samples, candidate]):
        for field in ("binary_sha256", "environment_sha256", "receipt_sha256"):
            if not re.fullmatch("[0-9a-f]{64}", sample[field]):
                raise ValueError(f"invalid sample {field}")
        receipt = sample["receipt_sha256"]
        raw = json.dumps(sample["row"], ensure_ascii=False, sort_keys=True, separators=(",", ":"), allow_nan=False)
        if receipt != hashlib.sha256((raw + "\n").encode()).hexdigest():
            raise ValueError("sample row differs from its receipt")
        if receipt in receipts:
            raise ValueError("duplicate sample receipt")
        receipts.add(receipt)
        if (sample["environment_sha256"] != reference["environment_sha256"]
                or _input(sample["row"]) != _input(reference["row"])):
            raise ValueError("different input or environment")
        outcome = _complete_outcome(sample["row"])
        if index < len(samples):
            if sample["binary_sha256"] != reference["binary_sha256"]:
                raise ValueError("different baseline executable")
            seen.setdefault(outcome, []).append(receipt)
    return dict(samples=len(samples), distinct=len(seen), matching_receipts=seen.get(outcome, []))


def _refused(row: dict, stage: str) -> bool:
    """The compiler stopped here. A program that ran and failed does not say what the build says."""
    record, build = row.get(stage), row["build"]
    if not record or record["status"] not in {"rejected", "failure", "wrong_output"} or record["exit_code"] != 1:
        return False
    if stage in {"check", "build"}:
        return bool(record["first_diagnostic"])
    return _refused(row, "build") and record["first_diagnostic"] == build["first_diagnostic"]


def stated_refusals(rows: dict[str, dict], records: dict[str, dict]) -> dict[str, str]:
    """A refusal is stated for one exact input. A later version of the program needs another review."""
    return {key: entry["refusal"] for key, entry in records.items() if "refusal" in entry and key in rows
            and entry["input"] == reviews.digest(_input(rows[key]))}


def _moved(old: dict, new: dict, line: str | None) -> set[str]:
    """Commands that refused the program before and now refuse it with exactly the reviewed diagnostic."""
    stated = {stage for stage in (*STAGES, "test") if _refused(new, stage) and new[stage]["first_diagnostic"] == line}
    moved = {stage for stage in stated if _refused(old, stage)}
    # The check may find what both backends refused behind it before.
    return moved | (stated & {"check"}) if {"vm", "build"} <= moved else moved


def moved_refusals(baseline: list[dict], candidate: list[dict], records: dict[str, dict]) -> dict[str, dict]:
    """Propose a review for each unchanged program that is refused with another diagnostic."""
    before, current = _index(baseline), _index(candidate)
    stated = stated_refusals(current, records)
    proposals = {}
    for key in sorted(before.keys() & current.keys()):
        old, new = before[key], current[key]
        if "probe_root" in old or _input(old) != _input(new) or not (_refused(old, "build") and _refused(new, "build")):
            continue
        line = new["build"]["first_diagnostic"]
        if line not in {old["build"]["first_diagnostic"], stated.get(key)}:
            proposals[key] = {"input": reviews.digest(_input(new)), "refusal": line}
    return proposals


def _confirmed_fixture(row: dict) -> bool:
    """A new fixture must satisfy its exact, independent stream and exit expectations."""
    expected = row.get("oracle")
    if not expected or row["check"]["status"] != "pass" or row["build"]["status"] != "pass":
        return False
    target = expected["exit"], expected["stdout_sha256"], expected["stderr_sha256"]
    return all(row[k]["status"] in ACCEPTED and _observable(row[k]) == target for k in ("vm", "native"))


def _host_pair(left: dict, right: dict) -> bool:
    if not (_confirmed_fixture(left) and _confirmed_fixture(right)):
        return False
    runs = [row[stage]["host_observation"] for row in (left, right) for stage in ("vm", "native")]
    return (runs[0]["cwd"] != runs[2]["cwd"]
            and len({(proof["start_ns"], proof["pid"]) for proof in runs}) == 4)


def fails_as_reviewed(row: dict, review: dict) -> bool:
    """A stated exit stands in for an oracle only if both engines fail alike with it."""
    return _verdict(row) in {"nonzero", "equal"} and row["vm"]["exit_code"] == review["exit"]


def _compare_reviewed(key: str, old: dict, new: dict, has_exit: bool) -> list[str]:
    """A rewritten program may say something else, but it still has to run as well as before."""
    errors = []
    if not has_exit:
        verdict = _verdict(old)
        # A refusal that gained a number still comes from every stage alike.
        kept = {verdict, "equal", "semantic_pair"} | ({"rejected"} if verdict == "unnumbered_rejection" else set())
        if verdict != "unmatched" and _verdict(new) not in kept:
            errors.append(f"{key}: lost backend agreement")
        for stage in STAGES:
            if old[stage]["status"] != new[stage]["status"] and new[stage]["status"] not in ACCEPTED:
                errors.append(f"{key}: {stage} {old[stage]['status']} -> {new[stage]['status']}")
    if "test" in new and new["test"]["status"] not in {"pass", old.get("test", {}).get("status")}:
        errors.append(f"{key}: test {old.get('test', {}).get('status')} -> {new['test']['status']}")
    previous = _cases(old)
    for name, status in sorted(_cases(new).items()):
        if status not in {"passed", previous.get(name)}:
            errors.append(f"{key}::{name}: {previous.get(name)} -> {status}")
    return errors


def _compare_added(key: str, new: dict, has_exit: bool) -> list[str]:
    errors = []
    if not has_exit and _verdict(new) not in {"equal", "semantic_pair", "rejected", "unnumbered_rejection"}:
        errors.append(f"{key}: new program lacks backend agreement")
    if "test" in new and new["test"]["status"] != "pass":
        file = new["test"].get("file")
        if new["has_tests"] or not file or file.get("error") or file["cases"]:
            errors.append(f"{key}: new test file failed")
    return errors


def _judge(key: str, old: dict | None, new: dict, review: dict) -> list[str]:
    """Judge an added program or a reviewed change on its own."""
    errors = []
    if "exit" in review and not fails_as_reviewed(new, review):
        errors.append(f"{key}: backends do not share the reviewed exit status {review['exit']}")
    if semantics.reviewed(new) and not _semantic_pair(new):
        errors.append(f"{key}: two independent successful executions required")
    if old is None:
        return errors + _compare_added(key, new, "exit" in review)
    return errors + _compare_reviewed(key, old, new, "exit" in review)


def _changed(baseline: list[dict], candidate: list[dict]) -> list[tuple[str, dict | None, dict]]:
    before = {row["id"]: row for row in baseline}
    return [(new["id"], before.get(new["id"]), new) for new in candidate
            if "probe_root" not in new and new["id"] not in refusals.RULES
            and (new["id"] not in before or _input(before[new["id"]]) != _input(new))]


def reviewed_errors(baseline: list[dict], candidate: list[dict], records: dict[str, dict]) -> list[str]:
    """Judge every changed program as if its input were reviewed."""
    return [error for key, old, new in _changed(baseline, candidate)
            for error in _judge(key, old, new, records.get(key, {}))]


def failing_exits(baseline: list[dict], candidate: list[dict], records: dict[str, dict]) -> dict[str, dict]:
    """Propose a review for each changed program that fails alike on both backends and has to state its exit."""
    proposals = {}
    for key, old, new in _changed(baseline, candidate):
        if _verdict(new) != "nonzero":
            continue
        review = {"exit": new["vm"]["exit_code"]}
        entry = {"input": reviews.digest(_input(new))} | review
        if _judge(key, old, new, {}) != _judge(key, old, new, review) and records.get(key) != entry:
            proposals[key] = entry
    return proposals


def compare(baseline_rows: list[dict], rows: list[dict], records: dict[str, dict] | None = None) -> list[str]:
    """An unrelated gain never offsets lost coverage or diagnostic drift."""
    before, current = _index(baseline_rows), _index(rows)
    errors = []
    changes = input_changes(baseline_rows, rows)
    accepted = reviews.accepted(changes, records or {})
    stated = stated_refusals(current, records or {})
    schedules = schedule_changes(before, current)
    verified = verified_semantics(before, current)
    changed = {change["id"] for change in changes}
    for change in changes:
        key = change["id"]
        if key in accepted:
            continue
        if change["change"] == "changed":
            for field in change["fields"]:
                errors.append(f"{key}: changed input {field}: {change['before'][field]!r} -> {change['after'][field]!r}")
        elif change["change"] == "added":
            if not _confirmed_fixture(current[key]):
                errors.append(f"{key}: added program {change['after']['sha256']} requires input review")
        else:
            errors.append(f"{key}: missing program {change['before']['sha256']}")
    for key in sorted(current):
        new = current[key]
        review = accepted.get(key, {})
        if key not in before:
            errors.extend(_judge(key, None, new, review))
            continue
        old = before[key]
        if "probe_root" in old or "probe_root" in new:
            try:
                refusals.verify_transition(old, old, new, new)
            except ValueError as error:
                errors.append(str(error))
            continue
        verdict = _verdict(old)
        # A rule judges one version of its program. If that version is new, it stands on its own two runs.
        ruled = semantics.reviewed(old) or (semantics.reviewed(new) and key not in changed)
        if ruled and key not in verified:
            errors.append(f"{key}: four independent successful executions required")
        if "host_fixture" in old and not _host_pair(old, new):
            errors.append(f"{key}: expected four successful host fixture executions")
        if review:
            errors.extend(_judge(key, old, new, review))
            continue
        reviewed = key in schedules or key in verified
        moved = _moved(old, new, stated.get(key))
        alike = {"vm", "build"} <= moved and (new["check"]["status"] == "pass" or "check" in moved)
        if not reviewed and not alike and verdict != "unmatched" and _verdict(new) not in {verdict, "equal"}:
            errors.append(f"{key}: lost backend agreement")
        for stage in (*STAGES, "test"):
            a, b = old.get(stage), new.get(stage)
            if not a or not b:
                if stage != "test" or a != b:
                    errors.append(f"{key}: missing {stage} observation")
                continue
            if stage in moved:
                continue
            if a["status"] != b["status"]:
                if b["status"] not in ACCEPTED:
                    errors.append(f"{key}: {stage} {a['status']} -> {b['status']}")
            elif b["status"] != "not_run" and (a["exit_code"], a["first_diagnostic"]) != (
                    b["exit_code"], b["first_diagnostic"]):
                errors.append(f"{key}: {stage} exit or first diagnostic changed")
            if (stage in {"vm", "native"} and a["status"] in ACCEPTED and b["status"] in ACCEPTED
                    and not reviewed and _observable(a) != _observable(b)):
                errors.append(f"{key}: {stage} accepted output changed")
        previous, observed = _cases(old), _cases(new)
        for name in sorted(previous.keys() | observed.keys()):
            if previous.get(name) != observed.get(name) and observed.get(name) != "passed":
                errors.append(f"{key}::{name}: {previous.get(name)} -> {observed.get(name)}")
    return errors
