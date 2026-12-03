"""Verify a full JSON-role artifact alone, or compare real Windows and macOS artifacts offline."""
import argparse
from collections import Counter
import json
from pathlib import Path, PurePosixPath, PureWindowsPath
import re
import subprocess

from json_role_evidence import (
    classify_role, read_json, registered_drivers, require, role_names, source_paths, stream_identity, write_json,
)
from native_image import native_image


class Audit:
    def __init__(self, artifact, commit, repository):
        self.artifact = artifact
        self.commit = commit
        self.repository = repository
        self.receipt = read_json(artifact / "receipt.json")
        self.identity = self.receipt["identity"]
        self.target = self.identity["target"]
        require(self.target in ("windows-x86_64", "macos-arm64", "macos-x86_64"), "Unexpected target")
        self.windows = self.target == "windows-x86_64"
        host_path = PureWindowsPath if self.windows else PurePosixPath
        self.product = host_path(self.receipt["product"])
        self.output = host_path(self.receipt["output"])
        self.suffix = ".exe" if self.windows else ""
        self.binary = self.product / "build" / ("xray" + self.suffix)

    def original_path(self, folder):
        return self.output / folder.relative_to(self.artifact).as_posix()

    def stage(self, folder, name, command):
        record = read_json(folder / f"{name}.json")
        where = f"{folder} [{name}]"
        require(record["argv"] == list(map(str, command)), f"Incorrect command in {where}")
        require(record["cwd"] == str(self.original_path(folder)), f"Incorrect cwd in {where}")
        require(type(record["exit"]) is int and type(record["timeout"]) is bool, f"Invalid process status in {where}")
        result = {"exit": record["exit"], "timeout": record["timeout"]}
        for stream, key in (("stdout", "out"), ("stderr", "err")):
            raw = (folder / f"{name}.{stream}").read_bytes()
            require(record[stream] == stream_identity(raw), f"Changed {stream} in {where}")
            result[key] = raw
        return result

    def successful(self, folder, name, command):
        result = self.stage(folder, name, command)
        require(result["exit"] == 0 and not result["timeout"] and not result["err"], f"{name} failed")
        return result["out"]

    def check_identity(self):
        require(self.receipt["schema"] == 1, "Unexpected receipt schema")
        identity = self.successful(self.artifact, "identity", [self.binary, "--version", "--json"])
        require(json.loads(identity) == self.identity and self.identity["dirty"] is False, "Invalid CLI identity")
        require(self.identity["commit"] == self.commit and self.identity["buildProfile"] == "Release", "Unexpected build")
        for label in ("initial", "final"):
            command = ["git", "-C", self.product]
            head = self.successful(self.artifact, label + "-head", [*command, "rev-parse", "HEAD"])
            require(head.decode().strip() == self.commit, "Unexpected HEAD")
            status = self.successful(self.artifact, label + "-status", [*command, "status", "--porcelain"])
            require(not status, "Dirty checkout")
        registration = self.successful(self.artifact, "registration", [
            "ctest", "--test-dir", self.product / "build", "-R", "^test_lir_test_role_startup$", "--show-only=json-v1",
        ])
        self.drivers = registered_drivers(json.loads(registration), type(self.product))
        require(self.drivers.source_root == self.product, "Incorrect CTest checkout")
        for driver, name in ((self.drivers.vm_driver, "lir_vm_run"), (self.drivers.driver, "lir_c_run")):
            require(driver.is_relative_to(self.product / "build") and driver.name == name + self.suffix, "Incorrect driver")

    def image(self, folder):
        path = folder / ("program" + self.suffix)
        image = native_image(path)
        require(image == read_json(folder / "image.json") and image["target"] == self.target,
                f"Invalid retained executable {path}")
        return self.stage(folder, "native", [self.original_path(folder) / path.name])

    def unpublished(self, folder):
        for name in ("program" + self.suffix, "image.json", "native.json", "native.stdout", "native.stderr"):
            require(not (folder / name).exists(), f"Rejected build has a published native result in {folder}")

    def bare(self, source, folder):
        vm = self.stage(folder, "vm", [self.binary, "run", source])
        image = self.original_path(folder) / ("program" + self.suffix)
        build = self.stage(folder, "build", [self.binary, "build", "--native", source, "-o", image])
        if build["timeout"] or vm["timeout"]:
            return {"outcome": "timeout"}
        if build["exit"] != 0:
            self.unpublished(folder)
            if build == vm and vm["exit"] == 1 and not vm["out"] and vm["err"]:
                diagnostic = re.fullmatch(rb"(.+):([0-9]+:[0-9]+): ([^\r\n]+)\r?\n", vm["err"])
                if diagnostic:
                    location = type(self.product)(diagnostic[1].decode("utf-8"))
                    if location.is_relative_to(self.product):
                        return {"outcome": "same_reject", "diagnostic": [location.relative_to(self.product).as_posix(),
                                diagnostic[2].decode("ascii"), diagnostic[3].decode("utf-8")]}
                return {"outcome": "unclassified_diagnostic"}
            return {"outcome": "divergence"}
        native = self.image(folder)
        if native["timeout"]:
            return {"outcome": "timeout"}
        if vm != native:
            return {"outcome": "divergence"}
        outcome = "paired_pass" if vm["exit"] == 0 else "paired_runtime_failure"
        return {"outcome": outcome, "streams": (vm["out"], vm["err"])}

    def compile_template(self):
        folder = self.artifact / "selection/chosen_test"
        cwd = self.original_path(folder)
        command = read_json(folder / "compile.json")["argv"]
        require(command[0] == str(self.drivers.compiler), "Incorrect registered compiler")
        require(command.count(str(cwd / "program.c")) == 1, "Missing generated C in compile")
        image = str(cwd / ("program" + self.suffix))
        if self.windows:
            require("/Fe:" + image in command and "/link" in command, "Incorrect Windows linker output")
            require(self.drivers.kind == "msvc", "Unexpected Windows driver")
        else:
            require(any(command[i:i + 2] == ["-o", image] for i in range(len(command) - 1)), "Incorrect native output")
            require(self.drivers.kind == "gnu", "Unexpected macOS driver")
        require(any("xray_native_runtime" in arg for arg in self.drivers.library), "No registered runtime archive")
        for library in self.drivers.library:
            require(any(library in arg for arg in command), f"Missing registered library {library}")
        self.template = [arg.replace(str(cwd), "{ROLE_CWD}") for arg in command]

    def role(self, source, name, folder):
        cwd = self.original_path(folder)
        options = ["--stdlib", self.product / "stdlib", "--test", name]
        stages = {"vm": self.stage(folder, "vm", [self.drivers.vm_driver, source, *options]),
                  "emit": self.stage(folder, "emit", [self.drivers.driver, source, cwd / "program.c", *options])}
        if stages["emit"]["exit"] == 0 and not stages["emit"]["timeout"]:
            generated = (folder / "program.c").read_bytes()
            require(generated and stream_identity(generated) == read_json(folder / "generated.json"), "Invalid generated C")
            command = [arg.replace("{ROLE_CWD}", str(cwd)) for arg in self.template]
            stages["compile"] = self.stage(folder, "compile", command)
            if stages["compile"]["exit"] == 0 and not stages["compile"]["timeout"]:
                stages["native"] = self.image(folder)
            else:
                self.unpublished(folder)
        else:
            self.unpublished(folder)
            for filename in ("program.c", "generated.json", "compile.json", "compile.stdout", "compile.stderr"):
                require(not (folder / filename).exists(), f"Rejected emission has {filename} in {folder}")
        return stages

    def controls(self):
        folder = self.artifact / "selection"
        source = self.product / "tests/lir/programs/test-role-startup.xr"
        ordinary = self.bare(source, folder / "ordinary")
        require(ordinary == {"outcome": "paired_pass", "streams": (b"41\n", b"")}, "Incorrect ordinary control")
        success = self.role(source, "chosen_test", folder / "chosen_test")
        require(success["vm"] == success["native"] == {"exit": 0, "timeout": False, "out": b"41\n42\n", "err": b""},
                "Incorrect selected success control")
        failure = self.role(source, "failing_test", folder / "failing_test")
        result = failure["vm"]
        require(result == failure["native"] and result["exit"] == 1 and not result["timeout"], "Incorrect failing control")
        require(result["out"] == b"41\n43\n" and b"[Uncaught Panic] E0445: selected test failure\n" in result["err"],
                "Incorrect selected failure output")
        missing = self.role(source, "missing_test", folder / "missing_test")
        for result in missing.values():
            require(result["exit"] == 1 and not result["timeout"] and not result["out"] and
                    result["err"].splitlines() == [b"no matching root-module @test declaration"], "Missing role accepted")

    def run(self):
        self.check_identity()
        self.compile_template()
        self.controls()
        paths = source_paths(self.artifact / "sources")
        require(set(self.receipt["files"]) == set(paths), "Receipt source list differs from archived inventory")
        expected_folders = {f"{n:02d}" for n in range(len(paths))}
        require({p.name for p in (self.artifact / "cases").iterdir()} == expected_folders, "Case directory mismatch")
        counts = Counter()
        bare_results = {}
        role_results = {}
        for index, relative in enumerate(paths):
            file_row = self.receipt["files"][relative]
            folder = self.artifact / "cases" / f"{index:02d}"
            blob = self.successful(folder, "git-source", ["git", "-C", self.product, "show", "HEAD:" + relative])
            require(blob == (self.artifact / "sources" / relative).read_bytes(), f"Incorrect archived source {relative}")
            if self.repository:
                original = subprocess.check_output(["git", "-C", self.repository, "show", f"{self.commit}:{relative}"])
                require(original == blob, f"Source differs from the pinned Git tree: {relative}")
            require(file_row["git"] == stream_identity(blob), f"Incorrect Git bytes for {relative}")
            require(file_row["checkout"] in (stream_identity(blob), stream_identity(blob.replace(b"\n", b"\r\n"))),
                    f"Unexpected checkout bytes for {relative}")
            names = role_names(blob)
            require(set(names) == set(file_row["roles"]), f"Incomplete role names for {relative}")
            role_folder = folder / "roles"
            actual_names = {p.name for p in role_folder.iterdir()} if role_folder.exists() else set()
            require(actual_names == set(names), f"Incomplete role folders for {relative}")
            bare_results[relative] = self.bare(self.product / relative, folder / "bare")
            for name in names:
                stages = self.role(self.product / relative, name, role_folder / name)
                row = classify_role(stages, self.product)
                require(row == file_row["roles"][name], f"Incorrect reported result for {relative}/{name}")
                counts[row["outcome"]] += 1
                verified = dict(row)
                if row["outcome"] == "paired_pass":
                    verified["streams"] = (stages["vm"]["out"], stages["vm"]["err"])
                role_results[(relative, name)] = verified
        require(len(role_results) == 194 and len({key[0] for key in role_results}) == 26, "Invalid role denominator")
        require(dict(counts) == self.receipt["outcomes"], "Incorrect reported totals")
        return role_results, bare_results


def compare(first, second):
    require(first.keys() == second.keys(), "Different test inventories across hosts")
    counts = Counter()
    for key, result in first.items():
        require(result == second[key], f"Cross-host outcome, diagnostic or raw output differs: {key}")
        require(result["outcome"] in ("paired_pass", "same_reject"), f"Unresolved outcome: {key}: {result['outcome']}")
        counts[result["outcome"]] += 1
    return dict(counts)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("first", type=Path)
    parser.add_argument("second", type=Path, nargs="?")
    parser.add_argument("--sha", required=True)
    parser.add_argument("--repo", type=Path, help="Optional offline Git object database to verify pinned source blobs")
    parser.add_argument("--report", type=Path)
    options = parser.parse_args()
    require(re.fullmatch("[a-f0-9]{40}", options.sha), "Expected an exact product commit")
    first = Audit(options.first.resolve(), options.sha, options.repo)
    roles, bare = first.run()
    summary = {"commit": options.sha, "targets": [first.target], "roles": dict(Counter(r["outcome"] for r in roles.values())),
               "bare": dict(Counter(r["outcome"] for r in bare.values()))}
    if options.second:
        second = Audit(options.second.resolve(), options.sha, options.repo)
        require(first.windows != second.windows, "Expected one Windows host and one macOS host")
        other_roles, other_bare = second.run()
        for relative, source in first.receipt["files"].items():
            require(source["git"] == second.receipt["files"][relative]["git"], f"Different source across hosts: {relative}")
        summary["roles"] = compare(roles, other_roles)
        summary["bare"] = compare(bare, other_bare)
        summary["targets"].append(second.target)
    counts_per_file = {relative: Counter() for relative in bare}
    passes = []
    for (relative, name), observation in roles.items():
        counts_per_file[relative][observation["outcome"]] += 1
        if observation["outcome"] == "paired_pass":
            stdout, stderr = observation["streams"]
            passes.append({"source": relative, "role": name, "stdout": stream_identity(stdout),
                           "stderr": stream_identity(stderr)})
    summary["per_source"] = {relative: dict(counts) for relative, counts in counts_per_file.items()}
    summary["successful_roles"] = passes
    if options.report:
        write_json(options.report, summary)
    print(json.dumps(summary, indent=2))


if __name__ == "__main__":
    main()
