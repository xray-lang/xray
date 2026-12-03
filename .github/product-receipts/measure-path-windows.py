"""Record the product deadline and separate C generation and MSVC phases."""

import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time


PRODUCT_LIMIT = 30
MSVC_DIAGNOSTIC_LIMIT = 90
CASES = {
    "primary": "tests/stdlib/contracts/path/probes/current.xr",
    "module": "tests/diff/cases/semantics/stdlib/path_module.xr",
    "string-ops": "tests/diff/cases/semantics/stdlib/path_string_ops.xr",
}


def msvc_arguments(product, env):
    header = (product / "build/generated/xray_native_link_paths.h").read_text(encoding="utf-8")
    crt = int(re.search(r"^#define XRT_NATIVE_CRT (\d+)$", header, re.MULTILINE).group(1))
    sdk = Path(env["WINDOWSSDKDIR"]) / "Include" / env["WINDOWSSDKVERSION"].strip("\\/")
    includes = [product / "include", Path(env["VCTOOLSINSTALLDIR"]) / "include", *(sdk / name for name in ("ucrt", "shared", "um"))]
    if not all(path.is_dir() for path in includes):
        raise RuntimeError(f"Missing the MSVC include directories: {includes!r}")
    return ["/nologo", "/std:c11", "/utf-8", "/W4", "/WX", "/O2", ("/MT", "/MTd", "/MD", "/MDd")[crt],
            "/fp:precise", "/experimental:c11atomics", "/wd4723", "/wd4702", "/X", "/c",
            *(f"/I{path}" for path in includes)]


def main():
    parent_dir, parent_sha, candidate_dir, candidate_sha, output_dir = sys.argv[1:]
    parent, candidate, output = (Path(path).resolve() for path in (parent_dir, candidate_dir, output_dir))
    output.mkdir(parents=True)
    sys.path.insert(0, str(parent / "tests/lib"))
    from xraytest import proc

    env = {name: value for name, value in os.environ.items() if not name.startswith("XRAY_")}
    env["NO_COLOR"] = "1"
    compiler = shutil.which("cl.exe", path=env["PATH"])
    if compiler is None:
        raise RuntimeError("MSVC was not configured on the runner")

    def record(folder, name, command, timeout=PRODUCT_LIMIT):
        command = list(map(str, command))
        start = time.perf_counter()
        result = proc.run(command, cwd=folder, env=env, timeout=timeout)
        elapsed = time.perf_counter() - start
        row = {"argv": command, "cwd": str(folder), "exit": result.returncode, "timeout_limit": timeout,
               "seconds": elapsed, "timed_out": result.timed_out,
               "native_deadline": b"operation=deadline" in result.stderr}
        for stream in ("stdout", "stderr"):
            raw = getattr(result, stream)
            (folder / f"{name}.{stream}").write_bytes(raw)
            row[f"{stream}_sha256"] = hashlib.sha256(raw).hexdigest()
        return row, result

    def clean(project, commit):
        head = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=project).decode().strip()
        status = subprocess.check_output(["git", "status", "--porcelain"], cwd=project)
        if head != commit or status:
            raise RuntimeError(f"Expected clean {commit}, got {head}: {status!r}")

    def save():
        (output / "receipt.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")

    products = {"parent": (parent, parent_sha), "candidate": (candidate, candidate_sha)}
    identities = {}
    evidence = {}
    summary = {"identities": identities, "compiler": compiler, "sources": evidence, "product": [], "diagnostic": []}
    for label, (project, commit) in products.items():
        clean(project, commit)
        xray = project / "build/xray.exe"
        _, identity = record(output, f"identity-{label}", [xray, "--version", "--json"])
        info = json.loads(identity.stdout)
        if not identity.ok or info["commit"] != commit or info["dirty"] is not False:
            raise RuntimeError(f"Unexpected CLI identity {info!r}")
        identities[label] = info
    for name, relative in CASES.items():
        parent_bytes, candidate_bytes = ((project / relative).read_bytes() for project, _ in products.values())
        if parent_bytes != candidate_bytes:
            raise RuntimeError(f"Source differs between checkouts: {relative}")
        evidence[name] = {"path": relative, "sha256": hashlib.sha256(parent_bytes).hexdigest()}
    save()

    for run, order in enumerate((tuple(products), tuple(reversed(products))), 1):
        for case, relative in CASES.items():
            source = parent / relative
            for label in order:
                project, _ = products[label]
                xray = project / "build/xray.exe"
                folder = output / f"product-{run}-{case}-{label}"
                folder.mkdir()
                image = folder / "program.exe"
                row = {"case": case, "round": run, "product": label}
                row["vm"], vm = record(folder, "vm", [xray, "run", source])
                row["build"], build = record(folder, "build", [xray, "build", "--native", source, "-o", image])
                if build.ok and image.is_file():
                    row["native"], native = record(folder, "native", [image])
                    row["streams_equal"] = vm.ok and native.ok and (vm.stdout, vm.stderr) == (native.stdout, native.stderr)
                summary["product"].append(row)
                save()
                print(label, case, run, row["build"]["seconds"], build.returncode, build.timed_out, flush=True)

    for case, relative in CASES.items():
        source = parent / relative
        for label, (project, _) in products.items():
            xray = project / "build/xray.exe"
            folder = output / f"diagnostic-{case}-{label}"
            folder.mkdir()
            generated = folder / "path.c"
            row = {"case": case, "product": label}
            row["emit"], emission = record(folder, "emit", [xray, "build", "-c", source, "-o", generated])
            if emission.ok and generated.is_file():
                row["c_sha256"] = hashlib.sha256(generated.read_bytes()).hexdigest()
                row["msvc"], _ = record(folder, "msvc", [compiler, *msvc_arguments(project, env), generated,
                                                        f"/Fo{folder / 'path.obj'}"], timeout=MSVC_DIAGNOSTIC_LIMIT)
            summary["diagnostic"].append(row)
            save()
    for project, commit in products.values():
        clean(project, commit)
    if len(summary["product"]) != 12 or len(summary["diagnostic"]) != 6:
        raise RuntimeError("The alternating comparison was incomplete")


if __name__ == "__main__":
    main()
