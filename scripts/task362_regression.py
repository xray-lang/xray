"""Task 362 §6.9. Run this same script against both clean Release builds.

    python scripts/task362_regression.py capture --build BASE_BUILD --out BASE
    python scripts/task362_regression.py capture --build NEW_BUILD --out NEW
    python scripts/task362_regression.py compare BASE NEW --out REPORT

Each capture preserves red CTest results for comparison and exits nonzero on
failure. --only NAME is repeatable for diagnosis. A partial comparison never
passes the gate. Run both captures on the same host and retain all three
directories. Suite-only coverage is reported explicitly when a runner exposes
no stable per-case format. The normal test runners still enforce their own
oracles and timeouts. No CTest registration or source tree is modified here.
"""
from __future__ import annotations

import argparse
import ast
import csv
from collections import Counter
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import sys
import xml.etree.ElementTree as ET

from merge_slice import cache_fields, cache_options, junit_outcomes, registry_names

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tests/lib"))
from xraytest import proc

BASE = "e86d3d1646b7aaf283d97953665a1b63f3c74fbc"
FAMILIES = ("lir_cli", "lir_vm", "backend_diff", "compile_error")
MISSING = "not-run"
OBSERVERS = {"run_lir_invoke_try_assert.py", "run_lir_module_state.py", "run_lir_process_exit.py",
             "run_lir_array_native.py", "run_lir_assertions.py", "run_lir_host_environment.py",
             "run_lir_nosuspend_packages.py"}
VM_READERS = {"early-reader", "closure-transitive-storage", "closure-storage-cycle"}
ARRAY_READERS = {"panic_unpublished", "panic_len_unpublished_inline", "panic_fixed_unpublished_length",
                 "panic_display_unpublished"}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def unique(items):
    result = {}
    for key, value in items:
        require(key and key not in result, f"empty or duplicate name: {key}")
        result[key] = value
    return result


def read(path):
    return json.loads(path.read_bytes(), object_pairs_hook=unique)


def save(path, data):
    path.write_bytes((json.dumps(data, indent=2, sort_keys=True) + "\n").encode())


def digest(raw):
    return hashlib.sha256(raw).hexdigest()


def command(*args):
    result = proc.run(args, timeout=60)
    require(result.ok, f"{args}: {result.returncode}, {result.stderr[:1000]!r}")
    return result.stdout


def inventory(raw):
    names = registry_names(raw)
    for family in FAMILIES:
        require(any(family in name for name in names), f"missing CTest family: {family}")
    return {test["name"]: test.get("command", []) for test in json.loads(raw)["tests"]
            if any(family in test["name"] for family in FAMILIES)}


def compile_cases(text):
    """Read the actual reports, including the rows for baseline mismatches."""
    scope = None
    items = []
    for line in text.splitlines():
        if line.startswith(("====", "Total:")) and scope:
            break
        if line.startswith("Category: "):
            scope = line.removeprefix("Category: ")
        row = re.fullmatch(r"  \S+\s+(\S+\.xr) - (.*)", line)
        if row:
            require(scope, "compile error case without a category")
            detail = row[2]
            kind = ("pass" if detail == "correctly rejected" else
                    "runtime" if detail == "rejected, but only at run time" else
                    "misplaced" if detail.startswith("rejected, but the diagnostic is misplaced") else "fail")
            items.append((f"{scope}/{row[1]}", {"status": kind, "detail": detail}))
        elif items and line and not line.startswith(("Category: ", "----")):
            items[-1][1]["detail"] += "\n" + line
    expected = re.findall(r"Running compile error tests\.\.\. \((\d+) cases,", text)
    total = re.findall(r"^Total:\s+(\d+)$", text, re.M)
    require(items and total == expected == [str(len(items))], "incomplete compile_error_tests output")
    return unique(items)


def diff_cases(text):
    items = []
    for row in re.finditer(r"^  (.+?\.xr) +(PASS|FAIL|REFUSED|SKIP)(.*(?:\n      .*)*)$", text, re.M):
        status, detail = row[2].lower(), row[3].strip()
        if status == "pass" and detail == "(VM run + AOT rejection)":
            status = "aot-rejection"
        items.append((row[1], {"status": status, "detail": detail}))
    summary = re.findall(r"^=== Results: (\d+) passed, (\d+) failed, (\d+) refused, (\d+) skipped ===$", text, re.M)
    labels = Counter(case["status"] for _, case in items)
    counts = labels["pass"] + labels["aot-rejection"], labels["fail"], labels["refused"], labels["skip"]
    require(items and summary == [tuple(map(str, counts))], "incomplete backend_diff output")
    return unique(items)


def liveness_cases(root, text):
    rows = unique((m[1], {"status": m[2].lower(), "detail": m[3].strip()})
                  for m in re.finditer(r"^  ([\w.-]+) +(PASS|FAIL|SKIP)(.*(?:\n      .*)*)$", text, re.M))
    sources = {p.stem: p for p in (root / "tests/diff/cases/liveness").glob("*.xr")}
    require(rows and rows.keys() == sources.keys(), "incomplete liveness differential")
    for key, row in rows.items():
        row["program"] = digest(sources[key].read_bytes())
    return rows


def option(argv, name, default=None):
    return argv[argv.index(name) + 1] if name in argv else default


def observer(argv):
    return next((Path(arg).name for arg in argv if Path(arg).name in OBSERVERS), None)


def output_dirs(build, argv):
    directory = Path(option(argv, "--output")).resolve()
    require(directory.is_relative_to(build) and directory != build, f"unexpected evidence path {directory}")
    return {p for p in directory.glob("*") if p.is_dir() and not p.is_symlink()}


def diagnostic(raw, work, root):
    # Keep stdout byte-exact. Only replace absolute checkout and per-run
    # directory prefixes in stderr, including Xray's escaped Windows spelling.
    for prefix, marker in ((work, b"{work}"), (root, b"{source}")):
        for slash in ("/", "\\", "\\x5c"):
            path = (prefix.as_posix().replace("/", slash) + slash).encode()
            raw = raw.replace(path, marker + slash.encode())
    return {"sha256": digest(raw), "text": raw.decode("utf-8", "backslashreplace") if len(raw) <= 2048 else None}


def guest(work, root, label, record, status="pass"):
    require(Path(label).name == label and type(record["exit"]) is int and not record.get("timed_out"),
            f"invalid guest observation: {label}")
    stdout = (work / (label + ".stdout")).read_bytes()
    stderr = (work / (label + ".stderr")).read_bytes()
    return {"status": status, "exit": record["exit"], "stdout": digest(stdout),
            "stderr": diagnostic(stderr, work, root), "raw_stderr": digest(stderr)}


def vm_cases(folder, root, argv):
    # This runner removes its scratch tree even after a successful test.
    # Replay the three D5 sources verbatim through the same built driver.
    runner = root / "tests/vm/test_lir_vm_run.py"
    calls = ast.walk(ast.parse(runner.read_text(encoding="utf-8")))
    programs = unique((node.args[0].value, ast.literal_eval(node.args[1])) for node in calls
                      if isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and node.func.id == "run"
                      and len(node.args) >= 2 and isinstance(node.args[0], ast.Constant)
                      and node.args[0].value in VM_READERS)
    require(programs.keys() == VM_READERS, "missing VM module-state probe")
    folder.mkdir()
    cases = {}
    for name, text in programs.items():
        source = folder / (name + ".xr")
        source.write_text(text, encoding="utf-8")
        result = proc.run([option(argv, "--driver"), source], cwd=folder, timeout=15)
        (folder / (name + ".stdout")).write_bytes(result.stdout)
        (folder / (name + ".stderr")).write_bytes(result.stderr)
        record = {"exit": result.returncode, "timed_out": result.timed_out}
        save(folder / (name + ".json"), record)
        require(result.returncode == 1 and not result.stdout, f"failed to reproduce VM reader {name}")
        cases[name] = guest(folder, root, name, record) | {"program": digest(source.read_bytes())}
    return cases


def array_cases(work, root):
    # The runner spells the first VM invocation "-run", "-vm" or "-vm-0"
    # depending on whether rejection is expected at source, lowering or runtime.
    # Preserve every invocation, including the second runs and all compiler lanes.
    aliases = {"run": "vm", "vm-0": "vm", "build-c": "c", "build-0": "build", "native-0-0": "native"}
    cases = []
    for journal in work.glob("*/result.jsonl"):
        records = [json.loads(line) for line in journal.read_bytes().splitlines()]
        require(records and records[0]["name"].endswith("-check"), "missing Array source check")
        name = records[0]["name"].removesuffix("-check")
        require(Path(name).name == name, "invalid Array name")
        program = digest((root / "tests/fixtures/lir_cli/array_lower" / (name + ".xr")).read_bytes())
        for record in records:
            label = record["name"]
            require(label.startswith(name + "-"), "mixed Array fixture observations")
            stage = label[len(name) + 1:]
            phase = aliases.get(stage, stage)
            executed = stage.startswith("native-") or stage.startswith("vm-")
            status = "rejected" if not executed and record["expected_exit"] == 1 else "pass"
            row = guest(journal.parent, root, label, record, status)
            # Build subcommands print "Built: <absolute path>" or
            # "Generated: <absolute path>". Guest stdout stays byte-exact.
            if stage.startswith(("build", "c")) and row["exit"] == 0:
                raw = (journal.parent / (label + ".stdout")).read_bytes()
                row["raw_stdout"] = row["stdout"]
                row["stdout"] = diagnostic(raw, journal.parent, root)["sha256"]
            if row["exit"] != record["expected_exit"]:
                row["status"] = "fail"
            cases.append((name + "-" + phase, row | {"program": program, "label": label}))
    require(cases, "missing Array observations")
    return unique(cases)


def registered_cases(manifest, argv):
    # A CTest may explicitly register a subset of a shared fixture manifest.
    # Its complete selection comes from CTest, never from the files left behind.
    selected = [argv[i + 1] for i, arg in enumerate(argv) if arg == "--case" and i + 1 < len(argv)]
    require(manifest and len(selected) == argv.count("--case"), "missing registered fixture")
    return unique((key, manifest[key]) for key in selected) if selected else manifest


def guest_cases(work, root, argv):
    if observer(argv) == "run_lir_array_native.py":
        return array_cases(work, root)
    if observer(argv) != "run_lir_invoke_try_assert.py":
        cases = []
        for stage in read(work / "result.json"):
            label = stage.get("name") or stage["case"]
            if "phase" in stage:
                phase = stage["phase"]
                if phase in {"vm", "native"}:
                    require(Path(label).name == label, f"invalid package name: {label}")
                    cases.append((label + "-" + phase, guest(work / label, root, phase, stage)))
            elif re.search(r"[-_](?:vm|native)(?:-\d+)?$", label) or label == "test-owner":
                cases.append((label, guest(work, root, label, stage)))
        require(cases, "missing guest records")
        return unique(cases)
    fixtures = root / option(argv, "--fixtures", "tests/fixtures/lir_cli/invoke_try_assert")
    manifest = registered_cases(read(fixtures / "cases.json"), argv)
    cases = {}
    for name, case in manifest.items():
        source = fixtures / case.get("source", name + ".xr")
        for backend in ("vm", "native"):
            refused = ("lowering_error" in case or "source_error" in case or
                       (backend == "native" and "native_lowering_error" in case))
            key = f"{name}-{backend}"
            label = source.stem + "-build" if backend == "native" and refused else key
            row = guest(work, root, label, read(work / (label + ".json")), "rejected" if refused else "pass")
            if refused:
                require(row["exit"] == 1 and row["stdout"] == digest(b"") and row["raw_stderr"] != digest(b""),
                        f"no rejection evidence: {key}")
            row["program"] = digest(source.read_bytes())
            cases[key] = row
    return cases


def identity(build):
    cache = cache_fields((build / "CMakeCache.txt").read_bytes())
    root = Path(cache["CMAKE_HOME_DIRECTORY"]).resolve()
    require(Path(cache["CMAKE_CACHEFILE_DIR"]).resolve() == build and
            cache["CMAKE_BUILD_TYPE"] == "Release" and cache["CMAKE_GENERATOR"] == "Ninja",
            "expected the actual Release Ninja build directory")
    settings = cache_options(cache)
    legacy = "XRAY_LEGACY_PROCESS_SOURCE_ROOT"
    if legacy in settings and Path(settings[legacy]).resolve() == root:
        settings[legacy] = "{source}"
    binary = build / ("xray.exe" if os.name == "nt" else "xray")
    version = json.loads(command(binary, "--version", "--json"))
    head = command("git", "-C", root, "rev-parse", "HEAD").decode().strip()
    require(version["commit"] == head and version["dirty"] is False and version["buildProfile"] == "Release",
            "CLI must match the clean checkout")
    require(not command("git", "-C", root, "status", "--porcelain"), f"dirty checkout {root}")
    if head != BASE:
        command("git", "-C", root, "merge-base", "--is-ancestor", BASE, head)
    return {"root": str(root), "build": str(build), "cli": version, "binary": digest(binary.read_bytes()),
            "host": [platform.node(), platform.platform(), platform.machine(), sys.version,
                     command("ctest", "--version").decode().strip()],
            "settings": settings, "tool": digest(Path(__file__).read_bytes())}


def details(name, argv, text, before, build, root, out):
    if name == "lir_vm_source":
        return vm_cases(out.resolve() / "vm-readers", root, argv)
    # The runners print absolute checkout paths in failure details.
    # Keep the full text (including notes), replacing only those prefixes.
    if name == "compile_error_tests" or "backend_diff" in name:
        for slash in ("/", "\\", "\\x5c"):
            prefix = root.as_posix().replace("/", slash) + slash
            text = text.replace(prefix, "{source}" + slash)
    if name == "compile_error_tests":
        cases = compile_cases(text)
        for key, row in cases.items():
            source = (root / "tests/compile_errors" / key).resolve()
            require(source.is_relative_to(root), f"compile case outside checkout: {key}")
            row["program"] = digest(source.read_bytes())
            row["assertions"] = {suffix: digest(path.read_bytes())
                                 for suffix in (".expected", ".expected-runtime")
                                 if (path := source.with_name(source.name + suffix)).is_file()}
        return cases
    if name == "backend_diff_liveness":
        return liveness_cases(root, text)
    if any(Path(arg).name == "run_backend_diff.py" for arg in argv):
        cases = diff_cases(text)
        for key, row in cases.items():
            source = (root / key).resolve()
            require(source.is_relative_to(root), f"backend case outside checkout: {key}")
            row["program"] = digest(source.read_bytes())
        return cases
    if observer(argv):
        created = output_dirs(build, argv) - before
        require(len(created) == 1, f"{name}: expected one fresh evidence directory, got {created}")
        cases = guest_cases(created.pop(), root, argv)
        if name == "test_lir_cli_array_native":
            counts = re.findall(r"^(\d+) Array Source/VM/native commands passed$", text, re.M)
            if counts:
                require(counts == [str(len(cases))], "incomplete Array journals")
        return cases
    labels = re.findall(r"^([\w.-]+)(?:: VM and native agree on .+| matched on both products)$", text, re.M)
    return unique((label, {"status": "pass"}) for label in labels)


def capture(args):
    build = args.build.resolve()
    out = args.out
    info = identity(build)
    root = Path(info["root"])
    raw = command("ctest", "--test-dir", build, "--show-only=json-v1")
    tests = inventory(raw)
    selected = set(args.only or tests)
    require(selected <= tests.keys(), f"unknown names: {sorted(selected - tests.keys())}")
    require(args.jobs > 0 and all(tests[name] for name in selected), "build all selected test targets first")
    before = {name: output_dirs(build, tests[name]) for name in selected if observer(tests[name])}
    (out / "registry.json").write_bytes(raw)
    pattern = "^(" + "|".join(map(re.escape, sorted(selected))) + ")$"
    junit = out.resolve() / "tests.xml"
    argv = ["ctest", "--test-dir", str(build), "-R", pattern, "-j", str(args.jobs),
            "--output-junit", str(junit), "--output-on-failure", "--no-tests=error",
            "--test-output-size-passed", "134217728", "--test-output-size-failed", "134217728"]
    print(f"{info['cli']['commit']}: running {len(selected)}/{len(tests)} tests", flush=True)
    result = proc.run(argv, cwd=root)
    (out / "stdout.log").write_bytes(result.stdout)
    (out / "stderr.log").write_bytes(result.stderr)
    require(not result.timed_out and result.returncode in {0, 8} and junit.is_file(), "CTest did not complete")
    require(info == identity(build), "checkout, build or tool changed during capture")
    raw_junit = junit.read_bytes()
    outcomes = junit_outcomes(raw_junit)
    require(outcomes.keys() == selected, "unexpected test selection or incomplete CTest results")
    require(bool(result.returncode) == any(x != "run" for x in outcomes.values()), "CTest exit mismatch")
    rows = {}
    for test in ET.fromstring(raw_junit).iter("testcase"):
        name = test.get("name")
        row = rows[name] = {"status": outcomes[name], "cases": {}}
        try:
            row["cases"] = details(name, tests[name], test.findtext("system-out") or "",
                                   before.get(name), build, root, out)
        except (ValueError, OSError, KeyError, TypeError) as exc:
            row["error"] = str(exc)
            print(f"{name}: incomplete evidence: {exc}", file=sys.stderr)
    for name in tests.keys() - selected:
        rows[name] = {"status": MISSING, "cases": {}}
    report = {"identity": info, "registry": digest(raw), "junit": digest(raw_junit),
              "argv": argv, "returncode": result.returncode, "tests": rows}
    save(out / "capture.json", report)
    print(f"{Counter(r['status'] for r in rows.values())}, {sum(len(r['cases']) for r in rows.values())} cases")
    return int(any(r["status"] != "run" or "error" in r for r in rows.values()))


def load(folder):
    receipt = read(folder / "capture.json")
    raw, xml = (folder / "registry.json").read_bytes(), (folder / "tests.xml").read_bytes()
    require(digest(raw) == receipt["registry"] and digest(xml) == receipt["junit"], "raw evidence changed")
    tests = receipt["tests"]
    require(inventory(raw).keys() == tests.keys(), "inventory mismatch")
    observed = {n: r["status"] for n, r in tests.items() if r["status"] != MISSING}
    require(observed == junit_outcomes(xml), "recorded outcomes differ from JUnit")
    return receipt


def d5(name, case, old, new):
    if (old.get("exit") != 1 or new.get("exit") != 1 or old.get("stdout") != new.get("stdout")
            or old["status"] != "pass" or new["status"] != "pass"):
        return False
    before, after = old["stderr"]["text"], new["stderr"]["text"]
    if not before or not after:
        return False
    rejected = r"XR_RUN_6002: value operation rejected \(status 1\)"
    fixture = case.split("-")[0]
    directory = ""
    if name == "test_lir_cli_module_state" and re.fullmatch(
            r"module_state_unpublished(?:_cycle|_const|_array)?-(?:vm|native)-[01]", case):
        directory = "{source}/tests/fixtures/lir_cli/"
    if name == "test_lir_cli_array_native" and fixture in ARRAY_READERS and re.fullmatch(
            r"\w+-(?:vm|native|(?:vm|native-\d+)-[01])", case):
        directory = "{source}/tests/fixtures/lir_cli/array_lower/"
    if name == "lir_vm_source" and case in VM_READERS and old["program"] == new["program"]:
        directory, fixture = "{work}/", case
    if directory:
        if old.get("program") != new.get("program"):
            return False
        location = " at " + re.escape(directory + fixture) + r"\.xr:\d+:\d+-\d+:\d+\n"
        path = before.replace(r"\x5c", "/").replace("\\", "/")
        return (old["stdout"] == digest(b"") and re.fullmatch(rejected + location, path) is not None and
                after == "[Uncaught Panic] E0505: module value read before its initializer ran\n")
    return (name == "test_lir_cli_process_exit" and case == "test-owner" and
            len(re.findall(rejected, before)) == 1 and
            re.sub(rejected, "XR_RUN_6021: this execution has no receiving binding", before) == after)


def classify(name, key, old, new, passed):
    if old is None:
        return "added" if passed and new["status"] in {"pass", "rejected", "aot-rejection"} else "review"
    if new is None:
        return "removed"
    def observed(row):
        return {k: v for k, v in row.items() if k not in {"raw_stderr", "raw_stdout", "program", "label"}}
    if observed(old) == observed(new):
        if old["status"] in {"skip", "fail", "refused", "runtime", "misplaced"}:
            return "red"
        return "unchanged"
    if (passed and old["status"] in {"rejected", "aot-rejection"} and new["status"] == "pass"
            and old.get("program") and old["program"] == new.get("program")):
        return "rejection-to-pass"
    if passed and d5(name, key, old, new):
        return "D5"
    return "review"


def moves(before, after):
    # A rejected fixture may graduate to a runnable suite. Require the
    # exact same source on the same backend, with unique old and new names.
    def candidates(left, right, status):
        found = {}
        for name, row in left.items():
            if row["status"] != "run" or "error" in row:
                continue
            for key, case in row["cases"].items():
                if (case["status"] == status and case.get("program") and
                        key not in right.get(name, {}).get("cases", {})):
                    backend = key.rsplit("-", 1)[-1]
                    if backend in {"vm", "native"} or (
                            name == "test_lir_cli_array_native" and backend in {"c", "build"}):
                        found.setdefault((case["program"], backend), []).append((name, key))
        return found

    old = candidates(before, after, "rejected")
    new = candidates(after, before, "pass")
    return {old[k][0]: new[k][0] for k in old.keys() & new.keys() if len(new[k]) == len(old[k]) == 1}


def comparison(before, after):
    promoted = moves(before, after)
    suites = {}
    counts = Counter()
    suite_counts = Counter()
    for name in sorted(before.keys() | after.keys()):
        left, right = before.get(name, {}), after.get(name, {})
        first, last = left.get("status"), right.get("status")
        passed = last == "run" and first in {None, "run"}
        state = ("incomplete" if MISSING in {first, last} or "error" in left or "error" in right else
                 "removed" if last is None else "review" if first != last and first is not None else
                 "red" if last != "run" else "added" if first is None else "unchanged")
        row = suites[name] = {"before": first, "after": last, "change": state, "cases": {}}
        old, new = left.get("cases", {}), right.get("cases", {})
        if state == "removed" and old and all((name, key) in promoted for key in old):
            row["change"] = "rejection-to-pass"
        suite_counts[row["change"]] += 1
        for key in sorted(old.keys() | new.keys()):
            ca, cb = old.get(key), new.get(key)
            dest = promoted.get((name, key))
            if dest:
                cb = after[dest[0]]["cases"][dest[1]]
            change = classify(name, key, ca, cb, passed or bool(dest))
            counts[change] += 1
            item = row["cases"][key] = {"change": change, "before": ca, "after": cb}
            if dest:
                item["destination"] = dest
    blocked = any(counts[tag] or suite_counts[tag] for tag in ("review", "removed", "red", "incomplete"))
    return {"passed": not blocked, "suite_counts": dict(suite_counts), "case_counts": dict(counts),
            "suites": suites,
            "suite_only": [n for n, row in suites.items() if not row["cases"]]}


def table(folder, report):
    # Preserve historical failures individually even when they did not change.
    with (folder / "by-name.tsv").open("w", newline="", encoding="utf-8") as handle:
        writer = csv.writer(handle, delimiter="\t", lineterminator="\n")
        writer.writerow(["CTest", "case", "baseline", "candidate", "comparison", "destination"])
        for name, row in report["suites"].items():
            writer.writerow([name, "", row["before"], row["after"], row["change"], ""])
            for key, item in row["cases"].items():
                writer.writerow([name, key, (item["before"] or {}).get("status"),
                                 (item["after"] or {}).get("status"), item["change"],
                                 "/".join(item.get("destination", ()))])


def compare(args):
    baseline, candidate = load(args.before), load(args.after)
    a, b = baseline["identity"], candidate["identity"]
    require(a["cli"]["commit"] == BASE and b["cli"]["commit"] != BASE, f"expected baseline {BASE}")
    require(a["build"] != b["build"] and a["root"] != b["root"], "use independent builds and checkouts")
    require(a["cli"]["target"] == b["cli"]["target"] and all(
        a[k] == b[k] for k in ("host", "settings", "tool")), "different host, target, build settings or script")
    report = comparison(baseline["tests"], candidate["tests"])
    report.update(before=a["cli"], after=b["cli"])
    save(args.out / "comparison.json", report)
    table(args.out, report)
    print("PASS" if report["passed"] else "BLOCKED", report["suite_counts"], report["case_counts"])
    return int(not report["passed"])


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(required=True)
    run = commands.add_parser("capture")
    run.set_defaults(action=capture)
    run.add_argument("--build", required=True, type=Path)
    run.add_argument("--jobs", type=int, default=1)
    run.add_argument("--only", action="append", metavar="NAME")
    diff = commands.add_parser("compare")
    diff.set_defaults(action=compare)
    diff.add_argument("before", type=Path)
    diff.add_argument("after", type=Path)
    for tool in (run, diff):
        tool.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    try:
        args.out.mkdir(parents=True)
        return args.action(args)
    except (OSError, ValueError, KeyError, TypeError, ET.ParseError) as exc:
        print(f"evidence error: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
