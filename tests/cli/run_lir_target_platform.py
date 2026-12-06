"""Check the governed platform and CPU queries through both products."""
from __future__ import annotations

import argparse
import os
import platform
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
    root, binary = args.root.resolve(), args.binary.resolve()
    sys.path.insert(0, str(root / "scripts"))
    from xray_process import run_child

    environment = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
    fixtures = root / "tests/fixtures/lir_cli/target_platform"
    args.output.mkdir(parents=True, exist_ok=True)

    def run(command, cwd, stem):
        out, err = cwd / (stem + ".stdout"), cwd / (stem + ".stderr")
        with out.open("xb") as stdout, err.open("xb") as stderr:
            status = run_child(list(map(str, command)), cwd=cwd, env=environment,
                               stdin=subprocess.DEVNULL, stdout=stdout, stderr=stderr, timeout=30)
        return status, out.read_bytes(), err.read_bytes()

    platform_name = {"win32": b"windows", "linux": b"linux", "darwin": b"darwin"}[sys.platform]
    windows_fact = b"true\n" if platform_name == b"windows" else b"false\n"
    architecture = {
        "amd64": "x64",
        "x86_64": "x64",
        "arm64": "arm64",
        "aarch64": "arm64",
        "ppc64le": "ppc64",
        "loongarch64": "loongarch64",
    }[platform.machine().lower()]
    expected_prefix = (platform_name + b"\nuser platform\nuser __platform\n" + windows_fact * 2 +
                       architecture.encode() + b"\nuser arch\nuser __arch\n")
    with tempfile.TemporaryDirectory(prefix="target-platform-", dir=args.output.resolve()) as directory:
        work = Path(directory)
        vm_dir, native_dir = work / "vm", work / "native"
        vm_dir.mkdir()
        native_dir.mkdir()
        source = fixtures / "platform.xr"
        output = native_dir / ("program.exe" if os.name == "nt" else "program")
        vm = run([binary, "run", source], vm_dir, "run")
        built = run([binary, "build", source, "-o", output], native_dir, "build")
        assert built == (0, f"Built: {output}\n".encode(), b""), built
        native = run([output], native_dir, "run")
        assert vm == native and vm[0] == 0 and vm[2] == b"", (vm, native)
        assert vm[1].startswith(expected_prefix), (vm, expected_prefix)
        count, control, end = vm[1][len(expected_prefix):].split(b"\n")
        assert count.isdigit() and int(count) > 0 and control == b"-7" and not end, vm
        if os.name != "nt":
            online = os.sysconf("SC_NPROCESSORS_ONLN")
            if online > 0:
                assert int(count) == online, (count, online)

        for private in ("__platform", "__arch", "__cpuCount"):
            source = fixtures / "private_platform.xr" if private == "__platform" else work / f"{private}.xr"
            if private != "__platform":
                source.write_text(f"import {{ {private} }} from os\n\nprint({private}())\n", encoding="utf-8")
            vm = run([binary, "run", source], vm_dir, private)
            rejected = native_dir / (f"{private}-rejected.exe" if os.name == "nt" else f"{private}-rejected")
            native = run([binary, "build", source, "-o", rejected], native_dir, private)
            diagnostic = f"{source}:1:1: error: import requires an exported declaration\n".encode()
            assert vm == native == (1, b"", diagnostic), (vm, native, diagnostic)
            assert not rejected.exists(), rejected

    print(f"OS platform, architecture and CPU count agree on {sys.platform}")
    print("Private host declarations are rejected on both backends")


if __name__ == "__main__":
    main()
