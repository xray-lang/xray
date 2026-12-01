#!/usr/bin/env python3
"""Time String append loop shapes at several code offsets under MSVC.

argv: shapes_dir ref_c out_dir kit_dir rounds pads(comma list)
Each shapes_dir/<shape>.c holds @PADCODE@ at the start of xrl_f3, replaced by
that many __nop() calls. Products are built with `xray build`'s MSVC flags and
the reference with the gate's flags; launches run in shuffled order and each
launch contributes its fastest repetition.
"""
import json
import pathlib
import random
import statistics
import subprocess
import sys

NATIVE = ["/nologo", "/std:c11", "/utf-8", "/W4", "/WX", "/O2", "/MT", "/fp:precise",
          "/experimental:c11atomics", "/wd4723", "/wd4702"]
REF = ["/nologo", "/std:c11", "/O2", "/Ob2", "/DNDEBUG", "/MT", "/utf-8", "/DXR_OS_WINDOWS=1"]
SYSTEM = ["bcrypt.lib", "advapi32.lib", "userenv.lib", "ws2_32.lib", "synchronization.lib", "crypt32.lib"]


def run(command, cwd):
    done = subprocess.run(command, capture_output=True, text=True, cwd=cwd)
    if done.returncode:
        sys.exit(f"failed: {command}\n{done.stdout}\n{done.stderr}")


def launch(exe, count):
    done = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
    lines = done.stdout.split()
    if done.returncode or not lines or any(int(n) != count for n in lines[0::2]):
        sys.exit(f"{exe} failed: {done.returncode} {done.stdout[:200]} {done.stderr[:200]}")
    return [int(v) for v in lines[1::2]]


def main():
    shapes, ref_c, out, kit = (pathlib.Path(a).resolve() for a in sys.argv[1:5])
    rounds = int(sys.argv[5])
    pads = [int(p) for p in sys.argv[6].split(",")]
    count = int(sys.argv[7]) if len(sys.argv) > 7 else 4000000
    out.mkdir(parents=True, exist_ok=True)
    cpu = subprocess.run(["powershell", "-NoProfile", "-Command", "(Get-CimInstance Win32_Processor).Name"],
                         capture_output=True, text=True).stdout.strip()
    print("cpu:", cpu, flush=True)
    products = {}
    for i in range(2):
        exe = out / f"ref{i}.exe"
        run(["cl", *REF, str(ref_c), f"/Fo{out / f'ref{i}.obj'}", f"/Fe{exe}"], out)
        products[("ref", i)] = exe
    for source in sorted(shapes.glob("*.c")):
        text = source.read_text()
        for pad in pads:
            stem = f"{source.stem}_p{pad:02d}"
            c_file = out / (stem + ".c")
            c_file.write_text(text.replace("@PADCODE@", "__nop(); " * pad))
            obj, exe = out / (stem + ".obj"), out / (stem + ".exe")
            run(["cl", *NATIVE, f"/I{kit / 'include'}", "/c", str(c_file), f"/Fo{obj}"], out)
            run(["link", "/nologo", "/INCREMENTAL:NO", "/SUBSYSTEM:CONSOLE", f"/OUT:{exe}", str(obj),
                 str(kit / "libraries" / "xray_native_runtime.lib"), *SYSTEM], out)
            products[(source.stem, pad)] = exe
    refpad = pathlib.Path(sys.argv[8]).resolve() if len(sys.argv) > 8 else None
    if refpad:
        text = refpad.read_text()
        for pad in pads:
            stem = f"refpad_p{pad:02d}"
            c_file = out / (stem + ".c")
            c_file.write_text(text.replace("@PADCODE@", "__nop(); " * pad))
            exe = out / (stem + ".exe")
            run(["cl", *REF, str(c_file), f"/Fo{out / (stem + '.obj')}", f"/Fe{exe}"], out)
            products[("refpad", pad)] = exe
    for exe in products.values():
        launch(exe, count)
    rng = random.Random(11)
    samples = []
    for r in range(rounds):
        order = list(products.items())
        rng.shuffle(order)
        for (name, pad), exe in order:
            samples.append({"name": name, "pad": pad, "round": r, "nanos": launch(exe, count)})
    result = {"cpu": cpu, "count": count, "rounds": rounds, "pads": pads, "samples": samples}
    (out / "shapes.json").write_text(json.dumps(result) + "\n")
    summarize(result)


def summarize(result):
    best = {}
    for s in result["samples"]:
        best.setdefault((s["name"], s["pad"]), []).append(min(s["nanos"]))
    ref = statistics.median(statistics.median(v) for (n, _), v in best.items() if n == "ref")
    print(result["cpu"], "count", result.get("count"))
    for name in sorted({n for n, _ in best if n != "ref"}):
        per_pad = [statistics.median(best[(name, p)]) / ref for p in result["pads"]]
        print(f"{name:4} median {statistics.median(per_pad):.3f} min {min(per_pad):.3f} max {max(per_pad):.3f}  "
              + " ".join(f"{v:.2f}" for v in per_pad))


if __name__ == "__main__":
    if sys.argv[1] == "--summarize":
        summarize(json.loads(pathlib.Path(sys.argv[2]).read_text()))
    else:
        main()
