"""Sample the synchronous path of a real suspending recursive Xray function."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import statistics
import subprocess
import tempfile

from run import MASK, OFFSETS, ROOT, SIZES, expected_fields, locate, padding_source, run_sample, version

SOURCE = ROOT / "product_fib.xr"
REPO = ROOT.parents[3]
COUNT = SIZES["fib"]
ORACLE = expected_fields("fib", COUNT, MASK)
SUFFIX = ".exe" if os.name == "nt" else ""


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def checked(args, cwd):
    return subprocess.run(args, cwd=cwd, capture_output=True, text=True, check=True, timeout=30)


def product_sample(args, cwd, *, layout=False, observe=False):
    result = checked(args, cwd)
    fields = result.stdout.splitlines()
    expected_lines = 3 + int(layout) + int(observe)
    if (result.stderr or len(fields) != expected_lines or fields[0] != "8" or
            int(fields[1]) != ORACLE[0] or int(fields[2]) <= 0):
        raise ValueError(f"unexpected recursive result: {result.stdout!r} {result.stderr!r}")
    offset = int(fields[3]) if layout else None
    if offset is not None and not 0 <= offset < 4096:
        raise ValueError(f"invalid kernel address offset {offset}")
    receipt = None
    if observe:
        cold_sleep, cold_call, cold_alloc, hot_sleep, hot_call, hot_alloc = map(int, fields[-1].split())
        if cold_sleep != 5 or cold_call == 0 or any((hot_sleep, hot_call, hot_alloc)):
            raise ValueError(f"unexpected frame counts: {fields[-1]}")
        receipt = {"cold": [cold_sleep, cold_call, cold_alloc], "hot": [hot_sleep, hot_call, hot_alloc]}
    return int(fields[2]), offset, receipt


def recursive_worker(source):
    # Prove layout variation on the recursive kernel, whose emitted number
    # varies with the module. Only one step worker calls itself here.
    definitions = re.finditer(r"^static XrtTaskStep (\w+)\([^;\n]+\) \{\n(.*?)^\}", source, re.M | re.S)
    names = [m[1] for m in definitions if re.search(r"\b" + re.escape(m[1]) + r"\(", m[2])]
    if len(names) != 1:
        raise ValueError(f"cannot identify the unique generated recursive step: {names}")
    return names[0]


def measure(args, tmp, report):
    cc, go = locate(args.cc), locate(args.go)
    msvc = Path(cc).stem.lower() in ("cl", "clang-cl")
    build_dir = args.build.resolve()
    xray = build_dir / ("xray" + SUFFIX)
    header = (build_dir / "generated/xray_native_link_paths.h").read_text(encoding="utf-8")
    libraries = re.search(r"xrt_native_development_libraries\[\]\s*=\s*\{([^}]+)\}", header)
    if not libraries:
        raise ValueError("native development archive list missing")
    archives = [Path(s) for s in re.findall(r'"([^"\n]+)"', libraries[1])]
    if len(archives) != 1 or not archives[0].is_file():
        raise ValueError(f"unexpected product runtime archives: {archives}")
    report.update(compiler=cc, cc_version=version([cc] if msvc and Path(cc).stem.lower() == "cl" else [cc,"--version"]),
                  go_version=version([go, "version"]), runtime_sha256=sha(archives[0]), xray_sha256=sha(xray))

    normal = tmp / ("normal" + SUFFIX)
    generated = tmp / "kernel.inc"
    product_sample([xray, "run", SOURCE], tmp)
    report["checked_build_output"] = checked([xray, "build", "-v", "-C", cc, SOURCE, "-o", normal], tmp).stderr.splitlines()
    product_sample([normal], tmp)
    checked([xray, "build", "-c", SOURCE, "-o", generated], tmp)
    kernel = recursive_worker(generated.read_text(encoding="utf-8"))
    report.update(vm_checksum=ORACLE[0], ordinary_product_sha256=sha(normal), generated_sha256=sha(generated))
    wrapper = tmp / "kernel.c"
    wrapper.write_text(f'''#include <inttypes.h>
#include <stdio.h>
#ifdef XR_FIB_OBSERVE
#include "fib_observer.h"
#endif
#define main product_main
#include "kernel.inc"
#undef main
extern void abi_layout_pad(void);
int main(int argc, char **argv) {{
    abi_layout_pad();
    int status = product_main(argc, argv);
    printf("%" PRIuPTR "\\n", (uintptr_t){kernel} % 4096);
#ifdef XR_FIB_OBSERVE
    (void)observed_frame;
    printf("%zu %zu %zu %zu %zu %zu\\n",cold_sleeps,cold_callers,cold_frames,
        sleep_frames-cold_sleeps,callers-cold_callers,frames-cold_frames);
#endif
    return status;
}}
''', encoding="utf-8")
    common = ["/nologo", "/std:c11", "/O2", "/Gy-", "/DBENCH_WINDOWS"] if msvc else ["-std=c11", "-O2"]
    if msvc:
        crt = int(re.search(r"#define XRT_NATIVE_CRT (\d+)", header)[1])
        common += [("/MT", "/MTd", "/MD", "/MDd")[crt], "/utf-8"]
        if Path(cc).stem.lower() == "cl":
            common += ["/experimental:c11atomics", "/wd4723"]
    includes = [("/I" if msvc else "-I") + str(p) for p in (REPO / "include", ROOT)]
    libraries = [*archives, *(["kernel32.lib", "bcrypt.lib", "advapi32.lib", "userenv.lib"]
                               if msvc else ["-lm", "-pthread"])]
    go_bin = tmp / ("go-control" + SUFFIX)
    subprocess.run([go, "build", "-o", go_bin, ROOT / "reference.go"], cwd=tmp, check=True)
    report["go_sha256"] = sha(go_bin)
    report["common_flags"] = common
    machine = platform.machine().lower()
    if machine not in ("aarch64", "arm64", "amd64", "x86_64", "x64"):
        raise ValueError(f"unknown instruction width for {machine}")
    width = 4 if machine in ("aarch64", "arm64") else 1
    binaries = {}
    for pad_bytes in OFFSETS:
        pad = tmp / "pad.c"
        pad.write_text(padding_source(pad_bytes // width, msvc), encoding="ascii")
        variants = {}
        for name in ("c", "xray", "probe") if pad_bytes == 0 else ("c", "xray"):
            exe = tmp / (f"{name}-{pad_bytes}" + SUFFIX)
            flags = [*common, *includes, *([("/D" if msvc else "-D") + "XR_FIB_OBSERVE"] if name == "probe" else [])]
            inputs = [pad, ROOT / "model.c"] if name == "c" else [pad, wrapper, *libraries]
            output = ["/Fe" + str(exe), "/link", "/INCREMENTAL:NO", "/OPT:NOICF"] if msvc else ["-o", exe]
            checked([cc, *flags, *inputs, *output], tmp)
            if name == "probe":
                _, _, report["frame_counts_sleep_caller_ordinary"] = product_sample([exe], tmp, layout=True, observe=True)
            else:
                variants[name] = exe
        binaries[pad_bytes] = {**variants, "go": go_bin}
        report["layouts"][pad_bytes] = {"sha256": {k:sha(v) for k, v in variants.items()},
                                       "kernel_offsets": {}, "samples": []}
    for turn in range(args.samples + 1):
        for pos in range(len(OFFSETS)):
            pad_bytes = OFFSETS[(turn + pos) % len(OFFSETS)]
            layout = report["layouts"][pad_bytes]
            names = ["xray", "go", "c"]
            first = (turn + pos) % len(names)
            row = {}
            for name in names[first:] + names[:first]:
                exe = binaries[pad_bytes][name]
                if name == "xray":
                    ns, offset, _ = product_sample([exe], tmp, layout=True)
                else:
                    ns, address = run_sample(exe, "fib", COUNT, MASK, ORACLE)
                    offset = address[1] if name == "c" else None
                if name != "go" and offset != layout["kernel_offsets"].setdefault(name, offset):
                    raise ValueError(f"{name} kernel moved between processes")
                row[name] = ns
            if turn:
                layout["samples"].append(row)
    for name in ("xray", "c"):
        if len({r["kernel_offsets"][name] for r in report["layouts"].values()}) != len(OFFSETS):
            raise ValueError(f"padding did not produce four distinct {name} kernel offsets")
    for layout in report["layouts"].values():
        med = {k: statistics.median(row[k] for row in layout["samples"]) for k in ("xray", "c", "go")}
        layout.update(median_ns=med, xray_over_go=med["xray"]/med["go"], xray_over_c=med["xray"]/med["c"])
    for ratio in ("xray_over_go","xray_over_c"):
        report[ratio] = statistics.median(r[ratio] for r in report["layouts"].values())


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--build", default=REPO / "build", type=Path)
    p.add_argument("--cc", required=True)
    p.add_argument("--go", default="go")
    p.add_argument("--samples", type=int, default=5)
    p.add_argument("--output", type=Path, required=True)
    args = p.parse_args()
    if args.samples < 1:
        p.error("--samples must be positive")
    inputs = [SOURCE, Path(__file__), ROOT/"model.c", ROOT/"reference.go", ROOT/"fib_observer.h", ROOT/"run.py"]
    report = {"host":platform.platform(), "case":"fib", "n":COUNT, "rounds":args.samples, "warmup":1,
              "unit":"ns inside the kernel", "source_sha256":{p.name:sha(p) for p in inputs}, "layouts":{}}
    try:
        with tempfile.TemporaryDirectory(prefix="xray-product-fib-") as directory:
            measure(args, Path(directory), report)
        report["status"] = "measured"
    except Exception as error:
        report.update(status="failed", error=str(error))
        if isinstance(error, subprocess.CalledProcessError):
            report.update(stdout=error.stdout, stderr=error.stderr)
        raise
    finally:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"recursive product Xray/Go {report['xray_over_go']:.3f}, Xray/C {report['xray_over_c']:.3f}")


if __name__ == "__main__":
    main()
