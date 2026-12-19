"""Qualify the full instrumented matrix on the current CI runner."""
from collections import Counter
import json
import os
from pathlib import Path
import sys

import run


def verify(records, host):
    expected = {cell.key for cell in run.cells()}
    if len(records) != 490 or {r["key"] for r in records} != expected:
        raise ValueError("Matrix coordinates are missing or duplicated")
    if host not in ("linux", "darwin", "win32"):
        raise ValueError(f"Unexpected matrix host {host}")
    # Windows supplies the product, refund, ASan, UBSan and paranoid evidence
    # independently. Its rows cannot satisfy the full LeakSanitizer gate.
    missing = ["LSan"] if host == "win32" else []
    checks = set(run.CHECKS).difference(missing)
    state = "INCOMPLETE" if missing else "PASS"
    for r in records:
        if (r["state"] != state or r["missing"] != missing or r["products"] != "MATCH" or
                not r.get("billingObserved") or set(r.get("checks", [])) != checks):
            raise ValueError(f"Failed product, refund or instrumentation for {r['key']}: {r['state']} {r['missing']}")


def main():
    temp = Path(os.environ["RUNNER_TEMP"])
    work = temp / "matrix-results"
    records = run.collect(["--build", str(temp / "matrix-build"), "--work", str(work), "--jobs", "2"])
    config = json.loads((work / "configuration.json").read_text(encoding="utf-8"))
    cli = config["cli"]
    with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as output:
        print("### Failure matrix", cli["commit"], cli["target"], file=output)
        print("Products", dict(Counter(r["products"] for r in records)), file=output)
        print("Complete evidence", dict(Counter(r["state"] for r in records)), file=output)
        print("Missing", dict(Counter(m for r in records for m in r["missing"])), file=output)
    if cli["commit"] != os.environ["GITHUB_SHA"] or cli["dirty"] or cli["buildProfile"] != "Debug":
        raise ValueError("The matrix requires the clean Debug build of this exact revision")
    verify(records, sys.platform)


if __name__ == "__main__":
    main()
