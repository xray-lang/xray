#!/usr/bin/env python3
"""Probe the MSVC String append gap on a Windows runner.

argv: src_dir out_dir kit_dir rounds
kit_dir holds include/ and libraries/xray_native_runtime.lib from a CI build.
Builds generated C with the flags `xray build` passes to MSVC and the C
reference with the gate's flags, makes byte-identical copies of some products,
runs everything in shuffled order and records each launch's repetition times
and any addresses the instrumented products print on stderr.
"""
import json
import pathlib
import random
import re
import shutil
import statistics
import subprocess
import sys

if sys.argv[1] != "--summarize":
    SRC, OUT, KIT = (pathlib.Path(a).resolve() for a in sys.argv[1:4])
    ROUNDS = int(sys.argv[4])
    OUT.mkdir(parents=True, exist_ok=True)
NATIVE = ["/nologo", "/std:c11", "/utf-8", "/W4", "/WX", "/O2", "/MT", "/fp:precise",
          "/experimental:c11atomics", "/wd4723", "/wd4702"]
REF = ["/nologo", "/std:c11", "/O2", "/Ob2", "/DNDEBUG", "/MT", "/utf-8", "/DXR_OS_WINDOWS=1"]
SYSTEM = ["bcrypt.lib", "advapi32.lib", "userenv.lib", "ws2_32.lib", "synchronization.lib", "crypt32.lib"]


def run(command, **kw):
    done = subprocess.run(command, capture_output=True, text=True, **kw)
    if done.returncode:
        sys.exit(f"failed: {command}\n{done.stdout}\n{done.stderr}")
    return done


def build(stem, dynamic=True):
    """Compile src/<stem>.c; returns the exe path."""
    source = SRC / (stem + ".c")
    tag = stem + ("" if dynamic else "_fixed")
    exe = OUT / (tag + ".exe")
    obj = OUT / (tag + ".obj")
    if stem.startswith("ref"):
        flags = [*REF, f"/Fa{OUT / (tag + '.asm')}", "/FAs"]
        link = [] if dynamic else ["/link", "/DYNAMICBASE:NO", "/FIXED"]
        run(["cl", *flags, str(source), f"/Fo{obj}", f"/Fe{exe}", *link], cwd=OUT)
    else:
        run(["cl", *NATIVE, f"/I{KIT / 'include'}", "/FAs", f"/Fa{OUT / (tag + '.asm')}", "/c", str(source),
             f"/Fo{obj}"], cwd=OUT)
        extra = [] if dynamic else ["/DYNAMICBASE:NO", "/FIXED"]
        run(["link", "/nologo", "/INCREMENTAL:NO", "/SUBSYSTEM:CONSOLE", f"/OUT:{exe}", str(obj),
             str(KIT / "libraries" / "xray_native_runtime.lib"), *SYSTEM, *extra], cwd=OUT)
    return exe


def copies(exe, count, prefix):
    out = []
    for i in range(count):
        copy = OUT / f"{prefix}{i}.exe"
        shutil.copyfile(exe, copy)
        out.append(copy)
    return out


def launch(exe):
    done = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
    lines = done.stdout.split()
    if done.returncode or not lines or any(int(n) != 4000000 for n in lines[0::2]):
        sys.exit(f"{exe} failed: {done.returncode} {done.stdout[:200]} {done.stderr[:200]}")
    nanos = [int(v) for v in lines[1::2]]
    addresses = re.findall(r"he=([0-9a-f]+)", done.stderr)
    extra = re.findall(r"(?:lit|stack)=([0-9a-f]+)", done.stderr)
    return nanos, addresses, extra


def main():
    cpu = subprocess.run(["powershell", "-NoProfile", "-Command",
                          "(Get-CimInstance Win32_Processor).Name"], capture_output=True, text=True).stdout.strip()
    cl = subprocess.run(["cl"], capture_output=True, text=True).stderr.splitlines()[0]
    print("cpu:", cpu, "|", cl, flush=True)
    products = {}
    ref = build("ref_4000000")
    for i, p in enumerate(copies(ref, 4, "refcopy")):
        products[f"ref#{i}"] = p
    ref_fixed = build("ref_4000000", dynamic=False)
    for i, p in enumerate(copies(ref_fixed, 2, "reffixed")):
        products[f"reffixed#{i}"] = p
    plain = build("plain_4000000")
    for i, p in enumerate(copies(plain, 8, "plaincopy")):
        products[f"plain#{i}"] = p
    plain_fixed = build("plain_4000000", dynamic=False)
    for i, p in enumerate(copies(plain_fixed, 4, "plainfixed")):
        products[f"plainfixed#{i}"] = p
    addr = build("plainaddr_4000000")
    for i, p in enumerate(copies(addr, 8, "plainaddr")):
        products[f"plainaddr#{i}"] = p
    refaddr = build("refaddr_4000000")
    for i, p in enumerate(copies(refaddr, 4, "refaddr")):
        products[f"refaddr#{i}"] = p
    for form in ("assign", "grouped", "grouped_assign", "const", "const_assign"):
        products[form] = build(f"{form}_4000000")
    samples = []
    for exe in products.values():
        launch(exe)
    rng = random.Random(7)
    for r in range(ROUNDS):
        order = list(products.items())
        rng.shuffle(order)
        for name, exe in order:
            nanos, he, extra = launch(exe)
            samples.append({"name": name, "round": r, "nanos": nanos, "he": he, "extra": extra})
    result = {"cpu": cpu, "cl": cl, "rounds": ROUNDS, "samples": samples}
    (OUT / "probe.json").write_text(json.dumps(result) + "\n")
    summarize(result)


def summarize(result):
    best = {}
    addrs = {}
    for s in result["samples"]:
        best.setdefault(s["name"], []).append(min(s["nanos"]))
        if s["he"]:
            fastest = min(range(len(s["nanos"])), key=lambda i: s["nanos"][i])
            addrs.setdefault(s["name"], []).append((s["he"][fastest], s["extra"][:2]))
    refs = [statistics.median(v) for k, v in best.items() if k.startswith("ref#")]
    ref = statistics.median(refs)
    print(result["cpu"], "|", result["cl"])
    for name in sorted(best):
        med = statistics.median(best[name])
        spread = f"{min(best[name])/ref:.3f}-{max(best[name])/ref:.3f}"
        line = f"{name:18} {med/ref:.3f}  ({spread})"
        if name in addrs:
            he = {a for a, _ in addrs[name]}
            line += f"  he(low16)={sorted({int(a, 16) & 0xffff for a in he})[:4]} extra={addrs[name][0][1]}"
        print(line)


if __name__ == "__main__":
    if sys.argv[1] == "--summarize":
        summarize(json.loads(pathlib.Path(sys.argv[2]).read_text()))
    else:
        main()
