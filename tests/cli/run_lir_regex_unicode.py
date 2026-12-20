"""Exercise Regex Unicode leaves and capture isolation in the register and native products."""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import proc
from xraytest.artifacts import complete_native_artifacts


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("binary", "root", "output", "compiler"):
        parser.add_argument(f"--{option}", type=Path, required=True)
    args = parser.parse_args()
    binary, root = args.binary.resolve(), args.root.resolve()
    fixtures = root / "tests/fixtures/lir_cli/regex_unicode"
    args.output.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="regex-unicode-", dir=args.output.resolve()))
    print(f"Regex Unicode evidence: {work}", flush=True)

    stdlib = work / "stdlib"
    shutil.copytree(root / "stdlib", stdlib)
    with (stdlib / "regex/regex.xr").open("ab") as provider:
        provider.write(b"\n" + (fixtures / "wrappers.xr").read_bytes())
    env = dict(os.environ, XRAY_STDLIB_PATH=str(stdlib), NO_COLOR="1")

    def run(label, command):
        result = proc.run(command, cwd=work, env=env, timeout=30)
        (work / f"{label}.stdout").write_bytes(result.stdout)
        (work / f"{label}.stderr").write_bytes(result.stderr)
        assert not result.timed_out, label
        return result.returncode, result.stdout, result.stderr

    source = fixtures / "use.xr"
    expected = (0, b"haN\nUnicode property controls passed\n", b"")
    assert run("version", [binary, "--version", "--json"])[0] == 0
    assert run("check", [binary, "check", source]) == (0, b"", b"")
    assert run("register", [binary, "run", source]) == expected
    generated = work / "program.c"
    assert run("emit", [binary, "build", "--c-only", source, "-o", generated])[0] == 0
    c_source = generated.read_bytes()
    assert b"xrt_native_unicode_property_id(" in c_source
    assert b"xrt_native_unicode_has_property(" in c_source
    executable = work / ("program.exe" if os.name == "nt" else "program")
    assert run("build", [binary, "build", "--cc", args.compiler.resolve(), source, "-o", executable])[0] == 0
    assert executable.is_file()
    assert run("native", [executable]) == expected

    private = fixtures / "private.xr"
    register = run("private-register", [binary, "run", private])
    native = run("private-native", [binary, "build", private, "-o", work / "rejected"])
    assert register == native and register[:2] == (1, b""), (register, native)
    assert b"import requires an exported declaration" in register[2], register
    env["XRAY_STDLIB_PATH"] = str(root / "stdlib")
    case = json.loads((fixtures / "cases.json").read_text(encoding="utf-8"))["captures"]
    source = fixtures / "captures.xr"
    expected = (case["exit"], case["stdout"].encode(), case["stderr"].encode())
    assert run("captures-check", [binary, "check", source]) == (0, b"", b"")
    assert run("captures-register", [binary, "run", source]) == expected
    executable = work / ("captures.exe" if os.name == "nt" else "captures")
    command = [binary, "build", "--cc", args.compiler.resolve(), source, "-o", executable]
    assert run("captures-build", command)[0] == 0
    assert run("captures-native", [executable]) == expected
    complete_native_artifacts(work)


if __name__ == "__main__":
    main()
