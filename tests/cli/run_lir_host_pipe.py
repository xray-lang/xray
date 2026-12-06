"""Run governed Pipe creation and close in the VM and a native executable."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    binary, root = args.binary.resolve(), args.root.resolve()
    sys.path.insert(0, str(root / "scripts"))
    from xray_process import run_child

    fixtures = root / "tests/fixtures/lir_cli/host_pipe"
    env = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
    cases = [
        ("lifetime", b"pipe lifetime\n", []),
        ("task_handoff", b"pipe task handoff\n", []),
    ]
    if os.name == "posix":
        limit_descriptors = (
            "import os, resource, sys\n"
            "_, hard = resource.getrlimit(resource.RLIMIT_NOFILE)\n"
            "resource.setrlimit(resource.RLIMIT_NOFILE, (64, hard))\n"
            "os.execv(sys.argv[1], sys.argv[1:])\n"
        )
        cases.append(("exhaustion", b"pipe exhaustion and recovery\n",
                      [sys.executable, "-c", limit_descriptors]))
    args.output.mkdir(parents=True, exist_ok=True)

    def run(argv, cwd, label):
        stdout, stderr = cwd / f"{label}.stdout", cwd / f"{label}.stderr"
        with stdout.open("xb") as out, stderr.open("xb") as err:
            status = run_child(list(map(str, argv)), cwd=cwd, env=env,
                               stdin=subprocess.DEVNULL, stdout=out, stderr=err, timeout=30)
        return status, stdout.read_bytes(), stderr.read_bytes()

    with tempfile.TemporaryDirectory(prefix="host-pipe-", dir=args.output.resolve()) as scratch:
        work = Path(scratch)
        for name, expected, wrapper in cases:
            cwd = work / name
            cwd.mkdir()
            source = fixtures / f"{name}.xr"
            program = cwd / ("probe.exe" if os.name == "nt" else "probe")
            vm = run([*wrapper, binary, "run", source], cwd, "vm")
            built = run([binary, "build", "--native", source, "-o", program], cwd, "build")
            assert built[0] == 0 and not built[2] and program.is_file(), (vm, built)
            native = run([*wrapper, program], cwd, "native")
            assert vm == native == (0, expected, b""), (name, vm, native)
            print(f"{name} matched on both products")

        for private in ("__pipeOpen", "__pipeClose"):
            source = work / f"{private}.xr"
            source.write_text(f"import {{ {private} }} from sys\n", encoding="utf-8")
            rejected = work / f"{private}.out"
            vm = run([binary, "run", source], work, f"{private}-vm")
            native = run([binary, "build", "--native", source, "-o", rejected], work, f"{private}-build")
            diagnostic = f"{source}:1:1: error: import requires an exported declaration\n".encode()
            assert vm == native == (1, b"", diagnostic), (private, vm, native)
            assert not rejected.exists(), rejected


if __name__ == "__main__":
    main()
