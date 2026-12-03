"""One-off MSVC receipt. Run only from a VS x64 developer shell."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import statistics
import subprocess

import product as p
from run import MASK, OFFSETS, expected_fields, padding_source, run_sample

REPO = p.REPO
OUT = REPO / "measurements"


def log_run(directory, name, args):
    result = subprocess.run(args, cwd=directory, capture_output=True, check=False, timeout=120)
    (directory / (name + ".command.json")).write_text(json.dumps([str(a) for a in args], indent=2))
    (directory / (name + ".log")).write_bytes(result.stdout + result.stderr)
    result.check_returncode()
    return result.stdout


def outline(text):
    # A single controlled transformation of the generated fixture. Keep the full
    # verified worker body on each path and move its first true arm out of line.
    pattern = r"^static int64_t (xrl_step_thunk_(\d+))\(uintptr_t context, int64_t a0, XrlColdStep \*cold\) \{\n.*?^\}\n"
    matches = list(re.finditer(pattern, text, re.M | re.S))
    if len(matches) != 1:
        raise ValueError("expected the fixture's one captured stored callback")
    match = matches[0]
    name, ordinal = match.group(1, 2)
    body = match.group()
    expected_args = "env->c0, env->c1, a0"
    if expected_args not in body or " = p2 == p0;" not in text:
        raise ValueError("the verified fixture no longer guards its cold call by the trip input")
    fallback = body.replace("static int64_t " + name, "static __declspec(noinline) int64_t msvc_cold_" + ordinal, 1)
    fast = body.replace("    XrtTaskStep step =", "    if (a0 == env->c0) return msvc_cold_"
                        + ordinal + "(context, a0, cold);\n    XrtTaskStep step =", 1)
    return text[:match.start()] + fallback + fast + text[match.end():]


def make_variant(root, source, variant, image, compiler, flags, archive):
    here = root / variant
    here.mkdir()
    (here / "kernel.inc").write_text(image, encoding="utf-8")
    shutil.copy2(root / "kernel.c", here / "kernel.c")
    files = {}
    runtime = [archive, "kernel32.lib", "bcrypt.lib", "advapi32.lib", "userenv.lib"]
    for offset in OFFSETS:
        case = here / str(offset)
        case.mkdir()
        (case / "pad.c").write_text(padding_source(offset, True), encoding="ascii")
        compiler_args = [compiler, *flags, "/I" + str(REPO / "include"), "/I" + str(p.ROOT)]
        # Each listing corresponds to the same compilation unit and flags that produced the timed PE.
        log_run(case, "pad", [*compiler_args, "/c", "pad.c", "/Fopad.obj"])
        inputs = [("plain.c", source)] if variant == "plain" else [("kernel.c", here / "kernel.c")]
        for _, unit in inputs:
            log_run(case, "compile", [*compiler_args, "/c", "/FAcs", "/Fakernel.cod", "/Fokernel.obj", unit])
        exe = case / "timed.exe"
        log_run(case, "link", [compiler, *flags, "pad.obj", "kernel.obj", *([] if variant == "plain" else runtime),
                               "/Fetimed.exe", "/link", "/INCREMENTAL:NO", "/OPT:NOICF", "/MAP:timed.map"])
        if offset == 0:
            log_run(case, "disassembly", ["dumpbin", "/disasm:nobytes", "kernel.obj"])
        else:
            # Exact PE, map and full command are retained for each layout. One
            # listing per image suffices because only pad.obj changes.
            (case / "kernel.cod").unlink()
        files[offset] = exe
    if variant != "plain":
        log_run(here, "observer-build", [compiler, *flags, "/I" + str(REPO / "include"), "/I" + str(p.ROOT),
                "/DXR_PRODUCT_OBSERVE", here / "0/pad.obj", here / "kernel.c", *runtime,
                "/Feprobe.exe", "/link", "/INCREMENTAL:NO", "/OPT:NOICF"])
    return files


def benchmark(n, tree, cc):
    here = OUT / str(n)
    here.mkdir()
    source = p.ROOT / "product_stored.xr"
    entry = source.read_text(encoding="utf-8")
    assert entry.count("trial(200000000)") == 1
    actual = here / "entry.xr"
    actual.write_text(entry.replace("trial(200000000)", f"trial({n})"), encoding="utf-8")
    # Seed the original harness's wrapper and retain its VM/ordinary executable
    # and full cold-path counter check. Restore its original sizes afterward.
    old = p.SIZES["stored"]
    p.SIZES["stored"] = n
    report = {"layouts": {}}
    try:
        with __import__("tempfile").TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            p.measure(argparse.Namespace(build=REPO / "build", cc=cc, go="go", samples=1), tmp, report, "stored", actual)
            for f in ("kernel.inc", "kernel.c", "go-control.exe"):
                shutil.copy2(tmp / f, here / f)
    finally:
        p.SIZES["stored"] = old
    (here / "original-harness.json").write_text(json.dumps(report, indent=2))
    base = (here / "kernel.inc").read_text(encoding="utf-8")
    archive = re.search(r'xrt_native_development_libraries\[\]\s*=\s*\{\s*"([^"]+)', (REPO / "build/generated/xray_native_link_paths.h").read_text())[1]
    shutil.copy2(p.ROOT / "model.c", here / "plain.c")
    variants = {name: make_variant(here, here / "plain.c", name, image, cc, report["common_flags"], archive)
                for name, image in (("plain", base), ("product", base), ("outlined", outline(base)))}
    receipts = {}
    for name in ("product", "outlined"):
        _, _, receipts[name] = p.product_sample([here / name / "probe.exe"], here, "stored", n, layout=True, observe=True)
    expected = expected_fields("stored", n, MASK)
    draws = {off: [] for off in OFFSETS}
    for turn in range(6):
        for pos in range(len(OFFSETS)):
            offset = OFFSETS[(turn + pos) % len(OFFSETS)]
            if (turn + pos) % 2:
                order = ["outlined", "plain", "product", "go"]
            else:
                order = ["go", "product", "plain", "outlined"]
            row = {"order": order}
            for name in order:
                if name in ("plain", "go"):
                    exe = here / "go-control.exe" if name == "go" else variants[name][offset]
                    ns, addresses = run_sample(exe, "stored", n, MASK, expected, timeout=30)
                    address = None if name == "go" else addresses[1]
                else:
                    ns, address, _ = p.product_sample([variants[name][offset]], here, "stored", n, layout=True)
                row[name] = dict(ns=ns, kernel_offset=address)
            if turn: draws[offset].append(row)
    names = ["product", "outlined", "plain", "go"]
    med = {off: {name: statistics.median(r[name]["ns"] for r in draws[off]) for name in names} for off in OFFSETS}
    ratios = {f"{a}_over_{b}": statistics.median(m[a] / m[b] for m in med.values()) for a,b in
              (("product", "plain"), ("outlined", "plain"), ("outlined", "product"), ("product", "go"))}
    sha = {name: {off: p.sha(exe) for off, exe in files.items()} for name, files in variants.items()}
    result = dict(source_tree=tree, n=n, nanoseconds="inside each workload; one call per stored iteration", checksum=expected[0],
                  compiler=report["cc_version"], flags=report["common_flags"], warmup=1, rounds=5, frames=receipts,
                  binary_sha256=sha, go_sha256=p.sha(here / "go-control.exe"), medians=med, ratios=ratios, samples=draws)
    (here / "comparison.json").write_text(json.dumps(result, indent=2))
    print(n, ratios, flush=True)
    return result


if __name__ == "__main__":
    if os.name != "nt" or not shutil.which("cl.exe"): raise SystemExit("Requires MSVC x64")
    OUT.mkdir()
    tree = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=REPO, text=True).strip()
    compiler = shutil.which("cl.exe")
    results = [benchmark(n, tree, compiler) for n in (100000000, 200000000)]
    (OUT / "summary.json").write_text(json.dumps({str(r["n"]): r["ratios"] for r in results}, indent=2))
