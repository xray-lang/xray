"""Run pipes in the VM and a native executable."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

# So few descriptors that the program itself can use them up.
LIMIT_DESCRIPTORS = (
    "import os, resource, sys\n"
    "_, hard = resource.getrlimit(resource.RLIMIT_NOFILE)\n"
    "resource.setrlimit(resource.RLIMIT_NOFILE, (64, hard))\n"
    "os.execv(sys.argv[1], sys.argv[1:])\n"
)
NOSUSPEND = "3:14: error: declared no_suspend function may suspend or call an unqualified callable. Reason "
PRIVATE = ("__pipeOpen", "__pipeRead", "__pipeWrite", "__pipeClose",
           "__processSpawn", "__processPoll", "__processSignal", "__processAbandon")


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
        ("roundtrip", b"[0, 128]\n[255]\n[0]\n[128]\n[255]\n[]\n", []),
        ("closed_ends", b"0\n0\nfalse\n[1, 2]\n", []),
        ("task_handoff", b"300000\n42\n", []),
        ("open_cancel", b"1\npipe published and retired\ntask cancelled at checkpoint\n", []),
        ("read_cancel", b"[5]\npipe read cancelled and retired\n", []),
        ("write_cancel", b"pipe write cancelled and retired\n", []),
        ("recovered_wait", b"", []),
    ]
    if os.name == "posix":
        cases.append(("exhaustion", b"open a pipe: the host has no handle left\ntrue\ntrue\n",
                      [sys.executable, "-c", LIMIT_DESCRIPTORS]))
    args.output.mkdir(parents=True, exist_ok=True)

    def run(argv, cwd, label, runtime_env=env):
        stdout, stderr = cwd / f"{label}.stdout", cwd / f"{label}.stderr"
        with stdout.open("xb") as out, stderr.open("xb") as err:
            status = run_child(list(map(str, argv)), cwd=cwd, env=runtime_env,
                               stdin=subprocess.DEVNULL, stdout=out, stderr=err, timeout=30)
        return status, stdout.read_bytes(), stderr.read_bytes()

    with tempfile.TemporaryDirectory(prefix="host-pipe-", dir=args.output.resolve()) as scratch:
        work = Path(scratch)
        for name, expected, wrapper in cases:
            cwd = work / name
            cwd.mkdir()
            source = fixtures / f"{name}.xr"
            program = cwd / ("probe.exe" if os.name == "nt" else "probe")
            # One worker makes the parent and the waiting child take turns.
            runtime_env = dict(env, XRAY_WORKERS="1") if name in {
                "open_cancel", "read_cancel", "write_cancel", "recovered_wait"} else env
            vm = run([*wrapper, binary, "run", source], cwd, "vm", runtime_env)
            built = run([binary, "build", "--native", source, "-o", program], cwd, "build")
            assert built[0] == 0 and not built[2] and program.is_file(), (vm, built)
            native = run([*wrapper, program], cwd, "native", runtime_env)
            outcome = (0, expected, b"")
            if name == "recovered_wait":
                outcome = (1, b"", f"[Uncaught Panic] E0445: pipe retired\n    at {source}:23:5\n".encode())
            assert vm == native == outcome, (name, vm, native)
            print(f"{name} matched on both products")

        def reject(source, diagnostic):
            rejected = work / f"{source.stem}.out"
            vm = run([binary, "run", source], work, f"{source.stem}-vm")
            native = run([binary, "build", "--native", source, "-o", rejected], work, f"{source.stem}-build")
            assert vm == native == (1, b"", f"{source}:{diagnostic}\n".encode()), (source, vm, native)
            assert not rejected.exists(), rejected

        for private in PRIVATE:
            source = work / f"{private}.xr"
            source.write_text(f"import {{ {private} }} from os\n", encoding="utf-8")
            reject(source, "1:1: error: import requires an exported declaration")
        reject(fixtures / "read_nosuspend.xr", NOSUSPEND + "readOnce -> read -> __pipeRead (suspending operation)")
        reject(fixtures / "write_nosuspend.xr", NOSUSPEND + "writeOnce -> write -> __pipeWrite (suspending operation)")


if __name__ == "__main__":
    main()
