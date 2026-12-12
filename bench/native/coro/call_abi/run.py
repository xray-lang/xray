#!/usr/bin/env python3
"""Compare synchronous call ABIs with ordinary C and Go on one host."""
import argparse
import functools
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import statistics
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent
ABIS = ("plain", "status-out", "context-flag", "struct-return")
# Stride exceeds routine function alignment and changes phase within a 64-byte line.
OFFSETS = (0, 80, 160, 240)
SIZES = {"fib": 38, "stored": 200_000_000, "rare": 1024}
QUICK_SIZES = {"fib": 18, "stored": 100_000, "rare": 2}
MASK = (1 << 64) - 1
BIAS = 12_345


def rare_inputs():
    seed = 88172645463325252
    for _ in range(65_536):
        seed ^= (seed << 13) & MASK
        seed ^= seed >> 7
        seed ^= (seed << 17) & MASK
        yield seed >> 8


@functools.cache
def fib(n):
    return n if n < 2 else fib(n - 1) + fib(n - 2)


def cold_input(case):
    if case == "fib":
        return 0  # First F(0) is reached as F(2)'s right child, with F(1) live.
    if case == "stored":
        return 1  # One full iteration has contributed to the saved accumulator.
    selected = (x for x in rare_inputs() if x & 4095 == 0)
    next(selected)
    return next(selected)


def expected(case, n, trip):
    """Value and outermost-first saved frames, independently of the measured programs."""
    frames = []
    if case == "fib":
        if trip == MASK:
            return fib(n), frames
        while n > 2:
            frames.append((1, n, 0))
            n -= 1
        frames.append((2, 2, 1))
        return 0, frames
    if case == "stored":
        count = n if trip == MASK else trip
        value = (count * (count - 1) // 2 + count * BIAS) & MASK
        if trip != MASK:
            return 0, [(3, count, value)]
        return value, frames
    value = 0
    for index, x in enumerate(rare_inputs()):
        if x & 4095 == 0:
            if x == trip:
                return 0, [(4, index, value & MASK)]
            value += x + BIAS
        value += x * 31 + (x >> 7)
    if trip != MASK:
        raise ValueError("missing rare cold input")
    return (value * n) & MASK, frames


def expected_fields(case, n, trip):
    value, frames = expected(case, n, trip)
    digest = 0
    for pc, index, partial in frames:
        digest = (((digest * 31 + pc) * 31 + index) * 31 + partial) & MASK
    return (value, len(frames), digest)


def run_sample(exe, case, n, trip, oracle, *, timeout=60):
    words = subprocess.check_output([exe, case, str(n), str(trip)], text=True,
                                    timeout=timeout).split()
    if len(words) != 6 or not all(word.isascii() and word.isdigit() for word in words):
        raise ValueError(f"{exe.name} {case}: invalid sample {words!r}")
    ns, value, frames, digest, entry, hot = map(int, words)
    # Forced trips only validate the rare branch and can finish within one clock tick.
    if (value, frames, digest) != oracle or max(entry, hot) >= 4096 or (trip == MASK and ns == 0):
        raise ValueError(f"{exe.name} {case} {n} trip={trip}: {words}, expected {oracle}")
    return ns, (entry, hot)


def locate(name):
    executable = shutil.which(name)
    if executable is None:
        raise FileNotFoundError(f"Cannot find required executable: {name}")
    return os.path.abspath(executable)


def version(command):
    p = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       encoding="utf-8", errors="replace", timeout=15)
    if not p.stdout.strip():
        raise RuntimeError(f"Missing tool version for {command}")
    return p.stdout.strip().splitlines()[0]


def processor():
    """The host processor's model name: one compiled kernel can differ by
    a cycle per iteration between processor generations of one vendor."""
    if sys.platform == "win32":
        import winreg
        key = r"HARDWARE\DESCRIPTION\System\CentralProcessor\0"
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, key) as handle:
            return winreg.QueryValueEx(handle, "ProcessorNameString")[0].strip()
    if sys.platform == "darwin":
        return subprocess.run(["sysctl", "-n", "machdep.cpu.brand_string"], capture_output=True, text=True,
                              check=True, timeout=15).stdout.strip()
    for line in Path("/proc/cpuinfo").read_text(encoding="utf-8", errors="replace").splitlines():
        if line.startswith("model name"):
            return line.split(":", 1)[1].strip()
    return platform.processor() or platform.machine()


def padding_source(count, msvc):
    if msvc:
        return ("#include <intrin.h>\nvoid abi_layout_pad(void) {\n" +
                "    __nop();\n" * count + "}\n")
    return ('void abi_layout_pad(void) {\n    __asm__ volatile("' +
            r'\n\t'.join(["nop"] * count) + '");\n}\n')


def build(tmp, cc, go, msvc, flags):
    machine = platform.machine().lower()
    if machine in {"arm64", "aarch64"}:
        nop_width = 4
    elif machine in {"amd64", "x86_64", "x64"}:
        nop_width = 1
    else:
        raise ValueError(f"Unknown no-op width on {machine}")
    ext = ".exe" if os.name == "nt" else ""
    go_exe = tmp / ("control-go" + ext)
    subprocess.run([go, "build", "-o", go_exe, ROOT / "reference.go"], cwd=tmp, check=True)
    pad = tmp / "pad.c"
    executables = {}
    for offset in OFFSETS:
        pad.write_text(padding_source(offset // nop_width, msvc), encoding="ascii")
        executables[offset] = {"go": go_exe}
        for number, abi in enumerate(ABIS):
            exe = tmp / f"{abi}-{offset}{ext}"
            if msvc:
                args = [*flags, f"/DABI={number}", pad, ROOT / "model.c", f"/Fe{exe}",
                        "/link", "/INCREMENTAL:NO", "/OPT:NOICF"]
            else:
                args = [*flags, f"-DABI={number}", pad, ROOT / "model.c", "-o", exe]
            subprocess.run([cc, *args], cwd=tmp, check=True, stdout=subprocess.DEVNULL)
            executables[offset][abi] = exe
    return executables


def measure(executables, sizes, rounds):
    records = []
    ratios = {}
    for case, n in sizes.items():
        oracle = expected_fields(case, n, MASK)
        # The second leaf tests a nonzero partial result on recursive unwind.
        cold_n = 12 if case == "fib" else n
        trigger = cold_input(case)
        cold = expected_fields(case, cold_n, trigger)
        samples = {}
        for offset, variants in executables.items():
            for abi in ABIS[1:]:
                run_sample(variants[abi], case, cold_n, trigger, cold)
            samples[offset] = {abi: [] for abi in variants}
        observed = {}
        for turn in range(rounds):
            # Rotate variant and layout order. Over five rounds every control
            # and candidate occupies every slot on the same machine.
            order = OFFSETS[turn % len(OFFSETS):] + OFFSETS[:turn % len(OFFSETS)]
            for offset in order:
                variants = executables[offset]
                names = list(ABIS) + ["go"]
                start = (turn + OFFSETS.index(offset)) % len(names)
                for abi in names[start:] + names[:start]:
                    ns, address = run_sample(variants[abi], case, n, MASK, oracle)
                    key = (offset, abi)
                    if address != observed.setdefault(key, address):
                        raise ValueError(f"Workload entry offset changed across launches: {case} {key}")
                    samples[offset][abi].append(ns)
        for abi in ABIS:
            actual = [observed[offset, abi] for offset in OFFSETS]
            if any(len(set(addresses)) != len(OFFSETS) for addresses in zip(*actual)):
                raise ValueError(f"{case} {abi}: linker produced repeated layouts {actual}")
        ratios[case] = {}
        for abi in ABIS:
            controls = {}
            for control in ("plain", "go"):
                per_layout = [statistics.median(samples[o][abi]) /
                              statistics.median(samples[o][control]) for o in OFFSETS]
                controls[control] = statistics.median(per_layout)
            ratios[case][abi] = controls
        for offset in OFFSETS:
            for abi, times in samples[offset].items():
                records.append({"case": case, "size": n, "abi": abi, "padding_bytes": offset,
                                "entry_offset": observed[offset, abi][0] if abi != "go" else None,
                                "hot_function_offset": observed[offset, abi][1] if abi != "go" else None,
                                "samples_ns": times, "median_ns": statistics.median(times),
                                "result": oracle[0]})
    return records, ratios


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", required=True, help="C compiler in its normal host environment")
    parser.add_argument("--go", default="go")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--quick", action="store_true", help="short workload for compiler/oracle checks")
    args = parser.parse_args()
    cc, go = locate(args.cc), locate(args.go)
    msvc = Path(cc).stem.lower() in {"cl", "clang-cl"}
    flags = ["/nologo", "/O2", "/std:c11", "/Gy-"] if msvc else ["-std=c11", "-O2"]
    if os.name == "nt":
        flags.append(("/D" if msvc else "-D") + "BENCH_WINDOWS")
    report = {
        "kind": "call-abi model", "mode": "quick" if args.quick else "baseline",
        "host": platform.platform(), "machine": platform.machine(), "processor": processor(),
        "cc": cc, "cc_version": version([cc] if Path(cc).stem.lower() == "cl" else [cc, "--version"]),
        "go_version": version([go, "version"]), "flags": flags, "padding_bytes": OFFSETS,
        "rounds": 1 if args.quick else 5,
        "source_sha256": {name: hashlib.sha256((ROOT / name).read_bytes()).hexdigest()
                          for name in ("model.c", "reference.go", "run.py")},
    }
    with tempfile.TemporaryDirectory(prefix="xray-call-abi-") as name:
        executables = build(Path(name), cc, go, msvc, flags)
        records, ratios = measure(executables, QUICK_SIZES if args.quick else SIZES, report["rounds"])
    report["samples"] = records
    if not args.quick:
        report["median_layout_ratios"] = ratios
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f'{report["mode"]}: verified {len(records)} rows on {report["cc_version"]}')


if __name__ == "__main__":
    main()
