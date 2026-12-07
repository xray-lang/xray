"""Check governed host queries and the original OS barrier through both products."""
from __future__ import annotations

import argparse
import os
import platform
from pathlib import Path
import socket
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
    if os.name != "nt":
        environment["XRAY_TEST_OS_HOSTNAME"] = socket.gethostname()
    else:
        # ComputerNameDnsHostname is the short DNS name on Windows.
        from ctypes import WinDLL, byref, create_unicode_buffer
        from ctypes.wintypes import BOOL, DWORD, LPDWORD, LPWSTR

        get_hostname = WinDLL("kernel32", use_last_error=True).GetComputerNameExW
        get_hostname.argtypes = [DWORD, LPWSTR, LPDWORD]
        get_hostname.restype = BOOL
        size = DWORD(256)
        hostname = create_unicode_buffer(size.value)
        assert get_hostname(1, hostname, byref(size))
        environment["XRAY_TEST_OS_HOSTNAME"] = hostname.value
    fixtures = root / "tests/fixtures/lir_cli/target_platform"
    args.output.mkdir(parents=True, exist_ok=True)

    def run(command, cwd, stem):
        out, err = cwd / (stem + ".stdout"), cwd / (stem + ".stderr")
        child_environment = dict(environment, XRAY_TEST_OS_CWD=str(cwd))
        with out.open("xb") as stdout, err.open("xb") as stderr:
            status = run_child(list(map(str, command)), cwd=cwd, env=child_environment,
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
        vm_cwd = (vm_dir / "雪")
        native_cwd = (native_dir / "雪")
        for cwd in (vm_cwd, native_cwd):
            cwd.mkdir()
        source = fixtures / "platform.xr"
        output = native_dir / ("program.exe" if os.name == "nt" else "program")
        vm = run([binary, "run", source], vm_cwd.resolve(), "run")
        built = run([binary, "build", source, "-o", output], native_dir, "build")
        assert built == (0, f"Built: {output}\n".encode(), b""), built
        native = run([output], native_cwd.resolve(), "run")
        assert vm == native and vm[0] == 0 and vm[2] == b"", (vm, native)
        assert vm[1].startswith(expected_prefix), (vm, expected_prefix)
        count, control, hostname_ok, cwd_ok, *identity = vm[1][len(expected_prefix):].split(b"\n")
        assert count.isdigit() and int(count) > 0 and control == b"-7", vm
        assert hostname_ok == cwd_ok == b"true", vm
        if os.name == "nt":
            assert identity == [b"true", b"true", b""], vm
        else:
            uid, gid = os.getuid(), os.getgid()
            assert identity == [b"false", str(uid).encode(), b"false", str(gid).encode(), b""], vm
            online = os.sysconf("SC_NPROCESSORS_ONLN")
            if online > 0:
                assert int(count) == online, (count, online)

        barrier = root / "tests/diff/cases/semantics/stdlib/sys_barrier_direct.xr"
        barrier_binary = native_dir / ("barrier.exe" if os.name == "nt" else "barrier")
        vm = run([binary, "run", barrier], vm_cwd.resolve(), "barrier")
        built = run([binary, "build", barrier, "-o", barrier_binary], native_dir, "barrier-build")
        assert built == (0, f"Built: {barrier_binary}\n".encode(), b""), built
        native = run([barrier_binary], native_cwd.resolve(), "barrier")
        assert vm == native == (0, b"true\ntrue\n", b""), (vm, native)

        private_queries = [(name, "os") for name in ("__platform", "__arch", "__cpuCount", "__hostname", "__getcwd", "__uid", "__gid")]
        for private, owner in [*private_queries, ("__threadYield", "sys")]:
            source = fixtures / "private_platform.xr" if private == "__platform" else work / f"{private}.xr"
            if private != "__platform":
                source.write_text(f"import {{ {private} }} from {owner}\n\n{private}()\n", encoding="utf-8")
            vm = run([binary, "run", source], vm_dir, private)
            rejected = native_dir / (f"{private}-rejected.exe" if os.name == "nt" else f"{private}-rejected")
            native = run([binary, "build", source, "-o", rejected], native_dir, private)
            diagnostic = f"{source}:1:1: error: import requires an exported declaration\n".encode()
            assert vm == native == (1, b"", diagnostic), (vm, native, diagnostic)
            assert not rejected.exists(), rejected

    print(f"OS platform, architecture, CPU count, hostname, cwd and real identities agree on {sys.platform}")
    print("The original OS barrier and private declaration controls agree on both backends")


if __name__ == "__main__":
    main()
