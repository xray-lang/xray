"""Record frozen JSON cases and the public validator on a clean product build."""

import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import xml.etree.ElementTree as ET

from native_image import native_image


TESTS = ("test_json_isvalid", "test_json_stdlib_dependencies", "test_json_parse_error_owner", "test_nullable_struct_field",
         "test_stdlib_json_quote", "test_stdlib_json_unquote", "test_stdlib_json_syntax")
DOCUMENTS = b"false\ntrue\nfalse\ntrue\nfalse\ntrue\ntrue\ntrue\nfalse\ntrue\nfalse\nfalse\nfalse\ntrue\n"


def main():
    product, output = (Path(arg).resolve() for arg in sys.argv[1:3])
    commit = sys.argv[3]
    suffix = ".exe" if os.name == "nt" else ""
    binary = product / f"build/xray{suffix}"
    output.mkdir(parents=True)
    sys.path.insert(0, str(product / "tests/lib"))
    from xraytest import proc

    env = {key: value for key, value in os.environ.items() if not key.startswith("XRAY_")}
    env["NO_COLOR"] = "1"

    def ensure_clean():
        head = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=product).decode().strip()
        status = subprocess.check_output(["git", "status", "--porcelain"], cwd=product)
        if head != commit or status:
            raise RuntimeError(f"Expected a clean checkout of {commit}, got {head}: {status!r}")

    def record(folder, name, command, settings=env, timeout=30):
        argv = list(map(str, command))
        result = proc.run(argv, cwd=folder, env=settings, timeout=timeout)
        receipt = {"argv": argv, "cwd": str(folder), "exit": result.returncode, "timeout": result.timed_out}
        for stream in ("stdout", "stderr"):
            raw = getattr(result, stream)
            (folder / f"{name}.{stream}").write_bytes(raw)
            receipt[stream] = {"bytes": len(raw), "sha256": hashlib.sha256(raw).hexdigest()}
        return receipt, result

    def pair(folder, path, settings=env):
        folder.mkdir()
        source = product / path
        git_bytes = subprocess.check_output(["git", "show", f"HEAD:{path}"], cwd=product)
        source_bytes = source.read_bytes()
        if source_bytes not in (git_bytes, git_bytes.replace(b"\n", b"\r\n")):
            raise RuntimeError(f"Unexpected checkout bytes for {path}")
        image = folder / f"program{suffix}"
        vm, vm_result = record(folder, "vm", [binary, "run", source], settings)
        build, build_result = record(folder, "build", [binary, "build", "--native", source, "-o", image], settings)
        row = {
            "source": path,
            "git_source_sha256": hashlib.sha256(git_bytes).hexdigest(),
            "checkout_source_sha256": hashlib.sha256(source_bytes).hexdigest(),
            "vm": vm,
            "build": build,
            "native_published": image.is_file(),
        }
        if build_result.ok and image.is_file():
            row["native_image"] = native_image(image)
            native, native_result = record(folder, "native", [image], settings)
            row["native"] = native
            row["streams_match"] = (vm_result.stdout, vm_result.stderr) == (native_result.stdout, native_result.stderr)
        return row

    def save(data):
        (output / "receipt.json").write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")

    ensure_clean()
    identity_run, version = record(output, "identity", [binary, "--version", "--json"])
    identity = json.loads(version.stdout)
    if not version.ok or identity["commit"] != commit or identity["dirty"] is not False:
        raise RuntimeError(f"Unexpected CLI identity: {identity!r}")

    junit = output / "ctest.xml"
    target, ctest = record(output, "ctest", ["ctest", "--test-dir", product / "build", "--output-on-failure",
                           "--no-tests=error", "-R", f"^({'|'.join(TESTS)})$", "--output-junit", junit], timeout=600)
    names = sorted(case.attrib["name"] for case in ET.parse(junit).iter("testcase")) if junit.exists() else []
    data = {"identity": identity, "identity_command": identity_run, "ctest": target, "ctest_names": names, "cases": []}
    documents = pair(output / "documents", "tests/unit/xir/json_isvalid/documents.xr",
                     {**env, "XRAY_STDLIB_PATH": str(product / "stdlib")})
    data["documents"] = documents
    save(data)

    paths = ["demos/02-collections/json_processing.xr"]
    for pattern in ("tests/diff/cases/semantics/json/*.xr", "tests/regression/10_stdlib/*json*.xr",
                    "tests/regression/13_types/*json*.xr"):
        paths.extend(sorted(path.relative_to(product).as_posix() for path in product.glob(pattern)))
    if len(set(paths)) != 42 or len(paths) != 42:
        raise RuntimeError(f"Expected 42 distinct frozen JSON sources, got {len(paths)}")
    for index, path in enumerate(paths):
        row = pair(output / f"{index:02d}-{Path(path).stem}", path)
        data["cases"].append(row)
        save(data)

    ensure_clean()
    if not ctest.ok or names != sorted(TESTS):
        sys.stdout.buffer.write(ctest.stdout)
        sys.stderr.buffer.write(ctest.stderr)
        raise RuntimeError(f"Expected all {len(TESTS)} CTest gates to complete: {names}")
    for stage in ("vm", "build", "native"):
        result = documents.get(stage, {})
        if result.get("exit") != 0 or result["timeout"] or result["stderr"]["bytes"] != 0:
            raise RuntimeError(f"documents.xr {stage} failed: {result!r}")
    for entry in ("vm", "native"):
        if (output / "documents" / f"{entry}.stdout").read_bytes() != DOCUMENTS:
            raise RuntimeError(f"documents.xr {entry} differed from the 77-byte expectation")
    print(f"Recorded {len(TESTS)} CTest gates, 42 frozen JSON inputs and both 77-byte public validator streams.", flush=True)


if __name__ == "__main__":
    main()
