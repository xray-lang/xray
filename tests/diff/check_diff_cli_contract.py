#!/usr/bin/env python3
"""Contract check: the differential runner drives the CLI a user actually has.

The runner builds the native side with `xray build --native` and runs the VM side
with `xray run`. If either invocation names an option the product no longer
accepts, every case is refused for a reason that has nothing to do with the
backends -- and because a refusal is not a divergence, the full lane still exits
green. That is how the whole corpus went unmeasured while the CLI changed under
it.

This check is deliberately small (three programs, one runner, a few seconds) and
end to end: it runs the real runner against the real binary over cases that must
be comparable. A refusal here is a hard failure, and the console names the
command that was refused.

Usage: check_diff_cli_contract.py <xray-binary>
"""

from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path
from unittest.mock import patch

import run_backend_diff as diff

SCRIPT_DIR = Path(__file__).resolve().parent

# Exercise normal output, control flow and a real process-ending fault.
CASES = {
    "contract/zero.xr": '// death: E0420\nprint("before")\nvar z = 0\nprint(1 / z)\n',
    "contract/hello.xr": 'print("hello")\n',
    "contract/arith.xr": (
        "fn sum(n: i64) -> i64 {\n"
        "    var total = 0\n"
        "    for (i in 0..n) { total = total + i }\n"
        "    return total\n"
        "}\n"
        "print(sum(5))\n"
    ),
}


def check_death_contract(root: Path, xray: Path) -> None:
    """A missing case, incomplete oracle or matching backend bug must fail."""
    case = root / "contract/zero.xr"
    path = case.with_suffix(".xr.death.json")
    expected = {"exit": 1, "stdout": "before\n", "stderr": "[Uncaught Panic] E0420: division by zero\n"}
    config = diff.RunnerConfig(xray, ["vm", "aot"], 1, root / "cache", False, 30)
    with patch.object(diff, "CASE_DIR", root):
        assert sorted(diff.collect_cases("", "")) == sorted(root / name for name in CASES)
        assert diff.run_case(config, 0, case).status == "fail"
        path.write_text(json.dumps(expected), encoding="utf-8")
        missing = root / "missing.xr.death.json"
        missing.write_bytes(path.read_bytes())
        try:
            diff.collect_cases("", "")
        except ValueError as exc:
            assert str(missing) in str(exc)
        else:
            raise AssertionError("orphan death oracle was silently dropped")
        missing.unlink()
    good = diff.BackendResult(1, b"before\n", expected["stderr"].encode())
    for bad in (diff.BackendResult(200, b"BUILDFAIL\n", b"", b"refused"),
                diff.BackendResult(0, good.stdout, good.stderr),
                diff.BackendResult(1, b"", good.stderr),
                diff.BackendResult(1, good.stdout, good.stderr + b"extra\n")):
        for pair in ((good, bad), (bad, good), (bad, bad)):
            with patch.object(diff, "run_backend", side_effect=pair):
                assert diff.run_case(config, 0, case).status == "fail"
    for backends in (["vm"], ["aot"], []):
        with patch.object(config, "backends", backends):
            assert diff.run_case(config, 0, case).status == "fail"


def main(argv: list[str]) -> int:
    if len(argv) < 2:
        sys.stderr.write("usage: check_diff_cli_contract.py <xray-binary>\n")
        return 2
    xray = Path(argv[1]).resolve()
    if not (xray.is_file() and os.access(xray, os.X_OK)):
        sys.stderr.write(f"xray binary is missing or not executable: {xray}\n")
        return 1
    with tempfile.TemporaryDirectory(prefix="xray-diff-contract-") as temporary:
        root = Path(temporary)
        manifest = root / "cases.txt"
        lines: list[str] = []
        for name, text in CASES.items():
            case = root / name
            case.parent.mkdir(parents=True, exist_ok=True)
            case.write_text(text, encoding="utf-8")
            lines.append(str(case))
        manifest.write_text("\n".join(lines) + "\n", encoding="utf-8")
        check_death_contract(root, xray)
        environment = dict(os.environ)
        environment.update(
            {
                "XRAY_DIFF_CASES_FILE": str(manifest),
                "XRAY_DIFF_BASELINE": str(root / "known_failures.txt"),
                "XRAY_DIFF_BIN_CACHE_DIR": str(root / "bin"),
                "XRAY_DIFF_JOBS": "1",
                "XRAY_TEST_CASE_TIMEOUT": "120",
            }
        )
        environment.pop("XRAY_DIFF_BACKENDS", None)
        result = subprocess.run(
            [sys.executable, str(SCRIPT_DIR / "run_backend_diff.py"), str(xray)],
            cwd=str(SCRIPT_DIR.parent.parent),
            env=environment,
            capture_output=True,
            text=True,
            timeout=600,
        )
        output = result.stdout + result.stderr
    if result.returncode != 0:
        print(output)
        print("FAIL: the differential runner could not compare all contract cases")
        print("      A refusal means its build or run command no longer matches the CLI.")
        return 1
    if "unknown option" in output:
        print(output)
        print("FAIL: the runner passed an option the CLI rejected")
        return 1
    if "3 passed, 0 failed, 0 refused, 0 skipped" not in output or "PASS (death)" not in output:
        print(output)
        print("FAIL: expected all three contract cases to be compared")
        return 1
    print("backend-diff contract: ordinary and death cases compare on VM and native: PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
