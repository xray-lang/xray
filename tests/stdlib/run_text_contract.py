#!/usr/bin/env python3
"""Run the public text contract through the register VM and a real native executable."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
sys.path.insert(0, str(ROOT / "tests" / "lib"))

from stdlib_legacy_oracle import load_contract, verify_module
from xraytest import proc


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("xray", type=Path)
    args = parser.parse_args()
    xray = args.xray.resolve()
    contract_dir, contract = load_contract(ROOT, "text")
    manifest = ROOT / contract["diff_cases_manifest"]
    frozen = [ROOT / line.strip() for line in manifest.read_text(encoding="utf-8").splitlines()
              if line.strip() and not line.lstrip().startswith("#")]
    case_dir = ROOT / "tests" / "diff" / "cases" / "semantics" / "stdlib"
    sources = [
        contract_dir / "probes" / "current.xr",
        *frozen,
        case_dir / "text_unicode_transform.xr",
        case_dir / "text_unicode_identity.xr",
    ]
    verify_module(ROOT, "text", xray)
    with tempfile.TemporaryDirectory(prefix="xray-text-") as temporary:
        directory = Path(temporary)
        for index, source in enumerate(sources):
            native = directory / (f"text-{index}.exe" if os.name == "nt" else f"text-{index}")
            commands = ([xray, "run", source], [xray, "build", "--native", source, "-o", native], [native])
            receipts = []
            for index_command, command in enumerate(commands):
                result = proc.run(command, cwd=directory, timeout=45)
                if not result.ok:
                    raise RuntimeError(
                        f"{source}: command {command} failed with {result.returncode} "
                        f"(timed out={result.timed_out})\n"
                        f"stdout={result.stdout!r}\nstderr={result.stderr!r}"
                    )
                if index_command != 1:
                    receipts.append((result.stdout, result.stderr))
            if receipts[0] != receipts[1] or receipts[0][1]:
                raise RuntimeError(f"{source}: expected matching VM and native streams, got {receipts!r}")
            expected = Path(f"{source}.expected")
            if expected.is_file() and receipts[0][0] != expected.read_bytes():
                raise RuntimeError(f"{source}: stdout differs from {expected}: {receipts[0][0]!r}")
            print(f"PASS {source.relative_to(ROOT)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
