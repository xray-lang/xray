"""Run the String gate as CI does and report its rows without failing the job.

argv: mode (gate | shard N | merge) and the remaining script arguments are fixed here.
Writes probe-result.json with the gate status and every row.
"""
import json
import pathlib
import re
import subprocess
import sys

mode = sys.argv[1]
common = ["--samples", "2", "--string-code-offsets", "16"]
if mode == "merge":
    receipts = sorted(str(path) for path in pathlib.Path("receipts").rglob("string-gate-shard.json"))
    command = [sys.executable, "scripts/new_path_baseline.py", "--root", ".", "--work", "gate-out", *common,
               "--merge-string-gate-shards", *receipts]
    result = pathlib.Path("gate-out/string-gate.json")
else:
    cache = pathlib.Path("build/CMakeCache.txt").read_text(encoding="utf-8")
    cc = re.search(r"^CMAKE_C_COMPILER:FILEPATH=(.+)$", cache, re.M)[1].strip()
    command = [sys.executable, "scripts/new_path_baseline.py", "--root", ".", "--build", "build", "--work", "gate-out",
               "--cc", cc, *common, "--gate-string"]
    if mode == "shard":
        command += ["--string-gate-shard", sys.argv[2]]
    result = pathlib.Path("gate-out/baseline.json")
done = subprocess.run(command)
report = {"mode": mode, "exit": done.returncode}
if mode != "shard" and result.is_file():
    gate = json.loads(result.read_text(encoding="utf-8"))["string_gate"]
    report["status"] = gate["status"]
    report["rows"] = [{key: row[key] for key in ("count", "engine", "reference", "ratio", "status")} for row in gate["rows"]]
    for row in report["rows"]:
        print(row["count"], row["engine"], row["ratio"], row["status"])
pathlib.Path("gate-out").mkdir(exist_ok=True)
pathlib.Path("gate-out/probe-result.json").write_text(json.dumps(report, indent=1) + "\n", encoding="utf-8")
print("gate exit", done.returncode, report.get("status"))
