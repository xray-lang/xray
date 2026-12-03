"""Collect each original 1303 test through the registered VM and C11 drivers."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys

from native_image import native_image


EXPECTED_REJECTED = {"test_strict_type_modify_existing", "test_readonly_field"}
FIELD_WRITE_DIAGNOSTIC = b"non-container place is not supported by LIR lowering yet"


def drivers(product):
    registration = subprocess.check_output([
        "ctest", "--test-dir", product / "build", "-R", "^test_lir_test_role_startup$", "--show-only=json-v1",
    ])
    test, = json.loads(registration)["tests"]
    command = test["command"]
    parser = argparse.ArgumentParser()
    for name in ("driver", "vm-driver", "compiler", "include", "work", "source-root"):
        parser.add_argument(f"--{name}", type=Path, required=True)
    parser.add_argument("--library", nargs="+", required=True)
    parser.add_argument("--kind", required=True)
    parser.add_argument("--msvc-runtime")
    parser.add_argument("--asan", action="store_true")
    return parser.parse_args(command[command.index("--driver"):])


def main():
    product, output, source = (Path(arg).resolve() for arg in sys.argv[1:])
    output.mkdir(parents=True)
    sys.path.insert(0, str(product / "tests/lir"))
    from test_lir_pipeline_eval import compile_command
    from test_lir_test_role_startup import invoke

    args = drivers(product)
    windows = sys.platform == "win32"
    xray = product / "build" / ("xray.exe" if windows else "xray")
    status, raw, stderr = invoke(output, "identity", [xray, "--version", "--json"])
    identity = json.loads(raw)
    head = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=product).decode().strip()
    dirty = subprocess.check_output(["git", "status", "--porcelain"], cwd=product)
    if status or stderr or dirty or identity["dirty"] is not False or identity["commit"] != head:
        raise RuntimeError(f"Expected a clean product with matching CLI identity: {identity!r} {dirty!r}")

    path = source.relative_to(product).as_posix()
    contents = source.read_bytes()
    blob = subprocess.check_output(["git", "show", f"HEAD:{path}"], cwd=product)
    if contents not in (blob, blob.replace(b"\n", b"\r\n")):
        raise RuntimeError(f"Unexpected working-tree bytes for {path}")
    names = re.findall(r"@test\s+fn\s+(\w+)\s*\(", contents.decode("utf-8-sig"))
    if len(names) != 7 or len(set(names)) != 7 or not EXPECTED_REJECTED.issubset(names):
        raise RuntimeError(f"Unexpected role inventory: {names!r}")
    data = {
        "identity": identity, "source": str(source), "source_git_path": path,
        "sha256": hashlib.sha256(contents).hexdigest(), "git_sha256": hashlib.sha256(blob).hexdigest(), "roles": {},
    }
    failures = []
    for name in names:
        folder = output / name
        folder.mkdir()
        selection = ["--stdlib", product / "stdlib", "--test", name]
        code = folder / "a.c"
        image = folder / ("a.exe" if windows else "a-native")
        vm = invoke(folder, "register", [args.vm_driver, source, *selection])
        emission = invoke(folder, "emit", [args.driver, source, code, *selection])
        result = {"vm": vm[0], "emit": emission[0]}
        if not emission[0]:
            compile_result = invoke(folder, "compile", compile_command(args, code, image))
            result["compile"] = compile_result[0]
            if not compile_result[0]:
                result["native_image"] = native_image(image)
                native = invoke(folder, "native", [image])
                result["native"] = native[0]
                result["equal"] = native == vm
        data["roles"][name] = result
        if name in EXPECTED_REJECTED:
            if (result != {"vm": 1, "emit": 1} or code.exists() or image.exists() or
                    any(FIELD_WRITE_DIAGNOSTIC not in outcome[2] for outcome in (vm, emission))):
                failures.append(name)
        elif not (result.get("compile") == result.get("native") == 0 and result.get("equal")):
            failures.append(name)
        print(name, {key: value for key, value in result.items() if key != "native_image"}, flush=True)

    (output / "receipt.json").write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
    if failures:
        raise RuntimeError(f"Unexpected role results: {failures!r}")


if __name__ == "__main__":
    main()
