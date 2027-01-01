"""The process itself and its children: identity, exit code, signals, ownership."""

from __future__ import annotations

import os
import platform
import re
import shutil
import signal
import socket
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from guest import WAIT_SECONDS, WINDOWS, Checks, Guest, lines, proc, same

CHECKS = Checks()
CHILD = Path(__file__).with_name("child.py")


def host_memory() -> tuple[int, float]:
    """The physical memory in bytes and the seconds since the start of the host."""
    if WINDOWS:
        from ctypes import Structure, WinDLL, byref, c_uint64, sizeof
        from ctypes.wintypes import DWORD

        class MemoryStatus(Structure):
            _fields_ = [("length", DWORD), ("load", DWORD), *((name, c_uint64) for name in (
                "total", "available", "total_page", "available_page", "total_virtual", "available_virtual",
                "available_extended"))]

        kernel, memory = WinDLL("kernel32", use_last_error=True), MemoryStatus(length=sizeof(MemoryStatus))
        assert kernel.GlobalMemoryStatusEx(byref(memory))
        kernel.GetTickCount64.restype = c_uint64
        return memory.total, kernel.GetTickCount64() / 1000
    if sys.platform == "darwin":
        text = subprocess.check_output(["/usr/sbin/sysctl", "-n", "hw.memsize", "kern.boottime"], timeout=30).decode()
        size, boot = text.split("\n", 1)
        seconds, micros = re.search(r"sec = (\d+), usec = (\d+)", boot).groups()
        return int(size), time.time() - int(seconds) - int(micros) / 1_000_000
    total = re.search(r"MemTotal:\s+(\d+)", Path("/proc/meminfo").read_text(encoding="utf-8"))
    return int(total[1]) * 1024, float(Path("/proc/uptime").read_text(encoding="utf-8").split()[0])


def host_name() -> str:
    if not WINDOWS:
        return socket.gethostname()
    from ctypes import WinDLL, byref, create_unicode_buffer
    from ctypes.wintypes import DWORD

    size = DWORD(256)
    text = create_unicode_buffer(size.value)
    assert WinDLL("kernel32", use_last_error=True).GetComputerNameExW(1, text, byref(size))  # The short DNS name.
    return text.value


@CHECKS.of("platform")
def facts_of_the_host(guest: Guest) -> None:
    cwd = (guest.directory() / "雪").resolve()
    cwd.mkdir()
    load = None if WINDOWS else os.getloadavg()
    memory, start = host_memory()
    with guest.start(cwd=cwd) as child:
        code, output, errors = child.finish()
    _, end = host_memory()
    later = None if WINDOWS else os.getloadavg()
    same((code, errors), (0, ""))
    rows = output.split("\n")
    same(rows[:6], ["user platform", "user __platform", "user arch", "user __arch", "-7", "7"])
    system, arch, eol, processors, name, folder, pid, parent, total, available, uptime, uid, gid, loads, last = rows[6:]
    names = {"amd64": "x64", "x86_64": "x64", "arm64": "arm64", "aarch64": "arm64", "ppc64le": "ppc64",
             "loongarch64": "loongarch64"}
    same((system, arch, eol), ({"win32": "Platform.Windows", "linux": "Platform.Linux",
                                "darwin": "Platform.MacOS"}[sys.platform],
                               names[platform.machine().lower()], "true" if WINDOWS else "false"))
    assert int(processors) > 0 and (WINDOWS or int(processors) == os.sysconf("SC_NPROCESSORS_ONLN")), processors
    same((name, folder), (host_name(), str(cwd)))
    same((int(pid), int(parent)), (child.process.pid, os.getpid()))
    assert int(total) == memory and 0 < int(available) <= memory, (total, available, memory)
    # Linux rounds this fact to seconds.
    assert start - 1 <= int(uptime) / 1000 <= end + 1, (start, uptime, end)
    if WINDOWS:
        same((uid, gid, loads, last), ("none", "none", "none", ""))
    else:
        same((uid, gid, last), (str(os.getuid()), str(os.getgid()), ""))
        count, *values = loads.split()
        same(count, "3")
        # The kernel may have made a new reading between ours.
        for first, second, value in zip(load, later, map(float, values), strict=True):
            assert min(first, second) - 0.02 <= value <= max(first, second) + 0.02, (load, loads, later)


@CHECKS.of("exit", code=("", "7", "-1", "4294967305", "2147483648"))
def exit_code(guest: Guest, code: str) -> None:
    """Nothing runs after it, and the host keeps as many bits of the code as it has."""
    given = [code] if code else []
    status = int(code or 0) & (0xFFFFFFFF if WINDOWS else 0xFF)
    same(guest.run(*given, cwd=guest.directory()), (status, "before exit\n", ""))


@CHECKS.of("signal")
def end_of_another_process(guest: Guest) -> None:
    cwd = guest.directory()
    ready = cwd / "ready"
    with subprocess.Popen([sys.executable, CHILD, "signal", ready], stdin=subprocess.PIPE,
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) as other:
        try:
            deadline = time.monotonic() + WAIT_SECONDS
            while not ready.exists():
                assert other.poll() is None and time.monotonic() < deadline, other.poll()
                time.sleep(0.01)
            same(guest.run(other.pid, cwd=cwd), (0, "true\nfalse\ntrue\ntrue\n", ""))
            exited = other.wait(timeout=WAIT_SECONDS)
            same(exited & 0xFFFFFFFF if WINDOWS else exited, 0xE0000001 if WINDOWS else -signal.SIGTERM)
        finally:
            if other.poll() is None:
                other.kill()


@CHECKS.of("children")
def many_children(guest: Guest) -> None:
    same(guest.run(cwd=guest.directory()), (0, lines(
        "sequential 80", "parallel 70", "signalable true", "exit 3 then exit 3 false", "signalable false false",
        "group false everyone false self true"), ""))


@CHECKS.of("refused")
def programs_that_cannot_start(guest: Guest) -> None:
    cwd = guest.directory()
    (cwd / "plain.txt").write_bytes(b"text\n")
    nul = "failed: an argument or a variable holds a NUL, or a variable has no valid name"
    # Windows looks into a file that is no program, and refuses a directory.
    plain = "not executable" if WINDOWS else "not permitted"
    same(guest.run(cwd / "missing", cwd / "plain.txt", cwd, cwd=cwd), (0, lines(
        "missing name: not found (false)", "missing path: not found (true)", "empty name: not found (false)",
        f"plain text file: {plain}", "directory: not permitted", f"NUL in name: {nul}", f"NUL in argument: {nul}",
        "missing directory: bad directory (true)", "run not found (true)"), ""))


@CHECKS.of("lifetime")
def children_after_the_program(guest: Guest) -> None:
    connections: dict[str, socket.socket] = {}

    def accept(server: socket.socket) -> None:
        while len(connections) < 3:
            connection = server.accept()[0]
            connection.settimeout(server.gettimeout())
            name = b""
            while not name.endswith(b"\n"):
                name += connection.recv(64)
            connections[name.decode().strip()] = connection
            if name == b"owned\n":
                connection.sendall(b"1")

    with socket.create_server(("127.0.0.1", 0)) as server, ThreadPoolExecutor(1) as pool:
        server.settimeout(proc.scaled_timeout(WAIT_SECONDS))
        accepting = pool.submit(accept, server)
        port, cwd = {"XRAY_TEST_PORT": str(server.getsockname()[1])}, guest.directory()
        # The detached child keeps the streams, so a pipe would not end with the program.
        with (cwd / "output").open("wb") as output:
            with guest.start(sys.executable, CHILD, cwd=cwd, settings=port, stdout=output, stderr=output) as child:
                status = child.finish()[0]
        if status == 0:
            accepting.result()
        else:
            server.settimeout(0.1)
    try:
        same((status, (cwd / "output").read_bytes()), (0, b"parent 6\ndetached true\nowned true\n"))
        # The program is over. Two of its descendants are not, and the third is.
        for name in ("survivor", "detached"):
            connections[name].sendall(b"1")
            same((name, connections[name].recv(5)), (name, b"alive"))
        try:
            rest = connections["owned"].recv(1)
        except ConnectionResetError:
            rest = b""
        same(rest, b"")
    finally:
        for connection in connections.values():
            connection.close()


def place_tools(top: Path, *names: str) -> None:
    """Puts programs without output below this directory. They end with 0 in the folder first and else with 2."""
    script = top / "script"
    script.write_text('#!/bin/sh\ncase "$0" in */first/*) exit 0 ;; esac\nexit 2\n', encoding="utf-8")
    script.chmod(0o755)
    for name in names:
        path = top / name
        path.parent.mkdir(parents=True, exist_ok=True)
        if WINDOWS:
            # Without an argument, where.exe ends with 2.
            source = "hostname.exe" if path.parent.name == "first" else "where.exe"
            shutil.copyfile(Path(os.environ["SystemRoot"], "System32", source), path.with_name(path.name + ".exe"))
        else:
            # macOS takes long to check each new program file when it first runs, and a link is none.
            path.hardlink_to(script)


@CHECKS.of("program_path")
def program_by_name(guest: Guest) -> None:
    """A name is looked up in the absolute directories of the PATH that the child gets, and nowhere else."""
    top = guest.directory()
    first, second, here = top / "first", top / "second", top / "here"
    place_tools(top, "first/xray-both", "first/xray-first", "second/xray-both", "second/xray-second",
                "here/xray-here", "here/part/xray-part", *(["semi;colon/xray-quoted"] if WINDOWS else []))
    launches = [
        ("xray-both", "", "", "", "exit 0"),
        ("xray-both", "XRAY_OTHER", "value", "", "exit 0"),
        ("xray-both", "PATH", second, "", "exit 2"),
        ("xray-second", "PATH", second, "", "exit 2"),
        ("xray-second", "PATH", os.pathsep.join((str(first), str(second))), "", "exit 2"),
        ("xray-first", "PATH", second, "", "not found"),
        ("xray-first", "PATH", "", "", "not found"),
        # The current directory supplies no program, neither unasked nor through a relative entry.
        ("xray-here", "", "", "", "not found"),
        ("xray-here", "", "", here, "not found"),
        ("xray-part", "PATH", os.pathsep.join(("", ".", "part")), "", "not found"),
        # A name with a separator is a path from the directory of the caller.
        ("./xray-here", "", "", "", "exit 2"),
        ("part/xray-part", "", "", "", "exit 2"),
        ("part/xray-part", "PATH", second, second, "exit 2"),
        ("first/xray-first", "", "", top, "not found"),
        (first / "xray-first", "PATH", second, "", "exit 0"),
    ]
    if WINDOWS:
        launches += [
            ("xray-both", "Path", second, "", "exit 2"),
            ("xray-both.exe", "PATH", second, "", "exit 2"),
            ("xray-quoted", "PATH", f'"{top / "semi;colon"}";{second}', "", "exit 2"),
            ("part\\xray-part", "", "", "", "exit 2"),
        ]
    path = os.pathsep.join((str(first), os.environ["PATH"]))
    same(guest.run(*(text for launch in launches for text in launch[:4]), cwd=here, settings={"PATH": path}),
         (0, lines(*(launch[4] for launch in launches)), ""))


@CHECKS.of("abandoned")
def cancelled_runs(guest: Guest) -> None:
    """The program ends although a descendant of a cancelled run still holds a stream of it."""
    with socket.create_server(("127.0.0.1", 0)) as server, ThreadPoolExecutor(1) as pool:
        server.settimeout(proc.scaled_timeout(WAIT_SECONDS))

        def accept() -> socket.socket:
            connection = server.accept()[0]
            connection.settimeout(server.gettimeout())
            same(connection.makefile("rb").readline(), b"left\n")
            connection.sendall(b"1")
            return connection

        accepting = pool.submit(accept)
        port = {"XRAY_TEST_PORT": str(server.getsockname()[1])}
        result = guest.run(sys.executable, CHILD, cwd=guest.directory(), settings=port,
                           limits="" if WINDOWS else "NOFILE=48")
        same(result, (0, "children ended\nprogram ends\n", ""))
        with accepting.result() as left:
            # Windows ends every descendant together with the child.
            if not WINDOWS:
                left.setblocking(False)
                try:
                    same(left.recv(1), "nothing, because the descendant still runs")
                except BlockingIOError:
                    pass


@CHECKS.of("capture")
def output_up_to_a_limit(guest: Guest) -> None:
    cwd, limit = guest.directory(), 1000003
    command = subprocess.list2cmdline([sys.executable, str(CHILD), "bytes", "-"])
    same(guest.run(sys.executable, CHILD, command, cwd=cwd), (0, lines(
        f"{limit} true 66", "[0, 255] false 4", "0 true 0 false"), ""))
    assert (cwd / "captured").read_bytes() == (bytes(range(256)) * (limit // 256 + 1))[:limit]


@CHECKS.of("channels")
def three_pipes_at_once(guest: Guest) -> None:
    folder = os.environ["SystemRoot"] if WINDOWS else "/"
    same(guest.run(sys.executable, CHILD, folder, cwd=guest.directory()), (0, lines(
        "0 false", "true", list(b"from argv ABC\0\x80\xff"), [255, 128, 0, 10], 23), ""))
