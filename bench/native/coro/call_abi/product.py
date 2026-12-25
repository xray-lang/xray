"""Measure a compiled Xray call kernel and verify its cold and hot paths."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import statistics
import subprocess
import sys
import tempfile

from run import MASK, OFFSETS, QUICK_SIZES, ROOT, SIZES, expected_fields, locate, padding_source, processor, run_sample, version

REPO = ROOT.parents[3]
SUFFIX = ".exe" if os.name == "nt" else ""


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def checked(args, cwd):
    return subprocess.run(args, cwd=cwd, capture_output=True, text=True, check=True, timeout=30)


def product_sample(args, cwd, case, count, *, layout=False, observe=False):
    cold = 8 if case == "fib" else expected_fields(case, 1 if case == "rare" else 3, MASK)[0]
    expected_value = expected_fields(case, count, MASK)[0]
    result = checked(args, cwd)
    fields = result.stdout.splitlines()
    expected_lines = 3 + int(layout) + int(observe)
    if (result.stderr or len(fields) != expected_lines or int(fields[0]) != cold or
            int(fields[1]) != expected_value or int(fields[2]) <= 0):
        raise ValueError(f"unexpected {case} result: {result.stdout!r} {result.stderr!r}")
    offset = int(fields[3]) if layout else None
    if offset is not None and not 0 <= offset < 4096:
        raise ValueError(f"invalid kernel address offset {offset}")
    receipt = None
    if observe:
        cold_sleep, cold_call, cold_alloc, hot_sleep, hot_call, hot_alloc = map(int, fields[-1].split())
        if cold_sleep != (5 if case == "fib" else 1) or cold_call == 0 or any((hot_sleep, hot_call, hot_alloc)):
            raise ValueError(f"unexpected frame counts: {fields[-1]}")
        receipt = {"cold": [cold_sleep, cold_call, cold_alloc], "hot": [hot_sleep, hot_call, hot_alloc]}
    return int(fields[2]), offset, receipt


def product_kernel(case, source):
    # Function numbers depend on the generated image. Identify the measured
    # kernel by its actual call, then verify its layout in each executable.
    return_type = r"(?:XrtTaskStep|int64_t)" if case == "fib" else "XrtTaskStep"
    definitions = re.finditer(rf"^static {return_type} (\w+)\([^;\n]+\) \{{\n(.*?)^\}}", source, re.M | re.S)
    if case == "fib":
        names = []
        for definition in definitions:
            name, body = definition[1], definition[2]
            entries = [name]
            if name.startswith("xrl_compact"):
                entries.append("xrl_fresh" + name.removeprefix("xrl_compact"))
            if any(re.search(r"\b" + re.escape(entry) + r"\(", body) for entry in entries):
                names.append(name)
        # A recursive range clone handles the timed input while its matching
        # continuation body still handles real suspension and resumption.
        range_entries = [name for name in names if name.startswith("xrl_recursive_range")]
        if len(range_entries) == 1 and len(names) == 2:
            range_entry = range_entries[0]
            continuation = "xrl_compact" + range_entry.removeprefix("xrl_recursive_range")
            if continuation in names:
                names = range_entries
    else:
        # Take the address of the loop that calls through the stored entry.
        # Its caller constructs the environment outside the timed interval.
        # A body inlined behind a fresh entry runs the loop in that entry.
        bodies = re.finditer(r"^(?:static|XRL_STEP_BODY) XrtTaskStep (\w+)\([^;\n]+\) \{\n(.*?)^\}", source, re.M | re.S)
        names = [m[1] for m in bodies if re.search(r"\.entry\)->\w+\(", m[2])]
        names = [("xrl_new" + name.removeprefix("xrl_step_body")
                  if name.startswith("xrl_step_body") and
                  re.search(r"^static XrtTaskStep xrl_new" + name.removeprefix("xrl_step_body") + r"\(", source, re.M)
                  else name) for name in names]
    if len(names) != 1:
        raise ValueError(f"cannot identify the unique generated {case} kernel: {names}")
    return names[0]


def measure(args, tmp, report, case, source):
    count = SIZES[case]
    oracle = expected_fields(case, count, MASK)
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
    vm_source = source
    vm_count = count
    if case in ("stored", "rare"):
        # Keep the VM correctness check within the same 30 second command
        # budget on every host. Full-size native timings use the original file.
        vm_count = QUICK_SIZES[case]
        program = source.read_text(encoding="utf-8")
        invocation = f"trial({count})"
        if program.count(invocation) != 1:
            raise ValueError(f"{case} product has no unique full-size entry")
        vm_source = tmp / source.name
        vm_source.write_text(program.replace(invocation, f"trial({vm_count})"), encoding="utf-8")
    product_sample([xray, "run", vm_source], tmp, case, vm_count)
    report.update(vm_n=vm_count, vm_checksum=expected_fields(case, vm_count, MASK)[0], native_checksum=oracle[0])
    report["checked_build_output"] = checked([xray, "build", "-v", "-C", cc, source, "-o", normal], tmp).stderr.splitlines()
    product_sample([normal], tmp, case, count)
    checked([xray, "build", "-c", source, "-o", generated], tmp)
    kernel = product_kernel(case, generated.read_text(encoding="utf-8"))
    report.update(ordinary_product_sha256=sha(normal), generated_sha256=sha(generated))
    wrapper = tmp / "kernel.c"
    wrapper.write_text(f'''#include <inttypes.h>
#include <stdio.h>
#ifdef XR_PRODUCT_OBSERVE
#include "product_observer.h"
#endif
#define main product_main
#include "kernel.inc"
#undef main
extern void abi_layout_pad(void);
int main(int argc, char **argv) {{
    abi_layout_pad();
    int status = product_main(argc, argv);
    printf("%" PRIuPTR "\\n", (uintptr_t){kernel} % 4096);
#ifdef XR_PRODUCT_OBSERVE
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
    libraries = [*archives, *(["kernel32.lib", "bcrypt.lib", "advapi32.lib", "userenv.lib", "ws2_32.lib"]
                               if msvc else ["-lm", "-pthread"])]
    go_bin = tmp / ("go-control" + SUFFIX)
    checked([go, "build", "-o", go_bin, ROOT / "reference.go"], tmp)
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
            flags = [*common, *includes]
            if name == "probe":
                # GCC 13 only warns when the observer names a runtime function
                # that no longer exists, and then counts nothing.
                flags += ["/DXR_PRODUCT_OBSERVE"] if msvc else ["-DXR_PRODUCT_OBSERVE", "-Werror=implicit-function-declaration"]
            inputs = [pad, ROOT / "model.c"] if name == "c" else [pad, wrapper, *libraries]
            output = ["/Fe" + str(exe), "/link", "/INCREMENTAL:NO", "/OPT:NOICF"] if msvc else ["-o", exe]
            checked([cc, *flags, *inputs, *output], tmp)
            if name == "probe":
                _, _, report["frame_counts_sleep_caller_ordinary"] = product_sample([exe], tmp, case, count, layout=True, observe=True)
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
                    ns, offset, _ = product_sample([exe], tmp, case, count, layout=True)
                else:
                    ns, address = run_sample(exe, case, count, MASK, oracle, timeout=30)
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


def main(case):
    source = ROOT / f"product_{case}.xr"
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--build", default=REPO / "build", type=Path)
    p.add_argument("--cc", required=True)
    p.add_argument("--go", default="go")
    p.add_argument("--samples", type=int, default=5)
    p.add_argument("--output", type=Path, required=True)
    args = p.parse_args()
    if args.samples < 1:
        p.error("--samples must be positive")
    inputs = [source, Path(__file__), ROOT/f"product_{case}.py", ROOT/"model.c", ROOT/"reference.go", ROOT/"product_observer.h", ROOT/"run.py"]
    report = {"host":platform.platform(), "processor":processor(), "case":case, "n":SIZES[case], "rounds":args.samples, "warmup":1,
              "unit":"ns inside the kernel", "source_sha256":{p.name:sha(p) for p in inputs}, "layouts":{}}
    try:
        with tempfile.TemporaryDirectory(prefix=f"xray-product-{case}-") as directory:
            measure(args, Path(directory), report, case, source)
        report["status"] = "measured"
        if case in ("stored", "rare"):
            ratio = report["xray_over_c"]
            report["performance_gate"] = {"metric": "xray_over_c", "limit": 1.15, "target": 1.05,
                                          "status": "pass" if ratio <= 1.15 else "fail",
                                          "target_met": ratio <= 1.05}
    except Exception as error:
        report.update(status="failed", error=str(error))
        if isinstance(error, subprocess.CalledProcessError):
            report.update(stdout=error.stdout, stderr=error.stderr)
            print(error.stdout or "", error.stderr or "", sep="", file=sys.stderr)
        raise
    finally:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    if case in ("stored", "rare"):
        gate = report["performance_gate"]
        print(f"{case} C limit {gate['limit']:.2f}: {gate['status']} (target {gate['target']:.2f})")
    print(f"{case} product Xray/Go {report['xray_over_go']:.3f}, Xray/C {report['xray_over_c']:.3f} on {report['processor']}")
