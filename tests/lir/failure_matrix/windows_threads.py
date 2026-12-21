"""Reproduce the Windows scheduler cases with each installed LLVM runtime."""
from __future__ import annotations

from collections import Counter
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import traceback

import run

ROOT = Path(__file__).resolve().parents[3]
LLVM = Path(os.environ["ProgramFiles"]) / "LLVM/bin"
CASES = (
    ("body", "string", "panic"),
    ("body", "task", "panic"),
    ("task", "string", "panic"),
    ("body", "string", "cancel"),
)


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def replay(work, case, side):
    # Only replay the no-fault control. Keep both original streams intact.
    row = json.loads((case / f"control.{side}.json").read_bytes())
    if row["exit"] not in (0xC0000005, -1073741819):
        return
    cwd = work / f"debug-{case.name}-{side}"
    cwd.mkdir()
    env = dict(os.environ, NO_COLOR="1", XRAY_STDLIB_PATH=str(ROOT / "stdlib"),
               XRAY_WORKERS="2", **row["experiment"])
    command = [LLVM / "lldb.exe", "--batch", "-o", "run", "-k", "thread backtrace",
               "-k", "image list -b", "--", *row["argv"]]
    with (cwd / "trace.txt").open("xb") as log:
        try:
            step = subprocess.run(command, cwd=cwd, env=env, timeout=90, stdout=log, stderr=subprocess.STDOUT)
            log.write(f"\nDebugger exit {step.returncode}\n".encode())
        except (OSError, subprocess.TimeoutExpired) as error:
            log.write(str(error).encode())


def outcome(row):
    if row["products"] != "MATCH":
        return row["products"]
    checks = {"ASan", "UBSan", "paranoid"}
    if (row["state"] != "INCOMPLETE" or row["missing"] != ["LSan"] or not row["billingObserved"]
            or set(row["checks"]) != checks):
        return "UNVERIFIED"
    return "MATCH"


def exercise(work, build, revision):
    results = {}
    for site, owner, family in CASES:
        key = "-".join((site, owner, family))
        folder = work / key
        records = run.collect(["--build", str(build), "--work", str(folder), "--jobs", "1",
                               "--site", site, "--owner", owner, "--family", family])
        identity = json.loads((folder / "configuration.json").read_bytes())["cli"]
        if identity["commit"] != revision or identity["dirty"] or identity["buildProfile"] != "Debug":
            raise ValueError("Wrong compiler identity")
        selected = [r for r in records if r.get("directory") == key]
        if len(selected) != len(run.FAMILIES[family]):
            raise ValueError("Incomplete matrix subset")
        results[key] = Counter(outcome(row) for row in selected)
        print(key, results[key], flush=True)
        for side in ("vm", "native"):
            replay(work, folder / key, side)
    return results


def build_and_run(compiler, directory, revision):
    compiler = compiler.resolve(strict=True)
    resource = Path(subprocess.check_output([compiler, "/clang:-print-resource-dir"], text=True).strip())
    runtime = resource / "lib/windows"
    dll = runtime / "clang_rt.asan_dynamic-x86_64.dll"
    info = dict(compiler=str(compiler), version=subprocess.check_output([compiler, "--version"], text=True),
                driverHash=digest(compiler), runtime=str(dll), runtimeHash=digest(dll))
    run.save(directory / "versions.json", info)
    print(info, flush=True)
    os.environ["PATH"] = os.pathsep.join((str(runtime), str(compiler.parent), os.environ["PATH"]))
    build = directory.parent.parent / ("build-" + directory.name)
    subprocess.run(["cmake", "-S", ".", "-G", "Ninja", "-B", build, "-DCMAKE_BUILD_TYPE=Debug",
                    "-DCMAKE_C_COMPILER=" + str(compiler), "-DCMAKE_CXX_COMPILER=" + str(compiler),
                    "-DENABLE_ASAN=ON", "-DENABLE_UBSAN=ON", "-DXR_XIR_PARANOID=ON"], check=True)
    subprocess.run(["cmake", "--build", build, "--target", "xray_task362", "--parallel", "3"], check=True)
    subprocess.run(["ctest", "--test-dir", build, "--no-tests=error", "--output-on-failure",
                    "-R", "^test_lir_failure_matrix_driver$"], check=True)
    return exercise(directory, build, revision)


def main():
    root = Path(os.environ["RUNNER_TEMP"]) / "thread-evidence"
    root.mkdir()
    original = os.environ["PATH"]
    tools = {"visual-studio": Path(os.environ["VSINSTALLDIR"]) / "VC/Tools/Llvm/x64/bin/clang-cl.exe",
             "standalone": LLVM / "clang-cl.exe"}
    report = {}
    for name, path in tools.items():
        directory = root / name
        directory.mkdir()
        os.environ["PATH"] = original
        try:
            report[name] = build_and_run(path, directory, os.environ["GITHUB_SHA"])
        except Exception:
            report[name] = {"error": traceback.format_exc()}
            traceback.print_exc()
        run.save(root / "summary.json", report)
    return int(any("error" in rows or any(set(row) != {"MATCH"} for row in rows.values())
                   for rows in report.values()))


if __name__ == "__main__":
    sys.exit(main())
