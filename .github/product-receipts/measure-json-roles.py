"""Collect the 42 frozen JSON entries and their selected tests on a clean product build."""
from collections import Counter
import json
import os
from pathlib import Path
import sys

from json_role_evidence import (
    classify_role, registered_drivers, require, role_names, source_paths, stream_identity, write_json,
)
from native_image import native_image


class Collector:
    def __init__(self, product, output, commit):
        self.product = product
        self.output = output
        self.commit = commit
        self.env = {key: value for key, value in os.environ.items() if not key.startswith("XRAY_")}
        self.env["NO_COLOR"] = "1"
        self.env["PYTHONDONTWRITEBYTECODE"] = "1"
        self.suffix = ".exe" if os.name == "nt" else ""
        self.binary = product / "build" / ("xray" + self.suffix)
        sys.path[:0] = [str(product / "tests/lib"), str(product / "tests/lir")]
        from xraytest import proc
        from test_lir_pipeline_eval import compile_command
        self.run_process = proc.run
        self.compile_command = compile_command

    def record(self, folder, name, command):
        argv = list(map(str, command))
        execution = self.run_process(argv, cwd=folder, env=self.env, timeout=30)
        record = {"argv": argv, "cwd": str(folder), "exit": execution.returncode, "timeout": execution.timed_out}
        for stream in ("stdout", "stderr"):
            raw = getattr(execution, stream)
            (folder / f"{name}.{stream}").write_bytes(raw)
            record[stream] = stream_identity(raw)
        write_json(folder / f"{name}.json", record)
        return {"exit": execution.returncode, "timeout": execution.timed_out,
                "out": execution.stdout, "err": execution.stderr}

    def successful(self, folder, name, command):
        result = self.record(folder, name, command)
        require(result["exit"] == 0 and not result["timeout"] and not result["err"], f"{name} failed in {folder}")
        return result["out"]

    def check_clean(self, label):
        head = self.successful(self.output, label + "-head", ["git", "-C", self.product, "rev-parse", "HEAD"])
        status = self.successful(self.output, label + "-status", ["git", "-C", self.product, "status", "--porcelain"])
        require(head.decode().strip() == self.commit and not status, "Product checkout is dirty or at another commit")

    def prepare(self):
        self.check_clean("initial")
        identity = self.successful(self.output, "identity", [self.binary, "--version", "--json"])
        self.identity = json.loads(identity)
        require(self.identity["commit"] == self.commit and self.identity["dirty"] is False, "Unexpected CLI identity")
        require(self.identity["buildProfile"] == "Release", "Expected a Release CLI")
        registration = self.successful(self.output, "registration", [
            "ctest", "--test-dir", self.product / "build", "-R", "^test_lir_test_role_startup$", "--show-only=json-v1",
        ])
        self.drivers = registered_drivers(json.loads(registration))
        require(self.drivers.source_root == self.product, "CTest is registered for another checkout")

    def source(self, relative, folder):
        blob = self.successful(folder, "git-source", ["git", "-C", self.product, "show", f"HEAD:{relative}"])
        checkout = (self.product / relative).read_bytes()
        require(checkout in (blob, blob.replace(b"\n", b"\r\n")), f"Unexpected checkout bytes for {relative}")
        archived = self.output / "sources" / relative
        archived.parent.mkdir(parents=True, exist_ok=True)
        archived.write_bytes(blob)
        return blob, stream_identity(checkout)

    def execute_image(self, folder, image):
        identity = native_image(image)
        require(identity["target"] == self.identity["target"], f"Incorrect native target in {image}")
        write_json(folder / "image.json", identity)
        return self.record(folder, "native", [image])

    def bare(self, source, folder):
        folder.mkdir()
        image = folder / ("program" + self.suffix)
        vm = self.record(folder, "vm", [self.binary, "run", source])
        build = self.record(folder, "build", [self.binary, "build", "--native", source, "-o", image])
        if build["exit"] == 0 and not build["timeout"]:
            native = self.execute_image(folder, image)
            return {"vm": vm["exit"], "build": build["exit"], "native": native["exit"]}
        require(not image.exists(), f"Rejected build published {image}")
        return {"vm": vm["exit"], "build": build["exit"]}

    def selected(self, source, name, folder):
        folder.mkdir(parents=True)
        options = ["--stdlib", self.product / "stdlib", "--test", name]
        generated = folder / "program.c"
        image = folder / ("program" + self.suffix)
        stages = {"vm": self.record(folder, "vm", [self.drivers.vm_driver, source, *options]),
                  "emit": self.record(folder, "emit", [self.drivers.driver, source, generated, *options])}
        if stages["emit"]["exit"] == 0 and not stages["emit"]["timeout"]:
            write_json(folder / "generated.json", stream_identity(generated.read_bytes()))
            command = self.compile_command(self.drivers, generated, image)
            stages["compile"] = self.record(folder, "compile", command)
            if stages["compile"]["exit"] == 0 and not stages["compile"]["timeout"]:
                stages["native"] = self.execute_image(folder, image)
        return classify_role(stages, self.product)

    def controls(self):
        folder = self.output / "selection"
        folder.mkdir()
        source = self.product / "tests/lir/programs/test-role-startup.xr"
        self.bare(source, folder / "ordinary")
        for name, expected in (("chosen_test", "paired_pass"), ("failing_test", "paired_runtime_failure"),
                               ("missing_test", "selection_error")):
            result = self.selected(source, name, folder / name)
            # A missing name is a selector error, outside the corpus diagnostic taxonomy.
            require(result["outcome"] == expected, f"Incorrect selector control: {name}")
        for name, expected in (("ordinary", b"41\n"), ("chosen_test", b"41\n42\n"), ("failing_test", b"41\n43\n")):
            for stage in ("vm", "native"):
                require((folder / name / f"{stage}.stdout").read_bytes() == expected, f"Incorrect control: {name}")
        for stage in ("vm", "emit"):
            detail = (folder / "missing_test" / f"{stage}.stderr").read_bytes()
            require(detail.splitlines() == [b"no matching root-module @test declaration"], "Missing role was accepted")

    def collect(self):
        self.prepare()
        self.controls()
        counts = Counter()
        files = {}
        for index, relative in enumerate(source_paths(self.product)):
            folder = self.output / "cases" / f"{index:02d}"
            folder.mkdir(parents=True)
            blob, checkout = self.source(relative, folder)
            source = self.product / relative
            self.bare(source, folder / "bare")
            roles = {}
            for name in role_names(blob):
                result = self.selected(source, name, folder / "roles" / name)
                roles[name] = result
                counts[result["outcome"]] += 1
            require(stream_identity(source.read_bytes()) == checkout, f"Source changed during execution: {relative}")
            files[relative] = {"checkout": checkout, "git": stream_identity(blob), "roles": roles}
            print(relative, len(roles), flush=True)
        require(sum(counts.values()) == 194, "Expected 194 frozen @test roles")
        require(sum(bool(row["roles"]) for row in files.values()) == 26, "Expected 26 files with test roles")
        self.check_clean("final")
        write_json(self.output / "receipt.json", {"schema": 1, "identity": self.identity,
                   "product": str(self.product), "output": str(self.output), "files": files, "outcomes": dict(counts)})
        print(dict(counts), flush=True)


def main():
    product, output = (Path(arg).resolve() for arg in sys.argv[1:3])
    require(not output.is_relative_to(product), "Evidence must be outside the product checkout")
    output.mkdir(parents=True, exist_ok=False)
    Collector(product, output, sys.argv[3]).collect()


if __name__ == "__main__":
    main()
