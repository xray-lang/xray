"""Measure an ordinary Xray task's scheduler completion through an AppKit update."""

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import subprocess


HERE = Path(__file__).resolve().parent
SOURCE_ROOT = HERE.parents[3]
SAMPLE_LIMIT = 256
INVOCATION = "go(main) updateWindow(256, 12)"


def call(command, directory, settings=None):
    run = subprocess.run([str(word) for word in command], cwd=directory, text=True,
                         env={**os.environ, **(settings or {})}, capture_output=True, timeout=30)
    if run.returncode:
        raise RuntimeError(f"{command} exited with {run.returncode}\n{run.stdout}\n{run.stderr}")
    return run


def parse_run(run, count, mode):
    updates = []
    turns = 0
    for line in run.stdout.splitlines():
        fields = line.split()
        if fields[:2] == ["appkit", "update"] and len(fields) == 6:
            number, updated, drawn, thread = map(int, fields[2:])
            if (number != len(updates) + 1 or not updated or not thread or
                    (drawn and drawn < updated) or (mode == "bitmap" and not drawn)):
                raise ValueError(f"invalid AppKit update: {line}")
            updates.append((updated, drawn, thread))
        elif fields[:2] == ["appkit", "turns"] and len(fields) == 3 and not turns:
            turns = int(fields[2])
        else:
            raise ValueError(f"unexpected AppKit output: {line}")
    if len(updates) != count or turns <= count:
        raise ValueError("AppKit did not dispatch the initial turn and every UI update")

    header, *trace = run.stderr.splitlines()
    prefix, subject, version, last, capacity = header.split()
    if (prefix, subject, version) != ("scheduler", "trace", "2") or int(last) > int(capacity):
        raise ValueError(f"incomplete scheduler completion trace: {header}")
    starts, completions = {}, {}
    for line in trace:
        fields = line.split()
        if fields[:2] == ["scheduler", "task"] and len(fields) == 9:
            task, source, scalar, submitted, started, thread, pool = map(int, fields[2:])
            if task in starts or not 0 < submitted <= started or not thread or scalar or pool:
                raise ValueError(f"unexpected task route or start: {line}")
            starts[task] = (source, submitted, started, thread)
        elif fields[:2] == ["scheduler", "completion"] and len(fields) == 5:
            task, finished, thread = map(int, fields[2:])
            if task in completions or not finished or not thread:
                raise ValueError(f"invalid scheduler completion: {line}")
            completions[task] = (finished, thread)
        else:
            raise ValueError(f"unexpected scheduler output: {line}")
    if len(starts) != count + 1 or set(starts) != set(completions):
        raise ValueError("expected one main task and one completed background task per AppKit update")

    main = min(starts)
    main_thread = updates[0][2]
    if starts[main][3] != main_thread or completions[main][1] != main_thread:
        raise ValueError("guest main task and AppKit used different threads")
    workers = sorted(set(starts) - {main})
    if len({starts[task][0] for task in workers}) != 1 or starts[workers[0]][0] == starts[main][0]:
        raise ValueError("expected every background task to come from the same worker call")
    rows = []
    previous_update = 0
    for task, (updated, drawn, thread) in zip(workers, updates):
        _, submitted, started, worker = starts[task]
        finished, finisher = completions[task]
        if thread != main_thread or worker == main_thread or finisher == main_thread:
            raise ValueError("background completion or window update ran on the incorrect thread")
        if not previous_update < finished or not submitted <= started <= finished <= updated:
            raise ValueError("task completion and AppKit update were not observed in order")
        rows.append({"task": task, "finished_ns": finished, "completion_thread": finisher,
                     "updated_ns": updated, "drawn_ns": drawn, "main_thread": thread})
        previous_update = updated
    return {"turns": turns, "samples": rows}


def p99(values):
    return sorted(values)[math.ceil(0.99 * len(values)) - 1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--cc", type=Path, default=Path("/usr/bin/clang"))
    parser.add_argument("--samples", type=int, default=SAMPLE_LIMIT)
    parser.add_argument("--pairs", type=int, default=5)
    parser.add_argument("--mode", choices=("idle", "bitmap"), default="idle")
    parser.add_argument("--spacing-ms", type=int, choices=range(3, 26), metavar="3..25")
    args = parser.parse_args()
    if platform.system() != "Darwin" or not 1 <= args.samples <= SAMPLE_LIMIT or args.pairs < 1:
        parser.error("use macOS, 1 to 256 samples, and at least one pair")
    spacing = args.spacing_ms or (12 if args.mode == "idle" else 3)
    build, out = args.build.resolve(strict=True), args.out.resolve()
    out.mkdir(parents=True)
    fixture = out / "workload.xr"
    text = (HERE / "workload.xr").read_text(encoding="utf-8")
    if text.count(INVOCATION) != 1:
        raise ValueError("expected one AppKit workload entry")
    fixture.write_text(text.replace(INVOCATION, f"go(main) updateWindow({args.samples}, {spacing})"),
                       encoding="utf-8")

    stdlib = SOURCE_ROOT / "stdlib"
    generated = out / "workload.c"
    native = out / "native-appkit"
    vm = build / "lir_vm_appkit"
    c_driver = build / "tests/lir/lir_c_run"
    appkit = build / "liblir_appkit_loop.a"
    runtime = build / "src/runtime/native/libxray_native_runtime.a"
    emit = [c_driver, fixture, generated, "--stdlib", stdlib, "--hosted"]
    compile_native = [args.cc, "-std=c11", "-O3", "-Wall", "-Wextra", "-Werror", "-pedantic",
                      "-DXR_LIR_APPKIT_LOOP=1", "-I" + str(SOURCE_ROOT / "include"),
                      "-I" + str(SOURCE_ROOT / "src"), generated, SOURCE_ROOT / "tests/lir/lir_hosted_run.c",
                      appkit, runtime, "-pthread", "-lm", "-framework", "AppKit",
                      "-framework", "CoreFoundation", "-o", native]
    call(emit, out)
    call(compile_native, out)

    commands = {"native": [native], "vm": [vm, fixture, "--stdlib", stdlib, "--hosted"]}
    settings = {"XRAY_WORKERS": "1", "XRAY_SCHEDULER_TRACE": "completion",
                "XRAY_APPKIT_SAMPLES": str(args.samples), "XRAY_APPKIT_MODE": args.mode, "NO_COLOR": "1"}
    runs = {"native": [], "vm": []}
    for pair in range(args.pairs + 1):
        order = ("native", "vm") if pair % 2 == 0 else ("vm", "native")
        for name in order:
            run = call(commands[name], out, settings)
            (out / f"{pair:02d}-{name}.stdout").write_text(run.stdout, encoding="utf-8")
            (out / f"{pair:02d}-{name}.stderr").write_text(run.stderr, encoding="utf-8")
            data = parse_run(run, args.samples, args.mode)
            if pair:
                runs[name].append(data)

    metrics = {}
    for name, series in runs.items():
        rows = [row for group in series for row in group["samples"]]
        drawn = [row["drawn_ns"] - row["finished_ns"] for row in rows if row["drawn_ns"]]
        metrics[name] = {
            "update_p99_ns": p99([row["updated_ns"] - row["finished_ns"] for row in rows]),
            "draw_samples": len(drawn), "observed_draw_p99_ns": p99(drawn) if drawn else None,
            "first_update_ns": [group["samples"][0]["updated_ns"] - group["samples"][0]["finished_ns"]
                                for group in series],
        }
    files = (fixture, generated, native, vm, appkit, runtime, c_driver)
    draw_endpoint = ("AppKit draws into the explicit view bitmap" if args.mode == "bitmap" else
                     "first observed window view draw, when AppKit paints it before the next update")
    receipt = {"host": platform.platform(), "samples": args.samples, "pairs": args.pairs,
               "mode": args.mode, "background_sleep_ms": spacing,
               "endpoints": {"start": "scheduler publishes the background task terminal state",
                             "update": "AppKit reads back the new value of the visible field", "draw": draw_endpoint},
               "xray": json.loads(call([build / "xray", "--version", "--json"], out).stdout),
               "compiler": call([args.cc, "--version"], out).stdout,
               "commands": {name: list(map(str, command))
                            for name, command in {**commands, "emit": emit, "compile_native": compile_native}.items()},
               "environment": settings, "runs": runs, "metrics": metrics,
               "sha256": {path.name: hashlib.sha256(path.read_bytes()).hexdigest() for path in files}}
    (out / "report.json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(metrics, indent=2))


if __name__ == "__main__":
    main()
