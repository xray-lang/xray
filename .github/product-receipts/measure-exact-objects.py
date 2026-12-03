"""Run the independent exact-object corpus with the clean product named by --sha."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

from native_image import native_image


BUNDLE = Path(__file__).resolve().parent
SUITES = {"integer-matrix": 193, "scalar-matrix": 215, "large-object": 1}


def digest(data):
    return hashlib.sha256(data).hexdigest()


def git(repo, *arguments):
    return subprocess.check_output(["git", "-C", str(repo), *arguments])


def check_product(repo, cli, sha):
    if git(repo, "rev-parse", "HEAD").decode().strip() != sha or git(repo, "status", "--porcelain"):
        raise ValueError("Product checkout must be clean at the requested SHA")
    identity = json.loads(subprocess.check_output([cli, "--version", "--json"], cwd=repo))
    if identity["commit"] != sha or identity["dirty"] is not False or identity["buildProfile"] != "Release":
        raise ValueError(f"Unexpected product identity {identity}")
    binary = native_image(cli)
    if identity["target"] != binary["target"]:
        raise ValueError("CLI target and native executable format disagree")
    return {"identity": identity, "cli_image": binary}


def stage_sources(repo, inputs, pinned):
    inputs.mkdir()
    modules = inputs / "json"
    modules.mkdir()
    inventory = {}
    # The corpus imports ./json; copy tracked Git bytes, independent of host EOL settings.
    paths = git(repo, "ls-tree", "-r", "--name-only", "-z", "HEAD", "--", "stdlib/json").decode().split("\0")
    for path in paths:
        if not path.endswith(".xr"):
            continue
        relative = Path(path).relative_to("stdlib/json")
        target = modules / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        data = git(repo, "cat-file", "blob", "HEAD:" + path)
        target.write_bytes(data)
        inventory[path] = {"git_blob": git(repo, "rev-parse", "HEAD:" + path).decode().strip(), "sha256": digest(data)}
    for name in SUITES:
        for suffix in (".xr", ".out"):
            filename = name + suffix
            original = BUNDLE / "corpus" / filename
            if digest(original.read_bytes()) != pinned[filename]:
                raise ValueError(f"Pinned corpus digest mismatch for {filename}")
        shutil.copyfile(BUNDLE / "corpus" / (name + ".xr"), inputs / (name + ".xr"))
    return inventory


def invoke(work, label, argv, cwd, commands):
    command = [str(part) for part in argv]
    try:
        process = subprocess.run(command, cwd=cwd, capture_output=True, timeout=30, check=False)
        status, stdout, stderr, timed_out = process.returncode, process.stdout, process.stderr, False
    except subprocess.TimeoutExpired as error:
        status, stdout, stderr, timed_out = None, error.stdout or b"", error.stderr or b"", True
    (work / (label + ".stdout")).write_bytes(stdout)
    (work / (label + ".stderr")).write_bytes(stderr)
    commands[label] = {"argv": command, "cwd": str(cwd), "exit": status, "timed_out": timed_out,
                       "stdout_sha256": digest(stdout), "stderr_sha256": digest(stderr)}
    if status != 0:
        raise RuntimeError(f"{label} exit {status}, timeout={timed_out}, see {work}")
    return stdout, stderr


def run_case(cli, inputs, work, name, host, pinned, entry):
    work.mkdir()
    source = inputs / (name + ".xr")
    expected = (BUNDLE / "corpus" / (name + ".out")).read_bytes()
    binary = work / ("program.exe" if os.name == "nt" else "program")
    commands = {}
    entry.update({"count": SUITES[name], "source_sha256": pinned[source.name],
                  "oracle_sha256": digest(expected), "oracle_bytes": len(expected), "commands": commands})
    vm = invoke(work, "vm", [cli, "run", source], inputs, commands)
    invoke(work, "build", [cli, "build", "--native", source, "-o", binary], inputs, commands)
    entry["image"] = native_image(binary)
    if entry["image"]["target"] != host:
        raise ValueError(f"{name} produced an unexpected native target")
    native = invoke(work, "native", [binary], inputs, commands)
    if vm != (expected, b"") or native != (expected, b""):
        raise ValueError(f"{name} output differs from the pinned oracle")
    entry["pass"] = True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--product", type=Path, required=True)
    parser.add_argument("--cli", type=Path, help="Defaults to the clean checkout's build/xray[.exe]")
    parser.add_argument("--sha", required=True)
    parser.add_argument("--out", type=Path, required=True, help="New receipt directory outside the product checkout")
    args = parser.parse_args()
    repo = args.product.resolve()
    destination = args.out.resolve()
    if not re.fullmatch("[0-9a-f]{40}", args.sha) or destination.is_relative_to(repo):
        parser.error("Supply the exact product SHA and an external output directory")
    cli = (args.cli or repo / "build" / ("xray.exe" if os.name == "nt" else "xray")).resolve()
    destination.mkdir(parents=True, exist_ok=False)
    receipt = {"schema": 1, "cases": {}, "complete": False}
    try:
        product = check_product(repo, cli, args.sha)
        receipt["product"] = product
        pinned = json.loads((BUNDLE / "corpus" / "sha256.json").read_bytes())
        inputs = destination / "inputs"
        receipt["stdlib"] = stage_sources(repo, inputs, pinned)
        for name in SUITES:
            entry = {"pass": False}
            receipt["cases"][name] = entry
            run_case(cli, inputs, destination / name, name, product["identity"]["target"], pinned, entry)
        if check_product(repo, cli, args.sha) != product:
            raise RuntimeError("Product identity changed during measurement")
        receipt["complete"] = True
    finally:
        (destination / "receipt.json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf8")
    print("193 integer cases, 215 scalar cases and the 257-key object matched on both backends.")


if __name__ == "__main__":
    main()
