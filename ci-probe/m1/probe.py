#!/usr/bin/env python3
"""Time hand-edited generated String append C against the C reference.

argv: src_dir out_dir runtime_archive include_dir cc rounds [pads]
Builds every src/<variant>_<N>.c at each nop pad with the flags `xray build`
uses (the reference with the gate's flags), dumps assembly, then runs all
binaries in alternating order for `rounds` rounds. Each launch prints its
repetitions' nanoseconds; the launch's fastest repetition is its sample.
"""
import json
import pathlib
import platform
import random
import statistics
import subprocess
import sys

if sys.argv[1] != "--summarize":
    SRC = pathlib.Path(sys.argv[1]).resolve()
    OUT = pathlib.Path(sys.argv[2]).resolve()
    ARCHIVE = pathlib.Path(sys.argv[3]).resolve()
    INCLUDE = pathlib.Path(sys.argv[4]).resolve()
    CC = sys.argv[5]
    ROUNDS = int(sys.argv[6])
    PADS = [int(p) for p in sys.argv[7].split(",")] if len(sys.argv) > 7 else [0, 1, 2, 3, 4, 5, 6, 7]
    OUT.mkdir(parents=True, exist_ok=True)

NATIVE = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic", "-O3", "-ffp-contract=off"]
REF = ["-std=c11", "-O2", "-ffp-contract=off"]
LINK = ["-Wl,-dead_strip"] if platform.system() == "Darwin" else ["-Wl,--gc-sections"]


def build():
    products = []
    for source in sorted(SRC.glob("*_*.c")):
        name, size = source.stem.rsplit("_", 1)
        text = source.read_text()
        for pad in PADS:
            stem = f"{name}_{size}_p{pad}"
            c_file = OUT / (stem + ".c")
            c_file.write_text(text.replace("@PAD@", str(pad)))
            exe = OUT / stem
            if name == "ref":
                flags = REF
                subprocess.run([CC, *flags, "-S", str(c_file), "-o", str(OUT / (stem + ".s"))], check=True)
                subprocess.run([CC, *flags, str(c_file), "-o", str(exe)], check=True)
            else:
                flags = [*NATIVE, f"-I{INCLUDE}"]
                subprocess.run([CC, *flags, "-S", str(c_file), "-o", str(OUT / (stem + ".s"))], check=True)
                subprocess.run([CC, *flags, "-c", str(c_file), "-o", str(OUT / (stem + ".o"))], check=True)
                subprocess.run([CC, str(OUT / (stem + ".o")), "-o", str(exe), *LINK, str(ARCHIVE),
                                "-lm", "-pthread", *([] if platform.system() == "Darwin" else ["-ldl"])], check=True)
            products.append({"name": name, "size": int(size), "pad": pad, "exe": str(exe)})
    return products


def run_one(product):
    done = subprocess.run([product["exe"]], capture_output=True, check=True, timeout=120)
    lines = done.stdout.decode().split()
    lengths, nanos = lines[0::2], [int(v) for v in lines[1::2]]
    assert all(int(n) == product["size"] for n in lengths), lengths
    return nanos


def main():
    products = build()
    cpu = ""
    if platform.system() == "Darwin":
        cpu = subprocess.run(["sysctl", "-n", "machdep.cpu.brand_string"], capture_output=True, text=True).stdout.strip()
    else:
        try:
            cpu = next(l.split(":", 1)[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name"))
        except (OSError, StopIteration):
            cpu = platform.processor()
    cc = subprocess.run([CC, "--version"], capture_output=True, text=True).stdout.splitlines()[0]
    samples = []
    rng = random.Random(1)
    for product in products:
        run_one(product)  # warm the file cache
    for round_index in range(ROUNDS):
        order = list(products)
        rng.shuffle(order)
        for product in order:
            nanos = run_one(product)
            samples.append({**{k: product[k] for k in ("name", "size", "pad")}, "round": round_index, "nanos": nanos})
    result = {"cpu": cpu, "cc": cc, "system": platform.platform(), "rounds": ROUNDS, "pads": PADS, "samples": samples}
    (OUT / "probe.json").write_text(json.dumps(result) + "\n")
    summarize(result)


def summarize(result):
    best = {}
    for s in result["samples"]:
        best.setdefault((s["size"], s["name"], s["pad"]), []).append(min(s["nanos"]))
    print(result["cpu"], "|", result["cc"])
    for size in sorted({k[0] for k in best}):
        names = sorted({k[1] for k in best if k[0] == size})
        ref = statistics.median(statistics.median(best[(size, "ref", p)]) for p in result["pads"])
        for name in names:
            per_pad = [statistics.median(best[(size, name, p)]) for p in result["pads"]]
            med = statistics.median(per_pad)
            print(f"{size:>9} {name:5} median-of-pads {med/size:.4f} ns/append  ratio {med/ref:.3f}  "
                  f"pads [{' '.join(f'{v/ref:.2f}' for v in per_pad)}]")


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "--summarize":
        summarize(json.loads(pathlib.Path(sys.argv[2]).read_text()))
    else:
        main()
