"""Task373 §4 and Task362 §6.2. Generate all coordinates, compare guest products, retain raw evidence.

Usage: python -B tests/lir/failure_matrix/run.py --build BUILD --work NEW
A partial experiment cannot return a successful matrix verdict.
"""
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from dataclasses import asdict
import argparse
import hashlib
import json
import os
import re
from pathlib import Path
import sys

from programs import Cell, FAMILIES, FAULTS, OWNERS, PHYSICAL, SITES, cells, native_source, program

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tests/lib"))
from xraytest import proc
from xraytest.diagnostics import fixture_stderr


RETURNING = ("error", "cancel")


def native_location(source):
    lines = source.read_text(encoding="utf-8").splitlines()
    (number, line), = [(i, line) for i, line in enumerate(lines, 1)
                       if "export fn uptime(" in line and "__uptime()" in line]
    return f"{number}:{line.index('__uptime()') + 1}"


def panic_message(fault, source, builtin):
    if fault == "division":
        return "[Uncaught Panic] E0420: division by zero\n"
    if fault == "bounds":
        return "[Uncaught Panic] E0430: array index out of range: 2 (length 2)\n"
    if fault == "force":
        return "[Uncaught Panic] E0446: try! failed: Failure.Bad\n"
    if builtin:
        loc = native_location(source)
    else:
        lines = source.read_text(encoding="utf-8").splitlines()
        tag = f"if (kind == {FAULTS.index(fault) + 1})"
        (number, line), = [(i, line) for i, line in enumerate(lines, 1) if tag in line]
        token = "assert(" if fault == "assert" else "print("
        loc = f"{number}:{line.index(token) + 1}"
    if fault == "assert":
        return ("[Uncaught Panic] E0445: matrix assertion\n"
                f"    at {{raw_source}}:{loc}\n")
    if fault == "unwrap":
        return f"[Uncaught Panic] E0413: null value unwrapped at {{source}}:{loc}-{loc}\n"
    raise ValueError(fault)


def oracle(cell, variant, source, root=ROOT):
    if variant not in ("control", "primary", "embedded", "double"):
        raise ValueError(variant)
    builtin = native_source(cell.site, cell.fault)
    if builtin and cell.fault != "cancel":
        source = root / "stdlib/os/os.xr"
    depth = b"third\nsecond\nfirst\n" if cell.site == "deep" else b""
    entered = b"entered\n"
    cleanup = b"inner\nouter\n"
    if variant == "control":
        check = (cleanup + b"mapped -1\nalive 3\n" if cell.site == "native_vm"
                 else b"alive 3\n" + cleanup)
        prefix = b"retire\n" if cell.fault == "error" else b""
        if cell.fault == "cancel":
            if not builtin:
                prefix = b"11\n"
            elif cell.site == "native_vm":
                check = b"mapped 11\nalive 3\n" + cleanup
        return 0, entered + prefix + depth + check + b"done\n", b""
    if cell.fault == "error":
        if variant == "double":
            return (1, entered + b"retire\n",
                    b"[Uncaught Panic] E0420: division by zero\n[Replaced Error] Failure.Bad\n")
        if cell.site == "defer":
            result = b"caught\nalive 3\n" + cleanup
        elif cell.site == "native_vm":
            result = b"caught\n" + cleanup + b"mapped -1\nalive 3\n"
        else:
            result = depth + cleanup + b"caught\n"
        return 0, entered + b"retire\n" + result + b"done\n", b""
    if cell.fault in PHYSICAL:
        if builtin:
            loc = native_location(source)
            span = f"{loc}-{loc}"
        else:
            lines = source.read_text(encoding="utf-8").splitlines()
            tag = f"if (kind == {FAULTS.index(cell.fault) + 1})"
            (number, line), = [(i, line) for i, line in enumerate(lines, 1) if tag in line]
            loc = f"{number}:{line.index('print(') + 1}"
        if cell.fault == "host_output":
            why = f"xray: output write failed at {{source}}:{loc}-{loc} [errno=5]\n"
            return 74, entered, fixture_stderr(why, source)
        target, status, marker = (("big", 3, "allocate") if cell.fault == "allocation"
                                  else ("values", 5, "retain"))
        if not builtin:
            first = line.index(target + " =") + 1
            last = line.index("; print(" + target) + 1
            span = f"{number}:{first}-{number}:{last}"
        why = (f"XR_RUN_6002: value operation rejected (status {status}) at "
               f"{{source}}:{span}\n")
        return 1, entered + f"matrix:{marker}\n".encode(), fixture_stderr(why, source)
    if cell.fault == "cancel":
        if variant == "double":
            return (70, entered + depth + b"inner\n",
                    b"[Fatal Cleanup] E0420: division by zero\n[Prior Cancellation]\n")
        if builtin:
            source = root / "stdlib/time/time.xr"
        lines = source.read_text(encoding="utf-8").splitlines()
        token = "__sleep(bounded)" if builtin else "job.cancel()"
        (number, line), = [(i, line) for i, line in enumerate(lines, 1) if token in line]
        loc = f"{number}:{line.index(token) + 1}"
        message = f"[Uncaught Cancellation] at {{source}}:{loc}-{loc}\n"
        return 1, entered + depth + cleanup, fixture_stderr(message, source)
    # Arming a faulty defer cannot supersede a fatal operation.
    return 1, entered, fixture_stderr(panic_message(cell.fault, source, builtin), source)


def save(path, data):
    path.write_text(json.dumps(data, indent=2, ensure_ascii=True) + "\n", encoding="ascii")


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


CHECKS = ("ASan", "LSan", "UBSan", "paranoid")
POLICY = {"ASAN_OPTIONS": "abort_on_error=1:detect_leaks=1",
          "LSAN_OPTIONS": "exitcode=23:report_objects=1",
          "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=1"}


def build_evidence(build, cli, root):
    """Only a matching test target can supply sanitizer evidence."""
    if not build:
        return dict(enabled=[], reason="exploratory CLI without build evidence")
    cache = build / "CMakeCache.txt"
    header = build / "tests/lir/failure_matrix/private/xray_native_link_paths.h"
    settings = dict(re.findall(r"^(\w+):\w+=(.*)$", cache.read_text(encoding="utf-8"), re.MULTILINE))
    if Path(settings["CMAKE_HOME_DIRECTORY"]).resolve() != root:
        raise ValueError("the selected build belongs to a different source tree")
    defines = dict(re.findall(r"^#define (XRT_NATIVE_\w+) (.+)$",
                              header.read_text(encoding="utf-8"), re.MULTILINE))
    if Path(json.loads(defines["XRT_NATIVE_BUILD_EXECUTABLE"])).resolve() != cli:
        raise ValueError("the selected CLI does not belong to the instrumented build")
    if defines["XRT_NATIVE_LIBRARY_COUNT"] != "2" or "task362_observer" not in header.read_text(encoding="utf-8"):
        raise ValueError("the test guest must link the observer before the runtime archive")
    if Path(json.loads(defines["XRT_NATIVE_BUILD_COMPILER"])).resolve() != Path(settings["CMAKE_C_COMPILER"]).resolve():
        raise ValueError("guest compiler differs from CMake toolchain")

    def enabled(name):
        return settings.get(name, "").upper() in ("ON", "YES", "TRUE", "1")

    checks = []
    for key, name in (("ASAN", "ASan"), ("UBSAN", "UBSan")):
        active = enabled("ENABLE_" + key) or enabled("ENABLE_SANITIZERS")
        if defines["XRT_NATIVE_" + key] != str(int(active)):
            raise ValueError("native guest instrumentation differs from CLI")
        if active:
            checks.append(name)
    if "ASan" in checks and sys.platform in ("linux", "darwin"):
        checks.append("LSan")
    if enabled("XR_XIR_PARANOID"):
        checks.append("paranoid")
    return dict(enabled=checks, compiler=settings["CMAKE_C_COMPILER"], cacheHash=digest(cache),
                headerHash=digest(header), build=str(build))


def refunded(balance):
    fields = balance.split()
    if len(fields) != 4 or any(not f.isdecimal() for f in fields):
        return False
    created, retired, blocks, size = map(int, fields)
    return created > 0 and created == retired and blocks == size == 0


def observed_checks(stamps, returning=True):
    """Every returning endpoint must supply instrumentation evidence."""
    if len(stamps) != (4 if returning else 2):
        return []
    return [k for k in CHECKS if all(("LSan=0" if k == "LSan" else k) in stamp for stamp in stamps)]


def execute(directory, key, command, env):
    cwd = directory / key
    cwd.mkdir()
    result = proc.run(command, cwd=cwd, env=env, timeout=30)
    for channel in ("stdout", "stderr"):
        (directory / (key + "." + channel)).write_bytes(getattr(result, channel))
    save(directory / (key + ".json"), dict(argv=list(map(str, command)), exit=result.returncode,
                                            timedOut=result.timed_out,
                                            experiment={k: v for k, v in env.items() if k.startswith("XR_MATRIX") or k == "XR_DOUBLE"}))
    return result


def signature(result):
    return result.returncode, result.stdout, result.stderr


def compare(cli, executable, source, env, cell, variant):
    key = "control" if variant == "control" else f"{cell.fault}-{variant}"
    index = 11 if variant == "control" else FAULTS.index(cell.fault) + 1
    run_env = dict(env, XR_MATRIX="x" * index, XR_DOUBLE="xx" if variant == "double" else "x")
    if cell.site == "host_callback":
        run_env["XR_MATRIX_CALLBACK"] = "1"
    if variant == "embedded":
        run_env["XR_MATRIX_EMBED"] = "1"
    if native_source(cell.site, cell.fault):
        if variant != "control" or cell.fault != "cancel":
            run_env["XR_MATRIX_NATIVE"] = "control" if variant == "control" else cell.fault
    expected = oracle(cell, variant, source, Path(env["XRAY_STDLIB_PATH"]).parent)
    save(source.parent / (key + ".expected.json"), dict(exit=expected[0], stdout=expected[1].decode(),
                                                         stderr=expected[2].decode()))
    observed = {}
    issues = []
    accounting = {}
    stamps = {}
    for label, command in (("vm", [cli, "run", source]), ("native", [executable])):
        if label == "native" and executable is None:
            issues.append("native build failed")
            continue
        result = execute(source.parent, key + "." + label, command, run_env)
        observed[label] = signature(result)
        path = source.parent / (key + "." + label)
        def sidecar(name):
            trace = path / ("matrix." + name)
            return trace.read_text(encoding="ascii").strip() if trace.exists() else ""
        if (sidecar("callback") == "entered") != (cell.site == "host_callback"):
            issues.append(label + " callback reachability mismatch")
        injected = cell.fault in PHYSICAL and variant != "control"
        if sidecar("fault") != (cell.fault if injected else ""):
            issues.append(label + " fault hook mismatch")
        if sidecar("stdlib") != run_env.get("XR_MATRIX_NATIVE", ""):
            issues.append(label + " native standard-library reachability mismatch")
        returns = variant == "control" or (cell.fault in RETURNING and variant != "double")
        status = "2" if cell.fault == "cancel" and variant != "control" else "0"
        if sidecar("return") != (status if cell.site == "host_callback" and returns else ""):
            issues.append(label + " callback returned unexpected status")
        if sidecar("status") != ("2" if variant == "embedded" and cell.fault == "cancel" else ""):
            issues.append(label + " embedded status mismatch")
        # A terminating execution cannot run the observer's atexit callback.
        if not returns and any((path / name).exists() for name in ("matrix.balance", "matrix.checks")):
            issues.append(label + " fatal execution returned to host teardown")
        if variant == "control" or (variant == "embedded" and returns):
            balance = sidecar("balance")
            accounting[label] = balance
            if balance and not refunded(balance):
                issues.append(label + " did not refund every physical allocation")
            stamps[label] = sidecar("checks").splitlines()
            if any(s.startswith("LSan=") and s != "LSan=0" for s in stamps[label]):
                issues.append(label + " LeakSanitizer found unreachable allocations")
        if result.timed_out:
            issues.append(label + " timed out")
        for column, actual, check in zip(("exit", "stdout", "stderr"), signature(result), expected):
            if actual != check:
                issues.append(f"{label} {column} differs from oracle")
    if len(observed) == 2 and observed["vm"] != observed["native"]:
        issues.append("VM/native disagreement")
    return dict(key=key, issues=issues, billing=accounting, checks=stamps)


def group(args, spec):
    site, owner, family = spec
    tag = f"{site}-{owner}-{family}"
    directory = args.work / tag
    directory.mkdir()
    source = directory / "case.xr"
    executable = directory / ("guest.exe" if os.name == "nt" else "guest")
    source.write_bytes(program(site, owner, family).encode())
    env = dict(os.environ, NO_COLOR="1", XRAY_STDLIB_PATH=str(args.root / "stdlib"),
               XRAY_WORKERS="2", **args.policy)
    for name in ("XR_MATRIX_EMBED", "XR_MATRIX_CALLBACK", "XR_MATRIX_NATIVE", "XR_MATRIX", "XR_DOUBLE"):
        env.pop(name, None)

    def compile_guest(key, output, **selectors):
        command = [args.cli, "build", source, "-o", output]
        return output if execute(directory, key, command, dict(env, **selectors)).ok else None

    faults = FAMILIES[family]
    # Retain distinct process and embedded builds for every family.
    if site == "host_callback":
        embedded = executable = compile_guest("build", executable, XR_MATRIX_CALLBACK="1")
    else:
        embedded = compile_guest("build-embedded", directory / "build-embedded" / executable.name,
                                 XR_MATRIX_EMBED="1")
        executable = compile_guest("build", executable)
    result = {}
    control = compare(args.cli, executable, source, env, Cell(faults[0], site, owner), "control")
    for fault in faults:
        cell = Cell(fault, site, owner)
        modes = ("primary", "embedded", "double")
        probes = [control] + [compare(args.cli, embedded if mode == "embedded" else executable,
                                      source, env, cell, mode) for mode in modes]
        ok = not any(probe["issues"] for probe in probes)
        balances = [v for p in probes for v in p["billing"].values()]
        stamps = [v for p in probes for v in p["checks"].values()]
        returning = fault in RETURNING
        row = dict(directory=tag, sourceHash=digest(source), probes=probes, checks=observed_checks(stamps, returning),
                   billingObserved=len(balances) == (4 if returning else 2) and all(map(refunded, balances)),
                   products="MATCH" if ok else "FAILED")
        save(directory / (fault + ".json"), row)
        result[cell.key] = row
    return result


def report(args, products):
    records = []
    for cell in cells():
        observed = products.get(cell.key)
        missing = [] if observed else ["not selected or unfinished"]
        row = dict(**asdict(cell), key=cell.key, products="UNRUN")
        if observed:
            row.update(observed)
        if not row.get("billingObserved"):
            missing.append("billing balance")
        row["missing"] = missing + [name for name in CHECKS
                                    if name not in args.evidence["enabled"] or name not in row.get("checks", [])]
        row["state"] = ("FAILED" if row["products"] == "FAILED" else
                        "INCOMPLETE" if row["missing"] else "PASS")
        records.append(row)
    if len(records) != 490 or len(set(r["key"] for r in records)) != 490:
        raise ValueError("Task373 requires every fault, location and owner")
    states = Counter(r["products"] for r in records)
    results = Counter(r["state"] for r in records)
    save(args.work / "matrix.json", dict(rows=records, products=states, states=results, total=len(records)))
    lines = ["# Task373 fatal exits and returning failures", "", "The product column compares exit status and both raw streams "
             "against independent oracles for the control, fault and double fault. A match alone cannot "
             "establish refund or sanitizer coverage.", "",
             "Every row checks the control ledger. Embedded error and cancellation runs also "
             "require a matching ledger. Fatal exits skip guest cleanup and host teardown.", "",
             "|Fault|Site|Owner|Products|State|Outstanding evidence|",
             "|---|---|---|---|---|---|"]
    for r in records:
        verdict = r["products"]
        if "directory" in r:
            verdict = f"[{verdict}]({r['directory']}/{r['fault']}.json)"
        issues = [name for probe in r.get("probes", []) for name in probe["issues"]]
        reasons = ", ".join(dict.fromkeys(issues + r["missing"]))
        lines.append(f"|{r['fault']}|{r['site']}|{r['owner']}|{verdict}|{r['state']}|{reasons}|")
    (args.work / "matrix.md").write_text("\n".join(lines)+"\n", encoding="utf-8")
    print(dict(states), dict(results), "of", len(records), flush=True)
    return records


def sanitizer_policy(enabled):
    options = {}
    if "ASan" in enabled:
        options["ASAN_OPTIONS"] = "abort_on_error=1"
    if "UBSan" in enabled:
        options["UBSAN_OPTIONS"] = POLICY["UBSAN_OPTIONS"]
    if "LSan" in enabled:
        options.update(POLICY)
    return options


def collect(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--build", type=Path, help="Build tree containing the xray_task362 target")
    parser.add_argument("--cli", type=Path, help="Exact executable for an exploratory run or multi-config build")
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=1)
    parser.add_argument("--retry", type=Path, help="Repeat the programs containing failed cells in this matrix.json")
    parser.add_argument("--site", choices=SITES)
    parser.add_argument("--family", choices=FAMILIES)
    parser.add_argument("--owner", choices=OWNERS)
    argv = sys.argv[1:] if argv is None else argv
    args = parser.parse_args(argv)
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    if args.build:
        args.build = args.build.resolve(strict=True)
        if not args.cli:
            name = "xray_task362.exe" if os.name == "nt" else "xray_task362"
            args.cli = args.build / "tests/lir/failure_matrix" / name
    if not args.cli:
        parser.error("specify --build or --cli")
    args.root, args.cli, args.work = args.root.resolve(), args.cli.resolve(strict=True), args.work.resolve()
    args.work.mkdir(parents=True)
    args.evidence = build_evidence(args.build, args.cli, args.root)
    args.policy = sanitizer_policy(args.evidence["enabled"])
    identity = execute(args.work, "identity", [args.cli, "--version", "--json"], dict(os.environ, **args.policy))
    if not identity.ok:
        raise RuntimeError("CLI identity failed")
    save(args.work / "configuration.json", dict(cli=json.loads(identity.stdout), hash=digest(args.cli),
                                                 root=str(args.root), command=[str(Path(__file__).resolve()), *argv], workers=2,
                                                 build=args.evidence, environment=args.policy))
    plans = [(site, owner, family) for site in SITES if args.site in (None, site)
             for owner in OWNERS if args.owner in (None, owner)
             for family in FAMILIES if args.family in (None, family)]
    if args.retry:
        previous = json.loads(args.retry.read_text(encoding="utf-8"))
        failed = {r["key"] for r in previous["rows"] if r["products"] == "FAILED"}
        plans = [(s, o, f) for s, o, f in plans if any(Cell(k, s, o).key in failed for k in FAMILIES[f])]
    products = {}
    try:
        with ThreadPoolExecutor(max_workers=args.jobs) as pool:
            for result in pool.map(lambda spec: group(args, spec), plans):
                products.update(result)
    finally:
        records = report(args, products)
    return records


if __name__ == "__main__":
    sys.exit(int(any(r["state"] != "PASS" for r in collect())))
