"""Replay the checked-in data parser seeds through the register VM test driver."""

import argparse
import os
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.artifacts import attempt_folder, run_attempt


MAX_INPUT = 4096
PROCESS_TIMEOUT_SECONDS = 30
ESCAPES = {
    10: b"\\n", 13: b"\\r", 9: b"\\t", 92: b"\\\\", 34: b'\\"',
    36: b"\\$", 96: b"\\`",
}
SEEDS = (
    ("00_csv_basic.txt", b"import csv\n",
     b"try! csv.parseReport(data, maxRecords: 2048)",
     b"print(len(result.document.rows))\nprint(len(result.diagnostics))\n", b"3\n0\n"),
    ("01_toml_basic.toml", b"import toml\n", b"toml.parseReport(data)",
     b"print(result.value.read<i64>(\"pkg\", \"nums\", 1))\nprint(len(result.diagnostics))\n", b"2\n0\n"),
    ("02_xml_basic.xml", b"import xml\n", b"xml.parseReport(data)",
     b"print(result.value != null)\nprint(len(result.diagnostics))\n", b"true\n0\n"),
    # The seed holds two documents: the first is the value, the second a mistake.
    ("03_yaml_basic.yaml", b"import yaml\n", b"yaml.parseReport(data)",
     b"print(len(result.value.keys()))\n"
     b"print(len(result.diagnostics))\n", b"1\n1\n"),
)


def escape_byte(byte):
    # Preserve the existing harness's ASCII projection and delimiter escaping.
    if byte in ESCAPES:
        return ESCAPES[byte]
    if not 0x20 <= byte <= 0x7e:
        byte = 0x20 + byte % 0x5f
    return ESCAPES.get(byte, bytes([byte]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--vm-runner", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[2]
    sys.path.insert(0, str(root / "scripts"))
    from xray_process import run_child

    args.output.mkdir(parents=True, exist_ok=True)
    output = attempt_folder("replay-", args.output.resolve())
    env = dict(os.environ, NO_COLOR="1")
    corpus = root / "tests/fuzz/corpus/stdlib_data"
    runner = args.vm_runner.resolve()
    failed = False
    for selector, (name, imports, parse, observe, expected) in enumerate(SEEDS):
        with (corpus / name).open("rb") as seed:
            data = seed.read(MAX_INPUT + 1)
        if not 1 < len(data) <= MAX_INPUT or data[0] % len(SEEDS) != selector:
            print(f"{name} has an invalid length or selector", file=sys.stderr)
            failed = True
            continue
        source = output / f"{name}.xr"
        literal = b'"' + b"".join(map(escape_byte, data[1:])) + b'"'
        source.write_bytes(imports + b"var data = " + literal + b"\nconst result = " + parse + b"\n" + observe)
        stdout = output / f"{name}.stdout"
        stderr = output / f"{name}.stderr"
        argv = [str(runner), str(source), "--stdlib", str(root / "stdlib"), "--execution-deadline"]
        with stdout.open("wb") as out, stderr.open("wb") as err:
            try:
                status = run_child(argv, cwd=root, env=env, stdin=subprocess.DEVNULL,
                                   stdout=out, stderr=err, timeout=PROCESS_TIMEOUT_SECONDS)
            except subprocess.TimeoutExpired:
                status = "process timeout"
        actual, diagnostics = stdout.read_bytes(), stderr.read_bytes()
        if status != 0 or diagnostics or actual != expected:
            print(f"{name} failed ({status}). Expected {expected!r}, received {actual!r}", file=sys.stderr)
            sys.stderr.buffer.write(diagnostics)
            failed = True
    if failed:
        print(f"Replay records are in {output}", file=sys.stderr)
        return 1
    print(f"{len(SEEDS)} committed data parser seeds passed in the register VM")
    return 0


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
