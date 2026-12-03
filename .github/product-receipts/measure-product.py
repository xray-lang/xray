import argparse
import concurrent.futures
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import sys


def capture_diff_commands(runner, binary, evidence):
    """Run the unchanged differential harness while preserving every child receipt."""
    import runpy

    runner = Path(runner).resolve()
    evidence = Path(evidence).resolve()
    evidence.mkdir()
    sys.path.insert(0, str(runner.parent.parent / "lib"))
    from xraytest import proc
    from native_image import native_image

    run = proc.run
    count = 0

    def capture(command, *positional, **options):
        nonlocal count
        argv = list(map(str, command))
        path = Path(argv[0])
        image = native_image(path) if path.name == "aot" and path.is_file() else None
        source = None
        if len(argv) > 2 and argv[1] == "run":
            source = Path(argv[2])
        elif len(argv) == 6 and argv[1:3] == ["build", "--native"] and argv[4] == "-o":
            source = Path(argv[3])
        source_digest = hashlib.sha256(source.read_bytes()).hexdigest() if source is not None else None
        result = run(command, *positional, **options)
        if source is not None and hashlib.sha256(source.read_bytes()).hexdigest() != source_digest:
            raise RuntimeError(f"Frozen source changed during execution: {source}")
        folder = evidence / f"{count:03d}"
        count += 1
        folder.mkdir()
        (folder / "stdout").write_bytes(result.stdout)
        (folder / "stderr").write_bytes(result.stderr)
        stdin = options.get("stdin")
        if isinstance(stdin, bytes):
            (folder / "stdin").write_bytes(stdin)
        receipt = {
            "argv": list(map(str, command)),
            "cwd": str(Path(options.get("cwd") or Path.cwd()).resolve()),
            "exit": result.returncode,
            "timed_out": result.timed_out,
            "timeout": options.get("timeout"),
            "stdin_sha256": hashlib.sha256(stdin).hexdigest() if isinstance(stdin, bytes) else None,
            "stdout_sha256": hashlib.sha256(result.stdout).hexdigest(),
            "stderr_sha256": hashlib.sha256(result.stderr).hexdigest(),
        }
        if source_digest is not None:
            receipt["source_sha256"] = source_digest
        if image is not None:
            receipt["native_image"] = image
        (folder / "receipt.json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
        return result

    if os.environ.get("XRAY_DIFF_JOBS") != "1":
        raise RuntimeError("The differential command recorder needs serial execution")
    proc.run = capture
    sys.argv = [str(runner), binary]
    runpy.run_path(str(runner), run_name="__main__")


def capture_smoke_artifacts(runner, archive, *arguments):
    """Keep generated inputs and real executables past the source runner's temporary scope."""
    import runpy

    runner, archive = Path(runner).resolve(), Path(archive).resolve()
    directory = archive / "smoke"
    storage = directory / "artifacts"
    storage.mkdir(parents=True)
    sys.path.insert(0, str(runner.parent))
    sys.path.insert(0, str(runner.parent.parent / "lib"))
    from native_image import native_image
    from xraytest import proc

    run = proc.run
    evidence = {"images": {}, "inputs": {}}
    suite_images = {str(Path(arguments[index + 1]).resolve())
                    for index, option in enumerate(arguments[:-1])
                    if option in ("--suite-native", "--crypto-suite-native")}

    def capture(command, *positional, **options):
        argv = list(map(str, command))
        executable = Path(argv[0])
        temporary_image = executable.parent.parent == directory and executable.parent.name.startswith("case-")
        if (temporary_image or str(executable) in suite_images) and executable.is_file():
            proof = native_image(executable)
            previous = evidence["images"].get(str(executable))
            if previous is None:
                copy = storage / f"image-{len(evidence['images']):03d}"
                shutil.copyfile(executable, copy)
                if native_image(copy) != proof:
                    raise RuntimeError(f"Archived smoke executable differs: {executable}")
                evidence["images"][str(executable)] = {"file": copy.relative_to(archive).as_posix(), "image": proof}
            elif previous["image"] != proof:
                raise RuntimeError(f"Smoke executable changed: {executable}")
        if len(argv) > 2 and argv[1] in ("run", "build"):
            source = Path(argv[2])
            if (source.parent.parent == directory and source.parent.name.startswith("case-")
                    and source.is_file() and str(source) not in evidence["inputs"]):
                copy = storage / f"source-{len(evidence['inputs']):03d}.xr"
                shutil.copyfile(source, copy)
                evidence["inputs"][str(source)] = copy.relative_to(archive).as_posix()
        return run(command, *positional, **options)

    proc.run = capture
    sys.argv = [str(runner), *arguments]
    try:
        runpy.run_path(str(runner), run_name="__main__")
    finally:
        (directory / "artifacts.json").write_text(json.dumps(evidence, indent=2) + "\n", encoding="utf-8")


if sys.argv[1:2] == ["--record-smoke"]:
    capture_smoke_artifacts(*sys.argv[2:])
    raise SystemExit(0)


if sys.argv[1:2] == ["--record-diff"]:
    if len(sys.argv) != 5:
        raise SystemExit("usage: --record-diff RUNNER XRAY EVIDENCE")
    capture_diff_commands(*sys.argv[2:])
    raise SystemExit(0)


parser = argparse.ArgumentParser()
parser.add_argument("root", type=Path)
parser.add_argument("out", type=Path)
parser.add_argument("commit")
parser.add_argument("combined", type=Path)
parser.add_argument("--modules", nargs="+", help="Keep a partial control that cannot qualify the product")
parser.add_argument("--include-smoke", action="store_true", help="Also collect smoke in a partial control")
for option in ("suite-vm", "suite-native", "suite-generated-c", "crypto-suite-vm",
               "crypto-suite-native", "crypto-suite-generated-dir"):
    parser.add_argument(f"--smoke-{option}", type=Path)
args = parser.parse_args()
root, out = args.root.resolve(), args.out.resolve()
executable_suffix = ".exe" if os.name == "nt" else ""
cli = root / f"build/xray{executable_suffix}"
out.mkdir(parents=True)
sys.path[:0] = [str(root / "scripts"), str(root / "tests/lib")]
from native_image import native_image
from audit_receipts import ALL29_SHA256, SCHEMA, exact_json, need
from stdlib_legacy_oracle import canonical_observation, load_contract, parse_observations
from xraytest import proc

env = {key: val for key, val in os.environ.items() if not key.startswith("XRAY_")}
env.update(NO_COLOR="1", PYTHONUTF8="1", PYTHONDONTWRITEBYTECODE="1",
           XRAY_DIFF_BACKENDS="vm,aot", XRAY_DIFF_JOBS="1", XRAY_DIFF_STDERR="1",
           XRAY_DIFF_EXTRA_CASES_FILE="", XRAY_DIFF_BIN_CACHE_DIR=str(out / "cache"))

def dump(path, data):
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

def stage(folder, name, command, timeout=30, settings=None):
    command = list(map(str, command))
    result = proc.run(command, cwd=folder, env=settings or env, timeout=timeout)
    for stream in ("stdout", "stderr"):
        (folder / f"{name}.{stream}").write_bytes(getattr(result, stream))
    first = result.stderr.decode("utf-8", "replace").splitlines()[:1]
    info = {"argv": command, "cwd": str(folder), "exit": result.returncode,
            "timed_out": result.timed_out, "first": first,
            "stdout_sha256": hashlib.sha256(result.stdout).hexdigest(),
            "stderr_sha256": hashlib.sha256(result.stderr).hexdigest()}
    return info, result

def pair(directory, source):
    native = directory / f"program{executable_suffix}"
    source_digest = hashlib.sha256(source.read_bytes()).hexdigest()
    vm_info, vm = stage(directory, "vm", [cli, "run", source])
    build_info, build = stage(directory, "build", [cli, "build", "--native", source, "-o", native])
    need(hashlib.sha256(source.read_bytes()).hexdigest() == source_digest, f"Source changed: {source}")
    record = {"source": str(source), "source_sha256": source_digest,
              "vm": vm_info, "build": build_info, "native_published": native.is_file(), "paired": False}
    if build.ok and native.is_file():
        record['native_image'] = native_image(native)
        ran_info, ran = stage(directory, "native", [native])
        record["native"] = ran_info
        record["paired"] = vm.ok and ran.ok and vm.stdout == ran.stdout and vm.stderr == ran.stderr == b""
    return record, vm.stdout

def measure(module):
    directory = out / module
    directory.mkdir()
    contract_dir, contract = load_contract(root, module)
    record, vm_stdout = pair(directory, contract_dir / "probes/current.xr")
    expected_file = root / contract["legacy_cases_manifest"]
    expected = {row["case"]: canonical_observation(row)
                for line in expected_file.read_text(encoding="utf-8").splitlines() if line.strip()
                for row in [json.loads(line)] if row["classification"] == "required"}
    record["required"] = len(expected)
    record["oracle_match"] = False
    if record["paired"]:
        try:
            observed = {row["case"]: row for row in parse_observations(vm_stdout, record["source"])}
            mismatches = [case for case, want in expected.items() if not exact_json(observed.get(case), want)]
            record["oracle_match"] = bool(expected and not mismatches)
            record["oracle_mismatches"] = mismatches
        except ValueError as exc:
            record["oracle_error"] = str(exc)
    manifest = root / contract["diff_cases_manifest"]
    cases = [line.strip() for line in manifest.read_text(encoding="utf-8").splitlines()
             if line.strip() and not line.lstrip().startswith("#")]
    settings = dict(env, XRAY_DIFF_CASES_FILE=str(manifest), XRAY_TEST_CASE_TIMEOUT="30")
    info, diff = stage(directory, "frozen-diff",
                       [sys.executable, "-B", "-X", "utf8", Path(__file__).resolve(), "--record-diff",
                        root / "tests/diff/run_backend_diff.py", cli, directory / "frozen-commands"],
                       timeout=600, settings=settings)
    match = re.search(rb"=== Results: (\d+) passed, (\d+) failed, (\d+) refused, (\d+) skipped ===", diff.stdout)
    info["counts"] = [int(value) for value in match.groups()] if match else None
    info["expected"] = len(cases)
    record["frozen_diff"] = info
    # The repository diff harness also permits matched runtime failures without a stdout oracle.
    # Count a functional suite only when every listed guest really exited successfully.
    commands = [json.loads(path.read_bytes()) for path in (directory / "frozen-commands").glob("*/receipt.json")]
    vm_runs = [row for row in commands if row["argv"][:2] == [str(cli), "run"]]
    native_runs = [row for row in commands if "native_image" in row]
    guest_pass = (len(vm_runs) == len(native_runs) == len(cases) and
                  all(row["exit"] == 0 and row["timed_out"] is False for row in (*vm_runs, *native_runs)))
    record["full_pass"] = bool(record["oracle_match"] and diff.ok and guest_pass and
                               info["counts"] == [len(cases), 0, 0, 0])
    dump(directory / "receipt.json", record)
    print(module, record["vm"]["exit"], record["build"]["exit"], record["paired"],
          info["counts"], record["full_pass"], record["vm"]["first"], flush=True)
    return module, record

def verify_checkout(phase):
    head, head_run = stage(out, f"{phase}-head", ["git", "-C", root, "rev-parse", "HEAD"])
    status, status_run = stage(out, f"{phase}-status", ["git", "-C", root, "status", "--porcelain"])
    if not head_run.ok or head_run.stdout.decode().strip() != args.commit or not status_run.ok or status_run.stdout:
        raise RuntimeError(f"Source checkout must be clean and at {args.commit}")
    return {"head": head, "status": status}


start_checkout = verify_checkout("initial")
version, version_run = stage(out, "identity", [cli, "--version", "--json"])
need(version_run.ok and not version_run.stderr, version)
identity = json.loads(version_run.stdout)
need((identity["commit"], identity["dirty"], identity["buildProfile"]) == (args.commit, False, "Release") and
     {"vm", "aot"} <= set(identity["features"]), identity)
stored_cli = out / "compiler" / cli.name
stored_cli.parent.mkdir()
shutil.copyfile(cli, stored_cli)
cli_image = native_image(cli)
if native_image(stored_cli) != cli_image or cli_image["target"] != identity["target"]:
    raise RuntimeError("Archived compiler does not match measured CLI")
dump(out / "build-identity.json", {"schema": SCHEMA, "identity": identity, "cli": str(cli),
                                 "archived_cli": stored_cli.relative_to(out).as_posix(), "cli_image": cli_image,
                                 "archive_root": str(out), "source_root": str(root),
                                 "initial_checkout": start_checkout, "version_command": version})
smoke_runner = root / "tests/smoke/run_smoke.py"
sys.path.insert(0, str(smoke_runner.parent))
from run_smoke import discover
modules = sorted(Path(source.path).parent.name for source in discover(root).values() if source.group == "stdlib")
need(len(modules) == len(set(modules)) == 29, modules)
if args.modules:
    need(len(args.modules) == len(set(args.modules)) and set(args.modules) <= set(modules), args.modules)
if not args.modules or args.include_smoke:
    all_dir = out / "all29"
    all_dir.mkdir()
    combined = args.combined.resolve()
    need(hashlib.sha256(combined.read_bytes()).hexdigest() == ALL29_SHA256, combined)
    need(sorted(line.split()[1] for line in combined.read_text(encoding="utf-8").splitlines()
                if line.startswith("import ")) == modules, combined)
    sealed = all_dir / "source.xr"
    shutil.copyfile(combined, sealed)
    record, _ = pair(all_dir, sealed)
    dump(all_dir / "receipt.json", record)
    print("all29", record["vm"]["exit"], record["build"]["exit"], record["vm"]["first"], flush=True)
    smoke_arguments = [sys.executable, "-B", "-X", "utf8", Path(__file__).resolve(), "--record-smoke",
                       smoke_runner, out, "--root", root, "--binary", cli, "--output", out / "smoke",
                       "--crypto-native-plan", root / f"build/tests/lir/lir_c_run{executable_suffix}"]
    for option in ("suite-vm", "suite-native", "suite-generated-c", "crypto-suite-vm",
                   "crypto-suite-native", "crypto-suite-generated-dir"):
        value = getattr(args, f"smoke_{option.replace('-', '_')}")
        if value is not None:
            smoke_arguments.extend([f"--{option}", value.resolve()])
    smoke, _ = stage(out, "smoke", smoke_arguments, timeout=630)
    dump(out / "smoke-receipt.json", smoke)
    print("smoke", smoke["exit"], flush=True)

if args.modules:
    modules = sorted(args.modules)
records = {}
with concurrent.futures.ThreadPoolExecutor(max_workers=1) as pool:
    pending = [pool.submit(measure, module) for module in modules]
    for future in concurrent.futures.as_completed(pending):
        module, record = future.result()
        records[module] = record
        dump(out / "receipt.json", {"schema": SCHEMA, "identity": identity, "modules": dict(sorted(records.items()))})
passed = [module for module in modules if records[module]["full_pass"]]
if native_image(cli) != cli_image:
    raise RuntimeError("Compiler image changed during measurement")
dump(out / "summary.json", {"schema": SCHEMA, "identity": identity, "modules_measured": modules, "full_pass": passed,
                            "final_checkout": verify_checkout("final")})
print("full_pass", len(passed), "/", len(modules), flush=True)
