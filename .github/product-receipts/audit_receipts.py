"""Audit the raw artifacts collected by the Xray product receipt runner."""
from functools import lru_cache
from hashlib import sha256
import importlib
import json
from pathlib import Path, PurePosixPath, PureWindowsPath
import re
import subprocess
import sys

from native_image import native_image

SCHEMA = 2
ALL29_SHA256 = "2214bfd3a30b78e313eab71cad4ee93dffc4034ba50f6a3c9007b991191b429e"
CASE_REPORT = re.compile(r"^  (\S+\.xr) +((?:PASS|FAIL|REFUSED|SKIP)\b[^\r\n]*)\r?$", re.M)


def need(condition, detail):
    if not condition:
        raise ValueError(str(detail))


def read(path):
    return json.loads(path.read_bytes())


def digest(content):
    return sha256(content).hexdigest()


def exact_json(left, right):
    """Keep booleans, integers and floats distinct in archived observations."""
    try:
        return (json.dumps(left, sort_keys=True, allow_nan=False) ==
                json.dumps(right, sort_keys=True, allow_nan=False))
    except ValueError:
        return False


def checked_stream(path, expected_hash):
    raw = path.read_bytes()
    need(digest(raw) == expected_hash, f"Stream digest differs: {path}")
    return raw


def raw_stage(directory, record, prefix="", exit_key="exit"):
    need(type(record["timed_out"]) is bool and type(record[exit_key]) is int, record)
    values = tuple(checked_stream(directory / f"{prefix}{name}", record[f"{name}_sha256"])
                   for name in ("stdout", "stderr"))
    return None if record["timed_out"] else (record[exit_key], *values)


def successful(witness):
    return witness is not None and witness[0] == 0


def paired(witness):
    return bool(witness is not None and successful(witness[0]) and witness[0] == witness[1])


def child_of(path, parent, target):
    """Read a captured host path on either host without relying on local path rules."""
    path_type = PureWindowsPath if target.startswith("windows-") else PurePosixPath
    child, base = path_type(path), path_type(parent)
    need(child.is_absolute() and base.is_absolute() and ".." not in child.parts and
         ".." not in base.parts, f"Invalid recorded path: {path}")
    try:
        relative = child.relative_to(base)
    except ValueError as exc:
        raise ValueError(f"Recorded path {path} is outside {parent}") from exc
    need(bool(relative.parts), f"Expected a file under {parent}")
    return Path(*relative.parts)


def archived(archive, relative):
    relative = Path(relative)
    need(not relative.is_absolute() and ".." not in relative.parts, relative)
    file = archive / relative
    need(file.resolve().is_relative_to(archive.resolve()), f"Archive path escapes: {relative}")
    return file


class Checkout:
    def __init__(self, root, commit):
        self.root = Path(root).resolve()
        self.commit = commit
        self.verify()
        self.files = set(self.git("ls-tree", "-r", "--name-only", "-z", commit).decode().split("\x00"))
        sys.path[:0] = [str(self.root / "scripts"), str(self.root / "tests/smoke")]
        self.smoke = importlib.import_module("run_smoke")
        self.oracle = importlib.import_module("stdlib_legacy_oracle")
        self.progress = importlib.import_module("xray_progress")
        self.sources = self.smoke.discover(self.root)
        self.modules = sorted(Path(source.path).parent.name for source in self.sources.values()
                              if source.group == "stdlib")
        need(len(self.modules) == len(set(self.modules)) == 29, self.modules)

    def git(self, *args):
        return subprocess.check_output(["git", "-C", self.root, *args])

    def verify(self):
        need(self.git("rev-parse", "HEAD").strip() == self.commit.encode() and
             self.git("status", "--porcelain=v1") == b"", "Expected exact clean manifest checkout")

    @lru_cache(maxsize=None)
    def blob(self, relative):
        relative = PurePosixPath(relative).as_posix()
        need(relative in self.files, f"Untracked protocol input: {relative}")
        return self.git("show", f"{self.commit}:{relative}")

    def optional_blob(self, relative):
        relative = PurePosixPath(relative).as_posix()
        return self.blob(relative) if relative in self.files else None

    def source_variants(self, path, target):
        original = self.blob(path)
        variants = {digest(original): "git-blob"}
        if target.startswith("windows-") and b"\r" not in original and b"\n" in original:
            variants[digest(original.replace(b"\n", b"\r\n"))] = "git-crlf-checkout"
        return variants

    def module_contract(self, module):
        import tomllib

        relative = f"tests/stdlib/contracts/{module}"
        contract = tomllib.loads(self.blob(f"{relative}/contract.toml").decode())
        return relative, contract

    def module_oracle(self, contract, raw):
        expected_path = contract["legacy_cases_manifest"]
        expected = {}
        for line in self.blob(expected_path).decode().splitlines():
            if not line.strip():
                continue
            row = json.loads(line)
            if row["classification"] != "required":
                continue
            case = row["case"]
            need(case not in expected, f"Duplicate required observation: {case}")
            expected[case] = self.oracle.canonical_observation(row)
        try:
            observed = {row["case"]: row for row in self.oracle.parse_observations(raw, expected_path)}
        except ValueError:
            return False
        return bool(expected and all(exact_json(observed.get(case), want) for case, want in expected.items()))


class HostEvidence:
    def __init__(self, checkout, receipt, target):
        self.checkout = checkout
        self.root = Path(receipt).resolve()
        self.target = target
        self.report = read(self.root / "receipt.json")
        self.exe = read(self.root / "build-identity.json")
        self.summary = read(self.root / "summary.json")
        self.identity = self.report["identity"]
        self.cli = self.exe["cli"]
        self.source_root = self.exe["source_root"]
        self.recorded_archive = self.exe["archive_root"]
        need(self.exe["schema"] == SCHEMA and self.summary["schema"] == SCHEMA and
             self.report["schema"] == SCHEMA, "Rerun measurement with the v2 receipt runner")
        need(self.identity == self.exe["identity"] == self.summary["identity"] and
             (self.identity["commit"], self.identity["dirty"], self.identity["target"],
              self.identity["buildProfile"]) == (checkout.commit, False, target, "Release") and
             {"vm", "aot"} <= set(self.identity["features"]), self.root)
        version = self.exe["version_command"]
        need(version["argv"] == [self.cli, "--version", "--json"], self.root)
        run = raw_stage(self.root, version, "identity.")
        need(successful(run) and not run[2] and json.loads(run[1]) == self.identity, self.root)
        for phase, records in (("initial", self.exe["initial_checkout"]),
                               ("final", self.summary["final_checkout"])):
            for operation, expected in (("head", checkout.commit.encode()), ("status", b"")):
                record = records[operation]
                arguments = ["rev-parse", "HEAD"] if operation == "head" else ["status", "--porcelain"]
                need(record["argv"] == ["git", "-C", self.source_root, *arguments], record)
                run = raw_stage(self.root, record, f"{phase}-{operation}.")
                need(successful(run) and not run[2] and
                     (run[1].rstrip(b"\r\n") if operation == "head" else run[1]) == expected, record)
        suffix = ".exe" if target.startswith("windows-") else ""
        need(self.relative_source(self.cli) == f"build/xray{suffix}", self.cli)
        need(self.exe["archived_cli"] == f"compiler/xray{suffix}", self.exe["archived_cli"])
        compiler = archived(self.root, self.exe["archived_cli"])
        self.verify_image(compiler, self.exe["cli_image"])

    def archive_path(self, original):
        return archived(self.root, child_of(original, self.recorded_archive, self.target))

    def relative_source(self, original):
        return child_of(original, self.source_root, self.target).as_posix()

    def verify_image(self, binary, proof):
        image = native_image(binary)
        need(image == proof and image["target"] == self.target, f"Archived executable differs: {binary}")

    def primary(self, module, source_relative=None):
        directory = self.root / module
        record = read(directory / "receipt.json")
        vm, build = record["vm"], record["build"]
        source = record["source"]
        if source_relative is None:
            allowed = {ALL29_SHA256: "sealed-combined-source"}
            combined = self.archive_path(source)
            need(combined == self.root / "all29/source.xr" and digest(combined.read_bytes()) == ALL29_SHA256, source)
        else:
            need(self.relative_source(source) == source_relative, source)
            allowed = self.checkout.source_variants(source_relative, self.target)
        need(record["source_sha256"] in allowed, directory)
        need(vm["argv"] == [self.cli, "run", source] and len(build["argv"]) == 6 and
             build["argv"][:5] == [self.cli, "build", "--native", source, "-o"], directory)
        native_path = build["argv"][5]
        executable = self.archive_path(native_path)
        suffix = ".exe" if self.target.startswith("windows-") else ""
        need(executable == directory / f"program{suffix}", executable)
        v_run = raw_stage(directory, vm, "vm.")
        b_run = raw_stage(directory, build, "build.")
        if not successful(b_run):
            need(not record["native_published"] and "native" not in record, directory)
            return (v_run, None), allowed[record["source_sha256"]]
        native = record.get("native")
        need(record["native_published"] is True and native is not None and
             native["argv"] == [native_path], directory)
        self.verify_image(executable, record["native_image"])
        return (v_run, raw_stage(directory, native, "native.")), allowed[record["source_sha256"]]

    def frozen_case(self, case, commands, verdict):
        args_blob = self.checkout.optional_blob(PurePosixPath(case).with_suffix(".args"))
        arguments = args_blob.decode().splitlines()[0].split() if args_blob and args_blob.splitlines() else []
        stdin = self.checkout.optional_blob(PurePosixPath(case).with_suffix(".stdin")) or b""
        expected = self.checkout.optional_blob(case + ".expected")
        allowed = self.checkout.source_variants(case, self.target)
        vm, builds = [], []
        for directory, record in commands:
            argv = record["argv"]
            if argv[:2] == [self.cli, "run"] and self.relative_source(argv[2]) == case:
                vm.append((directory, record))
            elif (len(argv) == 6 and argv[:3] == [self.cli, "build", "--native"] and
                  argv[4] == "-o" and self.relative_source(argv[3]) == case):
                builds.append((directory, record))
        if not vm or not builds:
            # A checked refusal or skip is legitimate evidence of no qualifying native run.
            need(not verdict.startswith("PASS") or verdict == "PASS (VM run + AOT rejection)",
                 f"No original VM/build pair for {case}")
            return None, False
        need(len(vm) == len(builds) == 1, f"Duplicate VM/build for {case}")
        vm_dir, vm_receipt = vm[0]
        build_dir, build_receipt = builds[0]
        need(vm_receipt["source_sha256"] == build_receipt["source_sha256"] and
             vm_receipt["source_sha256"] in allowed, case)
        need(vm_receipt["argv"][3:] == (["--", *arguments] if arguments else []) and
             vm_receipt["stdin_sha256"] == digest(stdin), case)
        v_run = raw_stage(vm_dir, vm_receipt)
        b_run = raw_stage(build_dir, build_receipt)
        if not successful(b_run):
            need(not verdict.startswith("PASS"), f"Frozen native build failed: {case}")
            return (v_run, None), False
        temporary = self.archive_path(build_receipt["argv"][5])
        need(temporary.parent.parent == self.root / "cache" and
             re.fullmatch(r"aot\.\d+\.\d+", temporary.name), temporary)
        artifact = temporary.with_name("aot")
        native = [(directory, record) for directory, record in commands
                  if "native_image" in record and self.archive_path(record["argv"][0]) == artifact]
        need(len(native) == 1, f"No actual original native process for {case}")
        native_dir, native_receipt = native[0]
        need(native_receipt["argv"][1:] == arguments and native_receipt["stdin_sha256"] == digest(stdin), case)
        # Keep portable stdin bytes with the archived commands, including zero-byte EOF.
        for directory in (vm_dir, native_dir):
            need(checked_stream(directory / "stdin", digest(stdin)) == stdin, case)
        self.verify_image(artifact, native_receipt["native_image"])
        n_run = raw_stage(native_dir, native_receipt)
        witness = v_run, n_run
        accepted = verdict.startswith("PASS") and paired(witness) and (expected is None or v_run[1] == expected)
        return witness, accepted

    def module(self, module):
        location = self.root / module
        record = read(location / "receipt.json")
        need(self.report["modules"][module] == record, location)
        relative, contract = self.checkout.module_contract(module)
        witness, source_kind = self.primary(module, f"{relative}/probes/current.xr")
        oracle = paired(witness) and not witness[0][2] and self.checkout.module_oracle(contract, witness[0][1])
        result = {f"{module}/primary": (witness, oracle)}
        manifest = self.checkout.blob(contract["diff_cases_manifest"]).decode()
        expected = [line.strip() for line in manifest.splitlines()
                    if line.strip() and not line.lstrip().startswith("#")]
        need(len(set(expected)) == len(expected), location)
        info = record["frozen_diff"]
        run = raw_stage(location, info, "frozen-diff.")
        need(run is not None, f"Frozen harness timed out: {location}")
        rows = CASE_REPORT.findall(run[1].decode())
        need(len(rows) == len(expected) and set(expected) == {case for case, _ in rows}, location)
        commands = [(path.parent, read(path)) for path in sorted((location / "frozen-commands").glob("*/receipt.json"))]
        for case, verdict in rows:
            witness, accepted = self.frozen_case(case, commands, verdict)
            result[f"{module}/{case}"] = (witness, accepted and successful(run))
        return result, source_kind

    def smoke(self):
        directory = self.root / "smoke"
        records = read(directory / "results.json")
        index = read(directory / "artifacts.json")
        stage = read(self.root / "smoke-receipt.json")
        smoke_run = raw_stage(self.root, stage, "smoke.")
        need(records["identity"] == self.identity and records["binary"] == self.cli, directory)
        smoke = self.checkout.smoke
        manifest = self.checkout.root / "tests/smoke/cases.json"
        cases = smoke.load_cases(manifest, self.checkout.root, self.checkout.sources)
        baseline = json.loads(self.checkout.blob("tests/smoke/original-baseline.json"))
        fixed_paths = {row["path"] for row in baseline["cases"]}
        actual = {row["id"]: row for row in records["cases"]}
        need(len(records["cases"]) == len(actual) == len(cases) == 120, directory)
        metrics = self.checkout.progress.fixed_metrics(baseline, cases, records["cases"])
        need(metrics == records["metrics"], directory)
        counts = {status: sum(row["status"] == status for row in actual.values())
                  for status in ("pass", "gap", "fail")}
        counts["not_run"] = sum(row["executed"] is not True for row in actual.values())
        need(counts == records["counts"], directory)
        observed, checked_passes = {}, 0
        for case in cases:
            row = actual[case["id"]]
            logs = self.archive_path(row["log_directory"])
            need(logs.parent.parent == directory and logs.parent.name.startswith("run-"), logs)
            commands = {command["stage"]: command for command in row["commands"]}
            need(len(commands) == len(row["commands"]), case["id"])
            raw = {name: raw_stage(logs, cmd, f"{name}.", "exit_code")
                   for name, cmd in commands.items()}
            if row["status"] != "pass":
                continue
            required = ["build", "run"] if case["mode"] == "build-run" else ["run"]
            need(row["executed"] is True and all(successful(run) for run in raw.values()) and
                 all(name in raw for name in required), case["id"])
            main = commands["run"]["argv"]
            if "build" in required:
                built = commands["build"]["argv"]
                need(len(built) == 5 and built[:2] == [self.cli, "build"] and built[3] == "-o" and
                     main == [built[4]], case["id"])
                original = self.archive_path(main[0])
                need(original.parent.parent == directory and original.parent.name.startswith("case-"), original)
                proof = index["images"][main[0]]
                image = archived(self.root, proof["file"])
                need(image.parent == directory / "artifacts", image)
                self.verify_image(image, proof["image"])
                source = built[2]
            else:
                need(len(main) == 3 and main[:2] == [self.cli, "run"], case["id"])
                source = main[2]
            spec = self.checkout.sources[case["path"]]
            if spec.text is not None:
                temporary = self.archive_path(source)
                need(temporary.parent.parent == directory and temporary.parent.name.startswith("case-"), temporary)
                artifact = archived(self.root, index["inputs"][source])
                need(artifact.parent == directory / "artifacts", artifact)
                need(artifact.read_bytes() == spec.text.encode("utf-8"), case["id"])
            else:
                need(self.relative_source(source) == spec.path, case["id"])
            expected = (smoke.expected_traces(case, self.checkout.root) or
                        smoke.expected_channels(case, self.checkout.root) or
                        self.checkout.blob(case["stdout"]))
            run = raw["run"]
            process = smoke.proc.ProcResult(tuple(main), *run, False)
            need(smoke.classify(case, process, "", expected, "run")[0] == "pass", case["id"])
            for suite_name in ("suite-native", "crypto-suite-native"):
                if suite_name in commands:
                    driver = commands[suite_name]["argv"][0]
                    proof = index["images"][driver]
                    image = archived(self.root, proof["file"])
                    need(image.parent == directory / "artifacts", image)
                    self.verify_image(image, proof["image"])
            observed[(case["path"], case["mode"])] = run
            checked_passes += 1
        checked_fixed_pairs = sum((path, "run") in observed and (path, "build-run") in observed and
                                  observed[path, "run"] == observed[path, "build-run"] for path in fixed_paths)
        complete = (successful(smoke_run) and records["gate"] == "pass" and not counts["not_run"] and
                    not counts["fail"] and metrics["original_pass"] == 60 and
                    checked_fixed_pairs == len(fixed_paths))
        return {"complete": complete, "metrics": metrics, "counts": counts, "raw_pass_rows": checked_passes,
                "raw_fixed_pairs": checked_fixed_pairs, "fixed_paths": len(fixed_paths)}


def observe(checkout, receipt, target):
    evidence = HostEvidence(checkout, receipt, target)
    need(evidence.summary["modules_measured"] == checkout.modules and
         set(evidence.report["modules"]) == set(checkout.modules), "Different 29-module inventory")
    cases, inputs = {}, {}
    for module in checkout.modules:
        result, source = evidence.module(module)
        cases.update(result)
        inputs[module] = source
    combined, _ = evidence.primary("all29")
    expected = (0, b"42\n", b"")
    cases["all29"] = (combined, combined == (expected, expected))
    return cases, inputs, evidence.smoke()


def compare(windows, mac):
    need(set(windows) == set(mac), "Different case inventories")
    result = {key: [] for key in ("four_way_equal", "absent_both", "absent_windows", "absent_macos",
                                 "raw_mismatch", "oracle_or_exit_failure")}
    for name in sorted(windows):
        (w, w_oracle), (m, m_oracle) = windows[name], mac[name]
        w_live, m_live = w is not None and None not in w, m is not None and None not in m
        if (w_live and w[0] != w[1]) or (m_live and m[0] != m[1]):
            key = "raw_mismatch"
        elif w_live and m_live:
            if w[0] != m[0]:
                key = "raw_mismatch"
            elif w_oracle and m_oracle and successful(w[0]):
                key = "four_way_equal"
            else:
                key = "oracle_or_exit_failure"
        elif not w_live and not m_live:
            key = "absent_both"
        else:
            key = "absent_macos" if w_live else "absent_windows"
        result[key].append(name)
    return result


def host_status(cases, smoke, modules):
    accepted = {case for case, (witness, oracle) in cases.items() if oracle and paired(witness)}
    suites = [module for module in modules if all(name in accepted for name in cases
                                                   if name.startswith(module + "/"))]
    unproven = sorted(cases.keys() - accepted)
    return {"complete": smoke["complete"] and not unproven, "full_pass": suites,
            "unproven": unproven, "smoke": smoke}
