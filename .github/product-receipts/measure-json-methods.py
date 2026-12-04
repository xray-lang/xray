"""Measure one source-level call to each declared JSON method on a clean host."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys

from native_image import native_image
from json_role_evidence import require, stream_identity, write_json


def examples():
    scalar = "var root: JSON.Value = 7\n"
    path = scalar + 'var p: JSON.Path = ["key"]\n'
    profile = "struct Profile { id: i64 }\n"
    cases = {
        "parse": 'print(try! JSON.parse<f64>("1.25"))',
        "parseValue": 'print(JSON.parseValue("7"))',
        "parseObject": 'print(JSON.parseObject("{}"))',
        "parseWithRest": profile + 'var result = JSON.parseWithRest<Profile>("{}")\nprint(result.value.id)',
        "decode": scalar + "print(JSON.decode<i64>(root))",
        "decodeObject": "var obj: JSON.Object = Map<string, JSON.Value>()\nprint(JSON.decodeObject<i64>(obj))",
        "stringify": "print(JSON.stringify(7))",
        "value": "print(JSON.value(7))",
        "isValid": 'print(JSON.isValid("1e309"))\nprint(JSON.isValid("[1,]"))',
        "get": path + "print(JSON.get<i64>(root,p))",
        "require": path + "print(try! JSON.require<i64>(root,p))",
        "containsPath": path + "print(JSON.containsPath(root,p))",
        "set": path + "JSON.set(root,p,7)\nprint(root)",
        "remove": path + "print(JSON.remove(root,p))",
        "merge": profile + "fn combine(p: JSON.WithRest<Profile>) -> JSON.Object { return JSON.merge(p) }\n"
                 + 'var p = JSON.parseWithRest<Profile>("{}")\nprint(combine(p))',
    }
    predicates = ("kindOf", "isNull", "isBool", "isInt", "isFloat", "isString", "isArray", "isObject",
                  "asObject", "asArray")
    for method in predicates:
        cases[method] = scalar + f"print(JSON.{method}(root))"
    return cases


def main():
    product, output = (Path(arg).resolve() for arg in sys.argv[1:3])
    commit = sys.argv[3]
    require(not output.is_relative_to(product), "Evidence must live outside the product tree")
    output.mkdir(parents=True, exist_ok=False)
    sys.path.insert(0, str(product / "tests/lib"))
    from xraytest import proc

    suffix = ".exe" if os.name == "nt" else ""
    binary = product / "build" / ("xray" + suffix)
    environment = {key: value for key, value in os.environ.items() if not key.startswith("XRAY_")}
    environment["NO_COLOR"] = "1"

    def record(folder, stage, command):
        argv = list(map(str, command))
        result = proc.run(argv, cwd=folder, env=environment, timeout=30)
        summary = {"cwd": str(folder), "argv": argv, "exit": result.returncode, "timeout": result.timed_out}
        for stream in ("stdout", "stderr"):
            raw = getattr(result, stream)
            (folder / f"{stage}.{stream}").write_bytes(raw)
            summary[stream] = stream_identity(raw)
        write_json(folder / f"{stage}.json", summary)
        return result

    def check_tree():
        require(subprocess.check_output(["git", "-C", product, "rev-parse", "HEAD"]).decode().strip() == commit,
                "Wrong source revision")
        require(not subprocess.check_output(["git", "-C", product, "status", "--porcelain"]), "Dirty checkout")

    check_tree()
    version = record(output, "identity", [binary, "--version", "--json"])
    require(version.ok and not version.stderr, "Could not identify the compiler")
    identity = json.loads(version.stdout)
    require(identity["dirty"] is False and identity["commit"] == commit, "Wrong compiler")
    source_path = "stdlib/types/json.xr"
    declaration = subprocess.check_output(["git", "-C", product, "show", f"{commit}:{source_path}"])
    names = re.findall(rb"(?m)^\s*static (\w+)\b", declaration)
    methods = [name.decode() for name in names]
    cases = examples()
    require(len(methods) == len(set(methods)) and set(methods) == set(cases), "Review the public JSON inventory")
    result = {"identity": identity, "declarations_sha256": stream_identity(declaration)["sha256"], "methods": {}}
    for method in methods:
        folder = output / method
        folder.mkdir()
        source = folder / "example.xr"
        source.write_bytes((cases[method] + "\n").encode())
        image = folder / ("native" + suffix)
        vm = record(folder, "vm", [binary, "run", source])
        build = record(folder, "build", [binary, "build", "--native", source, "-o", image])
        row = {"source": stream_identity(source.read_bytes()), "vm": vm.returncode, "build": build.returncode}
        if vm.timed_out or build.timed_out:
            row["outcome"] = "timeout"
        elif build.ok:
            proof = native_image(image)
            require(proof["target"] == identity["target"], "Native image target differs from the compiler")
            row["image"] = proof
            native = record(folder, "native-run", [image])
            row["native"] = native.returncode
            if native.timed_out:
                row["outcome"] = "timeout"
            elif (vm.returncode, vm.stdout, vm.stderr) != (native.returncode, native.stdout, native.stderr):
                row["outcome"] = "divergence"
            elif not native.ok or native.stderr:
                row["outcome"] = "paired_runtime_failure"
            else:
                row["outcome"] = "paired_execution"
        elif (vm.returncode == build.returncode == 1 and vm.stderr == build.stderr and vm.stderr
              and not vm.stdout and not build.stdout and not image.exists()):
            row["outcome"] = "same_reject"
        else:
            row["outcome"] = "divergence"
        result["methods"][method] = row
        write_json(output / "receipt.json", result)
    controls = {"isValid": b"true\nfalse\n", "value": b"7\n"}
    for method, expected in controls.items():
        require(result["methods"][method]["outcome"] == "paired_execution", f"Expected execution for {method}")
        require((output / method / "vm.stdout").read_bytes() == expected, f"Wrong public result for {method}")
    check_tree()


if __name__ == "__main__":
    main()
