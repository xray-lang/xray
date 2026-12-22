#!/usr/bin/env python3
"""Measure how much VM programs depend on the interpreter's code layout.

python3 scripts/perf_vm_layout_probe.py --build build --work NEW [--rounds 7] [--counters] PROGRAM.xr...

Every interpreter handler ends in its own indirect jump, and the CPU predicts
those jumps by their addresses. Moving handlers, even without changing them,
can therefore change how fast identical bytecode runs. The probe recompiles
the interpreter (src/vm/register/xrbc.c) with the build tree's own compile
command under several block alignments, links one `xray` per layout into the
work directory, and runs every program on every binary in alternating rounds.
It reports, per program and layout, the median wall time, retired
instructions and cycles, and the spread of the medians across layouts. With
--counters on macOS it also records the share of issue slots discarded by
misprediction (Instruments CPU Counters). The build tree is never modified.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import shlex
import statistics
import subprocess
import sys
import time
import xml.etree.ElementTree as ElementTree

import process_counters

INTERPRETER = "src/vm/register/xrbc.c"
ARCHIVE = "src/vm/register/libxray_register_vm.a"
CLANG_LAYOUTS = {"default": [], "align4": ["-mllvm", "-align-all-nofallthru-blocks=4"],
                 "align5": ["-mllvm", "-align-all-nofallthru-blocks=5"],
                 "align6": ["-mllvm", "-align-all-nofallthru-blocks=6"]}
GCC_LAYOUTS = {"default": [], "labels16": ["-falign-labels=16"], "labels32": ["-falign-labels=32"],
               "labels64": ["-falign-labels=64"]}


def build_commands(build: Path) -> tuple[str, str]:
    """The interpreter's compile command and the xray link command."""
    lines = subprocess.check_output(["ninja", "-C", str(build), "-t", "commands", "xray"], text=True, encoding="utf-8", errors="strict").splitlines()
    compile_lines = [line for line in lines if line.endswith("/" + INTERPRETER) and " -c " in line]
    link_lines = [line for line in lines if " -o xray " in line + " " and ARCHIVE in line]
    if len(compile_lines) != 1 or not link_lines:
        raise ValueError("Cannot find the interpreter compile and xray link commands in " + str(build))
    return compile_lines[0], link_lines[-1]


def layouts_for(compile_line: str, build: Path) -> dict:
    words = shlex.split(compile_line)
    # Skip launchers such as `cmake -E env` and ccache.
    compiler = next(word for word in words if re.fullmatch(r"(cc|c99|gcc|clang)(-[0-9.]+)?", Path(word).name))
    version = subprocess.run([compiler, "--version"], cwd=build, capture_output=True, text=True, encoding="utf-8", errors="strict").stdout
    return CLANG_LAYOUTS if "clang" in version.lower() else GCC_LAYOUTS


def link_variant(build: Path, out: Path, flags: list, compile_line: str, link_line: str) -> Path:
    out.mkdir(parents=True)
    words = shlex.split(compile_line)
    index = words.index("-o")
    obj = out / "xrbc.c.o"
    words[index + 1] = str(obj)
    command = words[:index] + flags + words[index:]
    subprocess.run(command, cwd=build, check=True)
    archive = out / Path(ARCHIVE).name
    archive.write_bytes((build / ARCHIVE).read_bytes())
    subprocess.run(["ar", "r", str(archive), str(obj)], cwd=build, check=True, capture_output=True)
    subprocess.run(["ranlib", str(archive)], cwd=build, check=True, capture_output=True)
    binary = out / "xray"
    command = link_line.replace(ARCHIVE, str(archive)).replace(" -o xray ", f" -o {shlex.quote(str(binary))} ")
    subprocess.run(command, cwd=build, shell=True, check=True, capture_output=True)
    return binary


def discarded_share(binary: Path, program: Path, trace: Path) -> float | None:
    """Cycle-weighted share of slots discarded by misprediction, macOS only."""
    if sys.platform != "darwin":
        return None
    recorded = subprocess.run(["xcrun", "xctrace", "record", "--template", "CPU Counters", "--output", str(trace),
                               "--launch", "--", str(binary), "run", str(program)], capture_output=True, timeout=600)
    if recorded.returncode:
        return None
    exported = subprocess.run(["xcrun", "xctrace", "export", "--input", str(trace), "--xpath",
                               '/trace-toc/run[@number="1"]/data/table[@schema="MetricAggregationForProcess"]'],
                              capture_output=True, text=True, encoding="utf-8", errors="strict").stdout
    try:
        root = ElementTree.fromstring(exported)
    except ElementTree.ParseError:
        return None
    ids, intervals = {}, {}

    def value(element):
        if "ref" in element.attrib:
            return ids[element.attrib["ref"]]
        for child in element:
            value(child)
        ids[element.attrib["id"]] = element.text
        return element.text

    for row in root.iter("row"):
        cells = [value(cell) for cell in row]
        start, duration, count, share, name = int(cells[0]), int(cells[1]), cells[3], cells[4], cells[5]
        # Each 1 ms interval sums its samples; normalize by the interval total.
        if duration == 1_000_000:
            intervals.setdefault(start, {})[name] = int(count) if name == "cycle" else float(share)
    weighted = total = 0.0
    for metrics in intervals.values():
        slots = sum(share for name, share in metrics.items() if name != "cycle")
        if slots > 0 and metrics.get("cycle"):
            weighted += metrics.get("discarded", 0.0) / slots * metrics["cycle"]
            total += metrics["cycle"]
    return weighted / total if total else None


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--rounds", type=int, default=7)
    parser.add_argument("--counters", action="store_true")
    parser.add_argument("programs", type=Path, nargs="+")
    args = parser.parse_args()
    if os.name == "nt":
        raise SystemExit("The layout probe relinks with the Unix build commands")
    build, programs = args.build.resolve(), [program.resolve(strict=True) for program in args.programs]
    args.work.mkdir(parents=True)
    work = args.work.resolve()
    compile_line, link_line = build_commands(build)
    layouts = layouts_for(compile_line, build)
    binaries = {name: link_variant(build, work / name, flags, compile_line, link_line)
                for name, flags in layouts.items()}
    result = {"schema": 1, "platform": sys.platform, "layouts": layouts, "rounds": args.rounds, "programs": {}}
    for number, program in enumerate(programs):
        expected, times = None, {name: [] for name in binaries}
        for round_index in range(args.rounds):
            order = list(binaries) if round_index % 2 == 0 else list(reversed(binaries))
            for name in order:
                begin = time.perf_counter()
                done = subprocess.run([str(binaries[name]), "run", str(program)], capture_output=True, timeout=600)
                elapsed = time.perf_counter() - begin
                output = (done.returncode, done.stdout, done.stderr)
                expected = expected or output
                if output != expected or done.returncode:
                    raise RuntimeError(f"{name} disagrees on {program}: exit {done.returncode}")
                times[name].append(elapsed)
        rows = {}
        for name, binary in binaries.items():
            counters = process_counters.measure([binary, "run", program], work)
            rows[name] = {"medianSeconds": statistics.median(times[name]), "counters": counters,
                          "discarded": discarded_share(binary, program, work / f"{name}-{number}.trace")
                          if args.counters else None}
        medians = [row["medianSeconds"] for row in rows.values()]
        result["programs"][f"{number}:{program}"] = {"layouts": rows, "spread": max(medians) / min(medians)}
    (work / "result.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    lines = ["| program | layout | median ms | M instr | M cycles | discarded |", "|---|---|---|---|---|---|"]
    for key, entry in result["programs"].items():
        program = Path(key.split(":", 1)[1])
        label = f"{program.parent.name}/{program.name}"
        for name, row in entry["layouts"].items():
            counters = row["counters"] or {}
            instr = f"{counters['instructions'] / 1e6:.1f}" if counters else ""
            cycles = f"{counters['cycles'] / 1e6:.1f}" if counters else ""
            discarded = "" if row["discarded"] is None else f"{row['discarded'] * 100:.1f}%"
            lines.append(f"| {label} | {name} | {row['medianSeconds'] * 1000:.1f} | {instr} | {cycles} | {discarded} |")
        lines.append(f"| {label} | spread | {entry['spread']:.3f} | | | |")
    summary = "\n".join(lines) + "\n"
    (work / "summary.md").write_text(summary, encoding="utf-8")
    print(summary)
    return 0


if __name__ == "__main__":
    sys.exit(main())
