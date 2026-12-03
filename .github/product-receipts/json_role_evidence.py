"""Common inventory, command metadata and result classification for frozen JSON roles."""
import argparse
import hashlib
import json
from pathlib import Path
import re


def require(condition, message):
    if not condition:
        raise ValueError(message)


def read_json(path):
    return json.loads(path.read_bytes())


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")


def stream_identity(raw):
    return {"bytes": len(raw), "sha256": hashlib.sha256(raw).hexdigest()}


def source_paths(root):
    paths = ["demos/02-collections/json_processing.xr"]
    for pattern in ("tests/diff/cases/semantics/json/*.xr", "tests/regression/10_stdlib/*json*.xr",
                    "tests/regression/13_types/*json*.xr"):
        paths.extend(sorted(path.relative_to(root).as_posix() for path in root.glob(pattern)))
    require(len(set(paths)) == len(paths) == 42, f"Expected 42 frozen JSON sources, got {len(paths)}")
    return paths


def role_names(blob):
    text = blob.decode("utf-8-sig")
    names = re.findall(r"(?m)^[ \t]*@test\s+fn\s+(\w+)\s*\(", text)
    annotations = re.findall(r"(?m)^[ \t]*@test\b", text)
    require(len(names) == len(set(names)) == len(annotations), "Unexpected frozen @test declaration")
    return names


def registered_drivers(registration, path_type=Path):
    test, = registration["tests"]
    require(test["name"] == "test_lir_test_role_startup", "Incorrect CTest registration")
    command = test["command"]
    parser = argparse.ArgumentParser()
    for name in ("driver", "vm-driver", "compiler", "include", "work", "source-root"):
        parser.add_argument(f"--{name}", type=path_type, required=True)
    parser.add_argument("--library", nargs="+", required=True)
    parser.add_argument("--kind", choices=("msvc", "gnu"), required=True)
    parser.add_argument("--msvc-runtime", default="MultiThreaded")
    parser.add_argument("--asan", action="store_true")
    return parser.parse_args(command[command.index("--driver"):])


def paired_diagnostic(vm, emission, product):
    # The VM includes the source path and instruction. The C driver omits them.
    source = re.fullmatch(rb"lir_vm_run: source (.+):(\d+:\d+): ([^\r\n]+)\r?\n", vm)
    lower = re.fullmatch(rb"lir_vm_run: lower (.+):(\d+:\d+): (.+?) \[function=\d+ block=\d+ instruction=\d+\]\r?\n", vm)
    if source:
        location, message = source.group(2, 3)
        expected = b"source " + location + b": " + message
        stage = "source"
        match = source
    elif lower:
        location, message = lower.group(2, 3)
        expected = b"lowering: " + message
        stage = "lowering"
        match = lower
    else:
        return None
    if emission.splitlines() != [expected]:
        return None
    path = type(product)(match[1].decode("utf-8"))
    if not path.is_relative_to(product):
        return None
    return [stage, path.relative_to(product).as_posix(), location.decode("ascii"), message.decode("utf-8")]


def classify_role(stages, product):
    if any(result["timeout"] for result in stages.values()):
        return {"outcome": "timeout"}
    vm = stages["vm"]
    emission = stages["emit"]
    if emission["exit"] != 0:
        if (vm["exit"], emission["exit"], vm["out"], emission["out"]) == (1, 1, b"", b""):
            if vm["err"] == emission["err"] and vm["err"].splitlines() == [b"no matching root-module @test declaration"]:
                return {"outcome": "selection_error"}
            detail = paired_diagnostic(vm["err"], emission["err"], product)
            if detail:
                return {"outcome": "same_reject", "diagnostic": detail}
        return {"outcome": "divergence"}
    if stages["compile"]["exit"] != 0:
        return {"outcome": "host_compile_failed"}
    native = stages["native"]
    if any(vm[field] != native[field] for field in ("exit", "out", "err")):
        return {"outcome": "divergence"}
    if vm["exit"] == 0:
        return {"outcome": "paired_pass"}
    return {"outcome": "paired_runtime_failure"}
