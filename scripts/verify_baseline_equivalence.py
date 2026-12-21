"""Compare the frozen compiler and its warning fixes on one supported host."""
from __future__ import annotations

import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
import platform
import re
import sys

import task362_compare as comparison
import task362_workloads as workloads

ORIGINAL = comparison.FAST_BASELINE
ADJUSTED = "13b479e265fb84d1c8a66e9c10686be4791f590f"


def inputs(root, directory):
    corpus = list(workloads.corpus(root, directory))
    if {group for group, _, _ in corpus} != {"bench", "demos", "families", "import", "contract"}:
        raise ValueError("Incomplete size corpus")
    for i, (group, key, path) in enumerate(corpus):
        yield f"p{i:03}", group, key, path
    for depth in workloads.DEPTHS:
        for points in (workloads.POINTS if depth <= 8 else (1,)):
            for throwing in (False, True):
                name = f"grid-{depth}-{points}-{int(throwing)}"
                source = workloads.grid(depth, points, throwing)
                yield name, "grid", name, workloads.write(directory / f"{name}.xr", source)
    for family, scales in workloads.costs(root).items():
        for i, scale in enumerate(scales):
            name = f"{family}-{i}"
            yield name, "cost", name, workloads.write(directory / f"{name}.xr", scale.source)


def canonical(raw: bytes, root: Path) -> bytes:
    # Only the separate checkout's library prefix can differ in source locations.
    lib = root / "stdlib"
    for prefix in (str(lib), lib.as_posix(), str(lib).replace("\\", "\\\\")):
        raw = raw.replace(prefix.encode(), b"<stdlib>")
    return raw


def verdict(group, left, right):
    if "failure" in left or "failure" in right:
        return "build failure"
    if "rejected" in left or "rejected" in right:
        if group in {"grid", "cost"} or left.get("diagnostic") != right.get("diagnostic"):
            return "unexpected rejection"
        return "same rejection"
    if left["generated"] != right["generated"]:
        return "different generated C"
    if left["text"] != right["text"]:
        return "different instruction section size"
    return "match"


def run(args, report):
    products = [comparison.Product(side, args, report) for side in comparison.SIDES]
    for product, revision in zip(products, (ORIGINAL, ADJUSTED)):
        if product.identity["commit"] != revision:
            raise ValueError("Unexpected compiler revision")
    if products[0].toolchain["crt"] != products[1].toolchain["crt"]:
        raise ValueError("Mismatched C runtimes")
    root = Path(__file__).resolve().parents[1]
    report["driver"] = comparison.bench.clean_head(root)
    report["compiler"] = comparison.stream(products[0].run("compiler", [args.cc, "--version"]), "stdout").decode()
    for name, group, key, source in inputs(root, args.work / "inputs"):
        row = dict(name=name, group=group, key=key, source=str(source), sha256=comparison.bench.digest(source))
        report["results"].append(row)
        for product in products:
            if row["sha256"] != comparison.bench.digest(source):
                raise ValueError(f"Input changed for {name}")
            result = product.size(name, source)
            row[product.side] = result
            if "rejected" in result:
                message = canonical(result["rejected"].encode(), product.root)
                result["diagnostic"] = hashlib.sha256(message).hexdigest()
            else:
                raw = (product.work / (name + ".c")).read_bytes()
                result["raw"] = hashlib.sha256(raw).hexdigest()
                result["generated"] = hashlib.sha256(canonical(raw, product.root)).hexdigest()
        row["verdict"] = verdict(group, row["baseline"], row["candidate"])
        print(name, row["verdict"], flush=True)
    for product in products:
        if comparison.bench.clean_head(product.root) != product.identity["commit"]:
            raise ValueError("Checkout changed")
        if any(comparison.bench.digest(Path(path)) != value for path, value in product.hashes.items()):
            raise ValueError("Build product changed")
    totals = Counter(row["verdict"] for row in report["results"])
    report["totals"] = totals
    if not totals["match"] or set(totals) - {"match", "same rejection"}:
        raise ValueError(f"Baseline comparison failed: {totals}")
    report["state"] = "PASS"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for side in comparison.SIDES:
        for part in ("root", "build"):
            parser.add_argument(f"--{side}-{part}", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    args = parser.parse_args()
    args.prepare_only = False
    args.work = args.work.resolve()
    args.work.mkdir()
    report = dict(state="INCOMPLETE", host=platform.platform(), command=sys.argv, results=[])
    try:
        cache = (args.baseline_build / "CMakeCache.txt").read_text(encoding="utf-8")
        cc = re.search(r"^CMAKE_C_COMPILER:[^=]+=(.+)$", cache, re.M)
        if not cc:
            raise ValueError("Missing compiler identity")
        args.cc = Path(cc[1]).resolve(strict=True)
        run(args, report)
    finally:
        (args.work / "equivalence.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
