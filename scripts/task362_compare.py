#!/usr/bin/env python3
"""Task362 §6.6–7 and §9. Run the two Release builds on the same runner.

Pass --baseline-root DIR --baseline-build DIR --candidate-root DIR
--candidate-build DIR --cc FILE --work NEW [--suite all|size|cost].
Python >=3.11. On Windows run in the x64 developer shell with code page 65001.
STOP, REVIEW and invalid runs exit nonzero. Keep the entire work directory as evidence.
"""
from __future__ import annotations

import argparse
from collections import Counter
from datetime import datetime, timezone
import json
from math import ceil, comb, isfinite
import os
from pathlib import Path
import platform
import re
import shutil
from statistics import median
import sys

sys.dont_write_bytecode = True
import array_access_benchmark as bench
import new_path_baseline as native
import task362_propagation as propagation
import task362_workloads as workload


SIDES = ("baseline", "candidate")
FAST_BASELINE = "d2694072b2f976d27c5b8cdf08a0b708d1911dc7"
ADJUSTED_BASELINE = "d2ae640d0ae1d7c140b1f6cf0414ec3344e2884a"
ROUNDS = 11
OFFSETS = native.string_code_offsets(4)
EXE = ".exe" if os.name == "nt" else ""


def text_bytes(output: str, system: str) -> int:
    """Unrounded instruction-section bytes, excluding data, padding and headers."""
    if system == "Windows":
        pattern = r"^\s*\.text name\s*\n\s*([0-9a-fA-F]+) virtual size"
    elif system == "Darwin":
        pattern = r"^\s*Section __text:\s*(\d+)"
    else:
        pattern = r"^\s*\.text\s+(\d+)\s+"
    matches = re.findall(pattern, output, re.M)
    if len(matches) != 1:
        raise ValueError("Expected one instruction section, found " + repr(matches))
    value = int(matches[0], 16 if system == "Windows" else 10)
    if not value:
        raise ValueError("Empty instruction section")
    return value


def stream(row: dict, channel: str) -> bytes:
    return Path(row["streams"][channel]["path"]).read_bytes()


class Product:
    def __init__(self, side: str, args, report: dict):
        self.side = side
        self.work = args.work / side
        self.work.mkdir()
        self.root = getattr(args, side + "_root").resolve(strict=True)
        build = getattr(args, side + "_build").resolve(strict=True)
        self.cli = build / ("xray" + EXE)
        self.checkout_paths = [args.baseline_root.resolve(), args.candidate_root.resolve(), args.work]
        self.env = bench.environment(self.root)
        self.env.update(XRAY_WORKERS="1", LC_ALL="C")
        self.toolchain = native.string_native_toolchain(self.root, build, args.cc)
        self.ledger = args.work / "commands.jsonl"
        if not args.prepare_only:
            cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
            compiler = re.search(r"^CMAKE_C_COMPILER:[^=]+=(.+)$", cache, re.M)
            if not compiler or not args.cc.samefile(compiler[1]):
                raise ValueError(f"Use the same C compiler for {side} and the measured products")
            checkout = re.search(r"^CMAKE_HOME_DIRECTORY:[^=]+=(.+)$", cache, re.M)
            if not checkout or not self.root.samefile(checkout[1]):
                raise ValueError(f"{side} build came from a different checkout")
        identity = json.loads(stream(self.run("identity", [self.cli, "--version", "--json"]), "stdout"))
        if not args.prepare_only:
            head = bench.clean_head(self.root)
            if identity["commit"] != head or identity["dirty"]:
                raise ValueError(f"{side} executable must identify its exact clean checkout")
        if identity["buildProfile"] != "Release":
            raise ValueError("Release required")
        artifacts = [self.cli, args.cc, *(Path(lib) for lib in self.toolchain["libraries"])]
        self.hashes = {str(path): bench.digest(path) for path in artifacts}
        report[side] = {"root": str(self.root), "identity": identity, "toolchain": self.toolchain,
                        "hashes": self.hashes}
        self.identity = identity

    def run(self, key: str, argv: list, *, allowed=(0,), record_timeout=False) -> dict:
        row = bench.execute(argv, self.work, key, self.env)
        row.update(side=self.side, key=key)
        with self.ledger.open("a", encoding="utf-8") as f:
            f.write(json.dumps(row, ensure_ascii=True) + "\n")
        if record_timeout and row["timedOut"] and row["state"] == "TERMINAL_DRAINED":
            return row
        if ("error" in row or not row["timingValid"] or row["state"] != "TERMINAL_DRAINED"
                or row["exit"] not in allowed):
            raise RuntimeError(f"{self.side} {key} failed, see {self.ledger} and {self.work}")
        return row

    def generate(self, key: str, source: Path) -> tuple[Path | None, dict]:
        generated = self.work / (key + ".c")
        row = self.run(key + ".emit", [self.cli, "build", "-c", "-o", generated, source], allowed=(0, 1))
        if row["exit"]:
            message = stream(row, "stderr").decode("utf-8", "replace").strip()
            if not message or re.search("internal compiler error|assertion failed|out of memory", message, re.I):
                raise RuntimeError(f"Invalid rejection at {key}: {message}")
            return None, {"rejected": message}
        raw = generated.read_bytes()
        # Source paths are identical for both workers. Normalize paths to
        # their own standard libraries, including escaped C string spelling.
        common = raw
        for path in self.checkout_paths:
            for form in (str(path), path.as_posix(), str(path).replace("\\", "\\\\")):
                common = common.replace(form.encode(), b"<checkout>")
        return generated, {"cBytes": len(raw), "normalizedC": len(common),
                           "labels": len(re.findall(rb"^bb\d+: ;", raw, re.M)),
                           "clears": raw.count(b"xrt_managed_home_clear("),
                           "divisions": raw.count(b" / "), "rungs": len(re.findall(rb"^xrl_rung\d+:", raw, re.M)),
                           "cHash": bench.digest(generated)}

    def size(self, key: str, source: Path) -> dict:
        generated, data = self.generate(key, source)
        if generated is None:
            return data
        product = self.work / (key + EXE)
        row = self.run(key + ".native", [self.cli, "build", "--cc", self.toolchain["compiler"],
                                        "-o", product, source], allowed=(0, 1), record_timeout=True)
        if row["timedOut"] or row["exit"]:
            diagnostic = stream(row, "stderr").decode("utf-8", "replace").strip()
            data["failure"] = (f"native compilation timed out ({row['timeoutSeconds']}s)" if row["timedOut"]
                               else diagnostic or "native compilation failed")
            return data
        system = platform.system()
        command = {"Windows": ["dumpbin", "/headers"], "Darwin": ["size", "-m"],
                   "Linux": ["size", "-A"]}[system]
        measure = self.run(key + ".size", [*command, product])
        data.update(text=text_bytes(stream(measure, "stdout").decode("utf-8", "replace"), system),
                    productHash=bench.digest(product))
        return data


def audit_grid(rows: list[dict], reasons: list[str]):
    # At constant depth every extra division has the exact same owner set.
    # At fixed p each extra scope adds a fixed number of owners. An increasing
    # slope over consecutive doublings indicates replicated cleanup suffixes.
    by_depth = {}
    for d in workload.DEPTHS:
        scans = [row for row in rows if row["throwing"] and row["depth"] == d]
        counts = [row["candidate"]["clears"] for row in scans]
        if len(set(counts)) != 1:
            reasons.append(f"Repeated owner cleanup at d={d}: {counts}")
        if not any(counts):
            raise ValueError("No observable String cleanup in the throwing grid")
        by_depth[d] = counts[0]
    series = layer_costs(by_depth)
    if series["risingSlopes"]:
        reasons.append(f"Superlinear cleanup growth: {list(series['slopes'].values())}")
    return series


def layer_costs(increments: dict[int, int]) -> dict:
    # Depths >32 are not a continuation of the doubling sequence.
    # Preserve the original detector on exactly the original points.
    steps = zip(workload.DEPTHS, workload.DEPTHS[1:])
    slopes = {b: (increments[b] - increments[a]) / (b - a) for a, b in steps}
    series = [slopes[d] for d in workload.DOUBLINGS[1:]]
    return dict(byDepth=increments,
                perLayer={d: amount/d for d, amount in increments.items()},
                doublingRatio={d: increments[d]/increments[d//2]
                               for d in increments if d//2 in increments and increments[d//2] != 0},
                slopes=slopes,
                risingSlopes=series[-1] > 0 and all(b > a for a, b in zip(series, series[1:])))


def growth(rows: list[dict], review: list[str]):
    """Compare the extra bytes of declared error propagation at fixed owner depth and site count.

    Raw executable sizes include a constant runtime. Subtract the ordinary
    entry with a matching nonthrowing worker, then take first differences. Subtract
    p=1 at each depth to isolate each additional throwing call.
    """
    data = {(r["depth"], r["points"], r["throwing"]): r["candidate"] for r in rows}
    metrics = {}
    for field in ("normalizedC", "text"):
        if any(field not in row for row in data.values()):
            continue  # A recorded compilation failure already blocks the run.
        increments = {d: data[d, 1, True][field] - data[d, 1, False][field] for d in workload.DEPTHS}
        series = layer_costs(increments)
        per_site = {d: {p: (data[d, p, True][field] - data[d, 1, True][field]) / ((p - 1) * d)
                        for p in workload.POINTS if p > 1}
                    for d in workload.DEPTHS if d <= 8}
        metrics[field] = dict(series, bytesPerExtraSite=per_site)
        # A strictly increasing difference quotient can also approach
        # a constant from below. Keep the alarm and require review.
        if series["risingSlopes"]:
            original = [series["slopes"][d] for d in workload.DOUBLINGS[1:]]
            review.append(f"Increasing {field} slopes on original depth doublings: {original}")
        tail = [series["perLayer"][d] for d in (32, 40, 48, 56)]
        if all(b > a for a, b in zip(tail, tail[1:])):
            review.append(f"Increasing {field} per layer over d=32,40,48,56: {tail}")
    return metrics


def check_text_size(commit: str, before: int, after: int, stop: list) -> int:
    if min(before, after) <= 0:
        raise ValueError("Empty instruction section")
    limit = 100 if commit in (FAST_BASELINE, ADJUSTED_BASELINE) else 110
    if after * 100 > before * limit:
        stop.append(f"Corpus .text exceeds {limit}% of baseline ({before} to {after})")
    return limit


def baseline_input(source: Path, record: dict, depth=0, points=0) -> Path:
    adapted = propagation.explicit_input(source, depth, points)
    record["explicit"] = dict(source=str(adapted), sha256=bench.digest(adapted))
    return adapted


def check_grid_output(product, tag, path, depth, points):
    expected = sum(1000 // (257 - k) for k in range(1, depth * points + 1))
    expected += sum(len(f"layer{i}=257") for i in range(depth))
    for mode, argv in (("vm", [product.cli, "run", path]), ("native", [product.work / (tag + EXE)])):
        row = product.run(f"{tag}.{mode}.run", argv)
        if stream(row, "stdout").replace(b"\r\n", b"\n") != f"{expected}\n".encode() or stream(row, "stderr"):
            raise ValueError(f"Unexpected {mode} output for {product.side} {tag}")
    return expected


def sizes(products: list[Product], args, report: dict):
    inputs = args.work / "inputs"
    corpus = list(workload.corpus(products[1].root, inputs))
    groups = Counter(group for group, _, _ in corpus)
    if set(groups) != {"bench", "demos", "families", "import", "contract"}:
        raise ValueError("Incomplete size corpus")
    report.update(corpus=[], groups=dict(groups), grid=[])
    for index, (group, key, source) in enumerate(corpus):
        tag = f"p{index:03}"
        row = {"key": key, "tag": tag, "group": group, "source": str(source), "sha256": bench.digest(source)}
        report["corpus"].append(row)
        for product in products:
            data = row[product.side] = product.size(tag, source)
            if "failure" in data:
                report["failures"].append(f"{product.side} {key}: {data['failure']}")
        if "text" in row["baseline"] and "rejected" in row["candidate"]:
            report["failures"].append(f"Newly rejected size input {key}")
        if "text" not in row["baseline"] or "text" not in row["candidate"]:
            print(tag, key, {s: row[s].get("failure", row[s].get("rejected", "ok")) for s in SIDES},
                  flush=True)
    common = [r for r in report["corpus"] if all("text" in r[side] for side in SIDES)]
    if not common:
        raise ValueError("Empty size intersection")
    totals = {side: {metric: sum(r[side][metric] for r in common)
                     for metric in ("cBytes", "normalizedC", "text", "labels")} for side in SIDES}
    before, after = (totals[side]["text"] for side in SIDES)
    limit = check_text_size(products[0].identity["commit"], before, after, report["stop"])
    report["size"] = dict(common=len(common), total=len(corpus), totals=totals,
                          textLimitPercent=limit, textGrowth=after/before - 1)
    for depth in workload.DEPTHS:
        for points in (workload.POINTS if depth <= 8 else (1,)):
            for throwing in (False, True):
                tag = f"grid-{depth}-{points}-{int(throwing)}"
                source = workload.write(inputs / (tag + ".xr"), workload.grid(depth, points, throwing))
                row = dict(depth=depth, points=points, throwing=throwing, source=str(source),
                           sha256=bench.digest(source))
                report["grid"].append(row)
                explicit = throwing and products[0].identity["commit"] == propagation.EXPLICIT
                original = baseline_input(source, row, depth, points) if explicit else source
                for product, path in zip(products, (original, source), strict=True):
                    data = row[product.side] = product.size(tag, path)
                    if "failure" in data:
                        report["failures"].append(f"{product.side} {tag}: {data['failure']}")
                    if "rejected" in data:
                        raise RuntimeError(f"Grid rejected at {product.side} {tag}")
                    if data["divisions"] != depth * points:
                        raise RuntimeError(f"Grid lost a division at {product.side} {tag}")
                    if explicit and "failure" not in data:
                        generated = (product.work / (tag + ".c")).read_text(encoding="utf-8")
                        data["calls"] = propagation.check_calls(generated, depth, points)
                        data["verifiedOutput"] = check_grid_output(product, tag, path, depth, points)
    report["cleanup"] = audit_grid(report["grid"], report["stop"])
    report["growth"] = growth(report["grid"], report["review"])


def pad_object(product: Product, offset: int) -> Path:
    """Keep padding in a separate, never executed object before the guest.

    Compile the generated translation unit only once. Putting nops inside
    fib would charge the padding on every recursive call.
    """
    tc = product.toolchain
    header = ""
    if tc["msvc"]:
        header = '#include <intrin.h>\n#pragma code_seg(".text$aa")\n'
    elif tc["system"] == "Linux":
        header = '__attribute__((section(".text.startup")))\n'
    body = native.string_padding(offset, tc["msvc"], tc["nop_bytes"])
    source = workload.write(product.work / f"pad{offset}.c",
                            header + "void task362_pad(void) {\n" + body + "}\n")
    compile_command, _ = native.string_native_commands(tc, source, product.work / "unused")
    product.run(f"pad{offset}.compile", compile_command)
    return source.with_suffix(".obj" if tc["msvc"] else ".o")


def layout_address(map_path: Path, system: str) -> dict:
    text = map_path.read_bytes().decode("utf-8", "replace")
    if system == "Windows":
        matches = re.findall(r"^\s*\w+:\w+\s+(main|xray_lir_entry|task362_pad)\s+(\w+)", text, re.M)
    else:
        pattern = (r"^\s*0x([0-9a-fA-F]+)\s+0x\w+\s+\[[^]]+\]\s+_" if system == "Darwin"
                   else r"^\s*0x([0-9a-fA-F]+)\s+")
        matches = [(name, addr) for addr, name in
                   re.findall(pattern + r"(main|xray_lir_entry|task362_pad)\s*$", text, re.M)]
    found = {name: int(addr, 16) for name, addr in matches}
    if "task362_pad" not in found or not ({"xray_lir_entry", "main"} & found.keys()):
        raise ValueError(f"Cannot verify executable layout in {map_path}")
    return found


def build_layouts(product: Product, pads: dict, key: str, generated: Path) -> dict:
    tc = product.toolchain
    compile_command, _ = native.string_native_commands(tc, generated, product.work / "unused")
    product.run(key + ".compile", compile_command)
    obj = generated.with_suffix(".obj" if tc["msvc"] else ".o")
    records = {}
    for offset, pad in pads.items():
        tag = f"{key}-pad{offset}"
        exe, linkmap = product.work / (tag + EXE), product.work / (tag + ".map")
        _, link = native.string_native_commands(tc, generated, exe)
        link.insert(link.index(str(obj)), str(pad))
        if tc["msvc"]:
            link += ["/INCLUDE:task362_pad", "/MAP:" + str(linkmap)]
        elif tc["system"] == "Darwin":
            link += ["-Wl,-u,_task362_pad", "-Wl,-map," + str(linkmap)]
        else:
            link += ["-Wl,-u,task362_pad", "-Wl,-Map=" + str(linkmap)]
        product.run(tag + ".link", link)
        records[offset] = {"exe": str(exe), "sha256": bench.digest(exe), "generatedObject": bench.digest(obj),
                           "symbols": layout_address(linkmap, tc["system"])}
    for name in ("xray_lir_entry", "main"):
        addresses = [r["symbols"].get(name) for r in records.values()]
        if None not in addresses and len({a % 64 for a in addresses}) == len(OFFSETS):
            return records
    raise ValueError(f"Code padding failed to produce distinct placements for {product.side} {key}: {records}")


def sample(product: Product, exe: Path, scale: workload.Scale, key: str) -> float:
    row = product.run(key, [exe], allowed=(scale.exit,))
    if (stream(row, "stdout"), stream(row, "stderr")) != (scale.output, scale.error):
        raise ValueError(f"{product.side} {key}: payload differs from oracle")
    elapsed_ns = row["processWallSeconds"] * 1e9
    if not isfinite(elapsed_ns) or elapsed_ns <= 0:
        raise ValueError(f"{product.side} {key}: invalid elapsed time")
    return elapsed_ns


def side_order(products, round_number, offset):
    # Compare the same placement in both directions across rounds.
    return products[::-1] if (round_number + OFFSETS.index(offset)) % 2 else products


def sample_spread(values: list) -> dict:
    ordered = sorted(values)
    center = median(ordered)
    return dict(mad=median(abs(v - center) for v in ordered),
                p95=ordered[ceil(len(ordered) * 0.95) - 1], peak=ordered[-1])


def compare_case(name: str, samples: list, sides: list, stop: list):
    required = {(i, o) for i in range(ROUNDS) for o in OFFSETS}
    observed = {(r.get("round"), r.get("offset")) for r in samples}
    if (tuple(sides) != SIDES or len(samples) != len(required) or observed != required
            or any(type(r[k]) is not int for k in ("round", "offset") for r in samples)):
        raise ValueError(f"{name}: expected one paired sample per round and placement")
    if any(type(r.get(s)) not in (int, float) or not isfinite(r[s]) for r in samples for s in sides):
        raise ValueError(f"{name}: missing or invalid measurement")
    per_layout = {s: {o: median(r[s] for r in samples if r["offset"] == o) for o in OFFSETS} for s in sides}
    medians = {s: median(data.values()) for s, data in per_layout.items()}
    if min(medians.values()) <= 0:
        raise ValueError(f"{name}: invalid differential median")
    result = {"nsByLayout": per_layout, "medianNs": medians,
              "spreadNs": {s: sample_spread([r[s] for r in samples]) for s in sides}}
    delta = medians["candidate"] - medians["baseline"]
    result["deltaNs"] = delta
    # Exact one-sided paired sign test on the independent round blocks.
    # The four placements in a block are not independent repetitions.
    changes = [median(r["candidate"] - r["baseline"] for r in samples if r["round"] == i)
               for i in range(ROUNDS)]
    nonzero = sum(change != 0 for change in changes)
    positive = sum(change > 0 for change in changes)
    prob = sum(comb(nonzero, k) for k in range(positive, nonzero + 1)) / (2**nonzero)
    result.update(pairedRoundDeltaNs=changes, slowerSignTestP=prob)
    if name in ("fib", "fibd") and delta > 0 and prob < 0.05:
        stop.append(f"{name} slower beyond noise, one-sided paired sign p={prob:.5g}")
    if name == "throws" and delta >= 1:
        stop.append(f"throws slower by {delta:.4g} ns, review §3.6 compensation")
    return result


def costs(products: list[Product], args, report: dict):
    report["cases"] = {}
    pads = {p.side: {o: pad_object(p, o) for o in OFFSETS} for p in products}
    for name, scales in workload.costs(products[1].root).items():
        case = report["cases"][name] = {"inputs": [], "builds": {}, "samples": []}
        inputs = []
        for i, scale in enumerate(scales):
            path = workload.write(args.work / "inputs" / f"{name}-{i}.xr", scale.source)
            case["inputs"].append(dict(source=str(path), sha256=bench.digest(path), units=scale.units,
                                       stdout=scale.output.decode(), stderr=scale.error.decode(), exit=scale.exit))
            inputs.append(path)
        explicit = name == "throws" and products[0].identity["commit"] == propagation.EXPLICIT
        admitted = []
        for p in products:
            builds = case["builds"][p.side] = []
            for i, path in enumerate(inputs):
                tag = f"{name}-{i}"
                if explicit and p.side == "baseline":
                    path = baseline_input(path, case["inputs"][i])
                generated, data = p.generate(tag, path)
                builds.append(data)
                if generated is None:
                    raise RuntimeError(f"{p.side} rejected {name}-{i}")
                if explicit:
                    data["calls"] = propagation.check_calls(generated.read_text(encoding="utf-8"), 0, 0)
                data["layouts"] = build_layouts(p, pads[p.side], tag, generated)
            if all("layouts" in b for b in builds):
                admitted.append(p)
            elif any("layouts" in b for b in builds):
                raise ValueError("Partial cost workload admission")
        denominator = scales[-1].units - (scales[0].units if len(scales) > 1 else 0)
        # Warm every product once without including it in the timed sample.
        # Reverse side and scale order independently, rotate the first offset.
        for i in range(-1, 0 if args.prepare_only else ROUNDS):
            for pos in range(len(OFFSETS)):
                offset = OFFSETS[(pos + i) % len(OFFSETS)]
                row = {"round": i, "offset": offset}
                order = side_order(admitted, i, offset)
                for p in order:
                    times = []
                    for j in (range(len(scales)) if i % 2 else reversed(range(len(scales)))):
                        layout = case["builds"][p.side][j]["layouts"][offset]
                        key = f"{name}-{j}-pad{offset}-r{i}"
                        times.append((j, sample(p, Path(layout["exe"]), scales[j], key)))
                    raw = [t for _, t in sorted(times)]
                    row[p.side + "RawNs"] = raw
                    row[p.side] = (raw[-1] - (raw[0] if len(raw) == 2 else 0)) / denominator
                if i >= 0:
                    case["samples"].append(row)
        if args.prepare_only:
            continue
        case.update(compare_case(name, case["samples"], [p.side for p in admitted], report["stop"]))
        print(name, case["medianNs"], flush=True)
        if report["stop"]:
            break


def publish(args, report):
    bench.save(args.work / "result.json", report)
    lines = [f"# Task362 · {report['state']}", "", f"Runner {report['system']} {report['machine']}",
             f"using {args.cc}", "", "All source paths, compiler inputs, hashes, commands, "
             "raw samples and diagnostic paths are in result.json and commands.jsonl.", ""]
    lines.extend("- " + reason for reason in report["stop"] + report["failures"])
    if report["review"]:
        lines += ["", "Manual review required. Increasing slopes can converge to a finite cost. "
                  "Inspect per-layer costs and doubling ratios before judging §9.", ""]
        lines.extend("- " + reason for reason in report["review"])
    for side in SIDES:
        if side in report:
            lines.append(f"- {side} \u0060{report[side]['identity']['commit']}\u0060")
    if report.get("prepareOnly"):
        lines += ["", "Diagnostic preparation only. The checkouts may be dirty. "
                  "No formal timing verdict is available."]
    if "size" in report:
        sizes = report["size"]
        lines += ["", f"## Size on {sizes['common']}/{sizes['total']} shared inputs",
                  "", "|Build|C bytes|Normalized C|bb labels|.text|", "|---|---:|---:|---:|---:|"]
        for side, values in sizes["totals"].items():
            lines.append(f"|{side}|{values['cBytes']}|{values['normalizedC']}|{values['labels']}|{values['text']}|")
        lines += ["", f"Combined instruction section growth {sizes['textGrowth']:+.3%}. "
                  f"Limit {sizes['textLimitPercent']}% of the baseline.", "",
                  "## Synthetic grid", "", "|Depth|Points per level|Throwing|Baseline .text|Candidate .text|"
                  "Candidate C|Owner clears|Shared rungs|", "|---:|---:|---|---:|---:|---:|---:|---:|"]
        for r in report["grid"]:
            b, c = r.get("baseline", {}), r.get("candidate", {})
            lines.append(f"|{r['depth']}|{r['points']}|{r['throwing']}|{b.get('text','—')}|"
                         f"{c.get('text','—')}|{c.get('cBytes','—')}|{c.get('clears','—')}|{c.get('rungs','—')}|")
        lines += ["", "At one division per layer, bytes subtract the ordinary entry from the throwing "
                  "entry. Clears count the throwing entry directly. Doubling compares the total at d with "
                  "the total at d/2. Each slope uses the previous sampled depth.", "",
                  "|Metric|Depth|Total|Per layer|Doubling ratio|Slope|", "|---|---:|---:|---:|---:|---:|"]
        series = dict(report.get("growth", {}))
        if "cleanup" in report:
            series["clears"] = report["cleanup"]
        for metric, values in series.items():
            for d, amount in values["byDepth"].items():
                ratio = values["doublingRatio"].get(d)
                slope = values["slopes"].get(d)
                stats = ["—" if v is None else f"{v:.5f}" for v in (values["perLayer"][d], ratio, slope)]
                lines.append(f"|{metric}|{d}|{amount}|" + "|".join(stats) + "|")
        lines += ["", "The additional throwing calls cost the following bytes each, "
                  "relative to one division per layer.", "",
                  "|Depth|Points per layer|Normalized C|.text|", "|---:|---:|---:|---:|"]
        growth_rows = report.get("growth", {})
        if "text" in growth_rows:
            for d, values in growth_rows["text"]["bytesPerExtraSite"].items():
                for points, cost in values.items():
                    c = growth_rows["normalizedC"]["bytesPerExtraSite"][d][points]
                    lines.append(f"|{d}|{points}|{c:.2f}|{cost:.2f}|")
        lines += ["", "## Rejections", ""]
        for r in report["corpus"]:
            for s in SIDES:
                if "rejected" in r[s]:
                    lines.append(f"- {r['key']} ({s}) {r[s]['rejected'].splitlines()[0]}")
    if "cases" in report:
        lines += ["", "## Cost", "", f"The plan uses {ROUNDS} alternating rounds, placements {OFFSETS}, XRAY_WORKERS=1.",
                  "Median of per-placement medians. Each sample subtracts two whole-program times and divides "
                  "by the extra work. Ping is ns per round trip. Panic-process includes startup and diagnostics. "
                  "Throws measures successful calls with a declared error. A dash means no measurement.",
                  "", "|Case|Baseline ns|Candidate ns|Change ns|", "|---|---:|---:|---:|"]
        for name, case in report["cases"].items():
            values = [case.get("medianNs", {}).get(side) for side in SIDES] + [case.get("deltaNs")]
            lines.append(f"|{name}|" + "|".join("—" if v is None else f"{v:.5f}" for v in values) + "|")
        lines += ["", "Dispersion across all timed samples in ns per unit of work. "
                  "MAD is the median absolute deviation from the pooled median. "
                  "P95 uses the nearest rank.", "",
                  "|Case|Build|MAD|P95|Peak|", "|---|---|---:|---:|---:|"]
        for name, case in report["cases"].items():
            for side, stats in case.get("spreadNs", {}).items():
                lines.append(f"|{name}|{side}|{stats['mad']:.5f}|{stats['p95']:.5f}|{stats['peak']:.5f}|")
        for name, case in report["cases"].items():
            for side, builds in case.get("builds", {}).items():
                if builds and "rejected" in builds[0]:
                    lines += ["", f"{name} {side} rejected by {builds[0]['rejected'].splitlines()[0]}"]
        lines += ["", "Fib and fibd noise test uses a one-sided paired sign test on the eleven per-round "
                  "median differences across layouts at 5%. An increase for throws of at least 1 ns "
                  "requires review of §3.6 before proceeding."]
    (args.work / "summary.md").write_text("\n".join(lines) + "\n", encoding="utf-8")


def verdict(report: dict) -> str:
    if report["stop"]:
        return "STOP"
    if report["failures"]:
        return "FAILED"
    if report["review"]:
        return "REVIEW"
    return "PREPARED_NOT_MEASURED" if report["prepareOnly"] else "PASS"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for s in SIDES:
        for part in ("root", "build"):
            parser.add_argument(f"--{s}-{part}", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--suite", choices=("size", "cost", "all"), default="all")
    parser.add_argument("--cc", required=True)
    parser.add_argument("--prepare-only", action="store_true",
                        help="Check compilation and output, allow dirty checkouts, no timed rounds or formal pass")
    args = parser.parse_args()
    args.cc = Path(shutil.which(args.cc) or args.cc).resolve(strict=True)
    args.work = args.work.resolve()
    args.work.mkdir(parents=True)
    report = dict(schema=1, state="INCOMPLETE", system=platform.system(), machine=platform.machine(),
                  platform=platform.platform(), driverHash=bench.digest(Path(__file__)),
                  inputsHash=bench.digest(Path(workload.__file__)),
                  processor=platform.processor(), python=sys.version, started=datetime.now(timezone.utc).isoformat(),
                  command=sys.argv, prepareOnly=args.prepare_only, suite=args.suite,
                  rounds=ROUNDS, offsets=OFFSETS, workers=1, stop=[], review=[], failures=[])
    try:
        products = [Product(s, args, report) for s in SIDES]
        if products[0].toolchain["crt"] != products[1].toolchain["crt"]:
            raise ValueError("C runtime linkage mismatch")
        if products[0].identity["target"] != products[1].identity["target"]:
            raise ValueError("Target mismatch")
        if not args.prepare_only and products[0].identity["commit"] == products[1].identity["commit"]:
            raise ValueError("Baseline and candidate must be distinct commits")
        compiler = products[0].run("provider", [args.cc, "/?" if os.name == "nt" else "--version"])
        report["compiler"] = (stream(compiler, "stderr") + stream(compiler, "stdout")).decode(
            "utf-8", "replace").splitlines()[:3]
        if platform.system() == "Darwin":
            report["cpu"] = stream(products[0].run("cpu", ["sysctl", "-n", "machdep.cpu.brand_string"]),
                                   "stdout").decode("utf-8", "replace").strip()
        elif platform.system() == "Linux":
            report["cpu"] = next((line.partition(":")[2].strip()
                                  for line in Path("/proc/cpuinfo").read_text(encoding="utf-8").splitlines()
                                  if line.startswith("model name")), platform.processor())
        elif os.name == "nt":
            import winreg
            with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"HARDWARE\DESCRIPTION\System\CentralProcessor\0") as key:
                report["cpu"] = winreg.QueryValueEx(key, "ProcessorNameString")[0].strip()
        if args.suite in ("size", "all"):
            sizes(products, args, report)
        if args.suite in ("cost", "all") and not report["stop"]:
            # Pending human review still needs the same-runner timing
            # evidence. The run stays nonzero even if costs are unchanged.
            costs(products, args, report)
        for p in products:
            if not args.prepare_only and p.identity["commit"] != bench.clean_head(p.root):
                raise ValueError(f"{p.side} checkout changed during measurement")
            for name, digest in p.hashes.items():
                if bench.digest(Path(name)) != digest:
                    raise ValueError("Product changed during measurement: " + name)
        report["state"] = verdict(report)
    except Exception as error:
        report["failures"].append(repr(error))
        raise
    finally:
        report["finished"] = datetime.now(timezone.utc).isoformat()
        publish(args, report)
    print(report["state"], args.work / "summary.md")
    return int(report["state"] not in ("PASS", "PREPARED_NOT_MEASURED"))


if __name__ == "__main__":
    sys.exit(main())
