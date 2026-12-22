"""Check governed host queries and the original OS barrier through both products."""
from __future__ import annotations

import argparse
import os
import platform
from pathlib import Path
import re
import signal
import socket
import subprocess
import sys
import tempfile
import time


def host_scalar_queries():
    if sys.platform == "win32":
        from ctypes import Structure, WinDLL, byref, c_uint64, sizeof
        from ctypes.wintypes import BOOL, DWORD

        class MemoryStatus(Structure):
            _fields_ = [("length", DWORD), ("memory_load", DWORD),
                        ("total_physical", c_uint64), ("available_physical", c_uint64),
                        ("total_page_file", c_uint64), ("available_page_file", c_uint64),
                        ("total_virtual", c_uint64), ("available_virtual", c_uint64),
                        ("available_extended_virtual", c_uint64)]

        kernel = WinDLL("kernel32", use_last_error=True)
        memory = MemoryStatus(length=sizeof(MemoryStatus))
        kernel.GlobalMemoryStatusEx.restype = BOOL
        assert kernel.GlobalMemoryStatusEx(byref(memory))
        ticks = kernel.GetTickCount64
        ticks.argtypes = []
        ticks.restype = c_uint64
        return memory.total_physical, lambda: ticks() / 1000
    if sys.platform == "darwin":
        memory = int(subprocess.check_output(["/usr/sbin/sysctl", "-n", "hw.memsize"], timeout=30))
        value = subprocess.check_output(["/usr/sbin/sysctl", "-n", "kern.boottime"], timeout=30)
        boot = re.search(rb"sec = (\d+), usec = (\d+)", value)
        assert boot, value
        started = int(boot[1]) + int(boot[2]) / 1_000_000
        return memory, lambda: time.time() - started
    with Path("/proc/meminfo").open() as status:
        total = next(line.split()[1] for line in status if line.startswith("MemTotal:"))
    return int(total) * 1024, lambda: float(Path("/proc/uptime").read_text(encoding="utf-8").split()[0])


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

    def run(command, cwd, stem, **extra_environment):
        out, err = cwd / (stem + ".stdout"), cwd / (stem + ".stderr")
        child_environment = dict(environment, XRAY_TEST_OS_CWD=str(cwd))
        child_environment.update(extra_environment)
        with out.open("xb") as stdout, err.open("xb") as stderr:
            status = run_child(list(map(str, command)), cwd=cwd, env=child_environment,
                               stdin=subprocess.DEVNULL, stdout=stdout, stderr=stderr, timeout=30)
        return status, out.read_bytes(), err.read_bytes()

    platform_name = {"win32": b"Platform.Windows", "linux": b"Platform.Linux",
                     "darwin": b"Platform.MacOS"}[sys.platform]
    windows_fact = b"true\n" if sys.platform == "win32" else b"false\n"
    architecture = {
        "amd64": "x64",
        "x86_64": "x64",
        "arm64": "arm64",
        "aarch64": "arm64",
        "ppc64le": "ppc64",
        "loongarch64": "loongarch64",
    }[platform.machine().lower()]
    expected_prefix = (platform_name + b"\nuser platform\nuser __platform\n" + windows_fact +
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

        source = fixtures / "system_scalar.xr"
        scalar_binary = native_dir / ("system_scalar.exe" if os.name == "nt" else "system_scalar")
        built = run([binary, "build", source, "-o", scalar_binary], native_dir, "system-scalar-build")
        assert built == (0, f"Built: {scalar_binary}\n".encode(), b""), built
        memory, uptime = host_scalar_queries()
        for command, cwd in (([binary, "run", source], vm_cwd), ([scalar_binary], native_cwd)):
            start = uptime()
            status, stdout, stderr = run(command, cwd.resolve(), "system-scalar")
            end = uptime()
            assert status == 0 and stderr == b"", (status, stdout, stderr)
            total, available, elapsed, parent, empty = stdout.split(b"\n")
            assert int(total) == memory > 0 and not empty, (stdout, memory)
            assert 0 < int(available) <= memory, (stdout, memory)
            assert int(parent) == os.getpid(), (stdout, os.getpid())
            seconds = int(elapsed) / 1000
            # Linux sysinfo rounds uptime to seconds, whereas /proc reports fractions.
            assert 0 <= seconds and start - 1.0 <= seconds <= end + 1.0, (start, seconds, end)

        source = fixtures / "self_pid.xr"
        pid_binary = native_dir / ("self_pid.exe" if os.name == "nt" else "self_pid")
        built = run([binary, "build", source, "-o", pid_binary], native_dir, "self-pid-build")
        assert built == (0, f"Built: {pid_binary}\n".encode(), b""), built
        for command, cwd in (([binary, "run", source], vm_cwd), ([pid_binary], native_cwd)):
            with subprocess.Popen(command, cwd=cwd.resolve(), env=environment, stdin=subprocess.DEVNULL,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE) as process:
                try:
                    stdout, stderr = process.communicate(timeout=30)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.communicate()
                    raise
                assert (process.returncode, stdout, stderr) == (0, f"{process.pid}\n".encode(), b""), (
                    process.pid, stdout, stderr,
                )

        source = fixtures / "process_signal.xr"
        signal_binary = native_dir / ("process_signal.exe" if os.name == "nt" else "process_signal")
        built = run([binary, "build", source, "-o", signal_binary], native_dir, "process-signal-build")
        assert built == (0, f"Built: {signal_binary}\n".encode(), b""), built
        for command, cwd in (([binary, "run", source], vm_cwd), ([signal_binary], native_cwd)):
            ready = cwd / "signal-child.ready"
            child_code = "import sys; from pathlib import Path; Path(sys.argv[1]).touch(); sys.stdin.buffer.read(1)"
            with subprocess.Popen([sys.executable, "-c", child_code, str(ready)],
                                  stdin=subprocess.PIPE, stdout=subprocess.DEVNULL,
                                  stderr=subprocess.DEVNULL) as child:
                try:
                    deadline = time.monotonic() + 10
                    while not ready.exists():
                        if child.poll() is not None or time.monotonic() >= deadline:
                            raise AssertionError(f"signal target did not reach its wait: {child.poll()}")
                        time.sleep(0.01)
                    result = run(command, cwd.resolve(), "process-signal", XRAY_TEST_SIGNAL_PID=str(child.pid))
                    assert result == (0, b"true\nfalse\ntrue\ntrue\n", b""), result
                    exited = child.wait(timeout=10)
                    if os.name == "nt":
                        assert exited & 0xFFFFFFFF == 0xE0000001, exited
                    else:
                        assert exited == -signal.SIGTERM, exited
                finally:
                    if child.poll() is None:
                        child.kill()
                        child.wait(timeout=10)

        source = fixtures / "loadavg.xr"
        load_binary = native_dir / ("loadavg.exe" if os.name == "nt" else "loadavg")
        built = run([binary, "build", source, "-o", load_binary], native_dir, "load-average-build")
        assert built == (0, f"Built: {load_binary}\n".encode(), b""), built
        for command, cwd in (([binary, "run", source], vm_cwd), ([load_binary], native_cwd)):
            first = os.getloadavg() if os.name != "nt" else ()
            status, stdout, stderr = run(command, cwd.resolve(), "load-average")
            assert status == 0 and stderr == b"", (status, stdout, stderr)
            if os.name == "nt":
                assert stdout == b"false\n", stdout
                continue
            last = os.getloadavg()
            present, count, *values, empty = stdout.split(b"\n")
            assert present == b"true" and count == b"3" and len(values) == 3 and not empty, stdout
            # Allow the kernel to refresh its snapshot between the two host queries.
            for initial, final, value in zip(first, last, values):
                load = float(value)
                assert 0 <= load and min(initial, final) - 0.02 <= load <= max(initial, final) + 0.02, (
                    first, stdout, last,
                )

        barrier = root / "tests/diff/cases/semantics/stdlib/sys_barrier_direct.xr"
        barrier_binary = native_dir / ("barrier.exe" if os.name == "nt" else "barrier")
        vm = run([binary, "run", barrier], vm_cwd.resolve(), "barrier")
        built = run([binary, "build", barrier, "-o", barrier_binary], native_dir, "barrier-build")
        assert built == (0, f"Built: {barrier_binary}\n".encode(), b""), built
        native = run([barrier_binary], native_cwd.resolve(), "barrier")
        assert vm == native == (0, b"passed twice\ntrue\n", b""), (vm, native)

        private_queries = [(name, "os") for name in (
            "__platform", "__arch", "__cpuCount", "__hostname", "__workingDirectory", "__uid", "__gid",
            "__totalMemory", "__freeMemory", "__uptime", "__getpid", "__ppid", "__loadavg", "__kill",
            "__envValue", "__environmentBlock", "__argumentBlock", "__accountName", "__accountHome",
        )]
        for private, owner in [*private_queries, ("__threadPause", "sys")]:
            source = fixtures / "private_platform.xr" if private == "__platform" else work / f"{private}.xr"
            arguments = "0" if private == "__threadPause" else ""
            if private != "__platform":
                source.write_text(f"import {{ {private} }} from {owner}\n\n{private}({arguments})\n", encoding="utf-8")
            vm = run([binary, "run", source], vm_dir, private)
            rejected = native_dir / (f"{private}-rejected.exe" if os.name == "nt" else f"{private}-rejected")
            native = run([binary, "build", source, "-o", rejected], native_dir, private)
            diagnostic = f"{source}:1:1: error: import requires an exported declaration\n".encode()
            assert vm == native == (1, b"", diagnostic), (vm, native, diagnostic)
            assert not rejected.exists(), rejected

    print(f"OS platform, architecture, CPU count, hostname, cwd and real identities agree on {sys.platform}")
    print("Both products read physical memory and system uptime from the host")
    print("The original OS barrier and private declaration controls agree on both backends")


if __name__ == "__main__":
    main()
