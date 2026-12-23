"""Replay reviewed host queries using only the evidence for that invocation."""

import math
import os
from pathlib import Path
import re
import sys
import time
from typing import NamedTuple


_NOW = ("tests/aot/filetests/link/runtime_time_symbol.xr", "tests/fixtures/canonical_run/time_now.xr")
_TEMP = "tests/fixtures/lir_cli/host_environment/temp_root.xr"
_CWD = ("tests/fixtures/lir_cli/host_environment/lost_directory.xr",
        "tests/aot/filetests/link/no_alloc_io_module_reject.xr")
_LOAD = "tests/fixtures/lir_cli/target_platform/loadavg.xr"
_PID = "tests/fixtures/lir_cli/target_platform/self_pid.xr"
_SYSTEM = "tests/fixtures/lir_cli/target_platform/system_scalar.xr"
_CLOCKS = "tests/fixtures/xir_time/clocks.xr"

PROGRAMS = {
    _NOW[0]: "10f86f2842204e997eea7223930c45f3eecbf4005454bea3e5319d792eb27484",
    _NOW[1]: "10f86f2842204e997eea7223930c45f3eecbf4005454bea3e5319d792eb27484",
    _TEMP: "7299da75f287673633b841c282b89dedd5ff58c3e1c8c827fa483f3e0c08dfc4",
    _CWD[0]: "182a2df8ccbb6d9096507868bc3d6769e2425bacab48fc7a170fcafe32a55078",
    _CWD[1]: "467d33845ccf17666f44149878c0841e3119507873a89e43dae1b683c4069479",
    _LOAD: "c685264f6fec748e6deabc8df840ed8d75d9eafdd1f27c7c0f8e747dc705cce3",
    _PID: "50050a4464cb8a5339f5684630abad56cb6bccb1777661df082793165f5154c5",
    _SYSTEM: "18d6c185b203a7bf437c59525c7fbdac2f3ba5de355a09db45b14c5b43d0a413",
    _CLOCKS: "6a8c48a742bee425c7a0719427bf1bf27b5b78aa3854ae5ce9617f60b775f239",
}
TRACED = frozenset((_SYSTEM, _LOAD, _CLOCKS))


def snapshot(key: str) -> dict:
    """Take one independent reading in the process launching the program."""
    result = {"observer_pid": os.getpid()}
    try:
        if key == _SYSTEM and sys.platform == "linux":
            fields = Path("/proc/meminfo").read_text(encoding="ascii").splitlines()
            total, = (line.split() for line in fields if line.startswith("MemTotal:"))
            if total[2:] != ["kB"]:
                return {}
            result.update(total_bytes=int(total[1]) * 1024, boot_ns=time.clock_gettime_ns(time.CLOCK_BOOTTIME))
        elif key == _LOAD and sys.platform in ("linux", "darwin"):
            result["loadavg"] = list(os.getloadavg())
        elif key == _CLOCKS and sys.platform == "linux":
            result.update(tz=os.environ.get("TZ"), offset_s=time.localtime(0).tm_gmtoff)
    except (AttributeError, OSError, ValueError, OverflowError):
        return {}
    return result


_INFO = re.compile(
    r"sysinfo\(\{uptime=([0-9]+), loads=\[([0-9]+), ([0-9]+), ([0-9]+)\], "
    r"totalram=([0-9]+), freeram=([0-9]+), sharedram=[0-9]+, bufferram=[0-9]+, "
    r"totalswap=[0-9]+, freeswap=[0-9]+, procs=[0-9]+, totalhigh=[0-9]+, "
    r"freehigh=[0-9]+, mem_unit=([0-9]+)\}\) += 0"
)
_TIME = re.compile(
    r"clock_gettime\((CLOCK_[A-Z0-9_]+), *\{tv_sec=([0-9]+), tv_nsec=([0-9]{1,9})\}\) += 0"
)


class _SystemInfo(NamedTuple):
    uptime: int
    loads: tuple[int, int, int]
    total: int
    free: int


def _completed_calls(raw: str):
    """Join interleaved strace entries only on the same thread and call name."""
    if not isinstance(raw, str) or not raw.endswith("\n"):
        raise ValueError("missing or incomplete trace")
    pending = {}
    for line in raw[:-1].split("\n"):
        prefix = re.fullmatch(r"([1-9][0-9]*) +(.+)", line)
        if not prefix:
            raise ValueError("missing trace thread")
        tid, call = prefix.groups()
        if call.endswith(" <unfinished ...>"):
            if tid in pending:
                raise ValueError("overlapping calls")
            pending[tid] = call.removesuffix(" <unfinished ...>")
            continue
        resumed = re.fullmatch(r"<\.\.\. ([a-z_]+) resumed> *(.*)", call)
        if resumed:
            start = pending.pop(tid, "")
            if not start.startswith(resumed[1] + "("):
                raise ValueError("unmatched return")
            call = start + resumed[2]
        elif tid in pending:
            raise ValueError("missing return")
        yield int(tid), call
    if pending:
        raise ValueError("incomplete trace")


def _readings(evidence: dict) -> list:
    """Retain the complete sequence of successful queries made by the fixture."""
    readings = []
    for tid, call in _completed_calls(evidence["syscalls"]):
        if tid >= 2**31 or tid in (evidence["pid"], evidence["parent_pid"]):
            raise ValueError("invalid target thread")
        info = _INFO.fullmatch(call)
        timer = _TIME.fullmatch(call)
        parent = re.fullmatch(r"getppid\(\) += ([1-9][0-9]*)", call)
        if info:
            uptime, one, five, fifteen, total, free, unit = map(int, info.groups())
            if not (0 < unit < 2**32 and 0 < free <= total and total * unit < 2**63):
                raise ValueError("invalid memory reading")
            reading = _SystemInfo(uptime, (one, five, fifteen), total * unit, free * unit)
            readings.append((tid, "sysinfo", reading))
        elif parent:
            readings.append((tid, "getppid", int(parent[1])))
        elif timer:
            # Other runtime clocks normally use the vDSO and may fall back to a syscall.
            value = int(timer[2]) * 1_000_000_000 + int(timer[3])
            if timer[1] == "CLOCK_PROCESS_CPUTIME_ID":
                readings.append((tid, "cpu", value))
            elif timer[1] in ("CLOCK_REALTIME", "CLOCK_MONOTONIC"):
                prefix = "wall_" if timer[1] == "CLOCK_REALTIME" else ""
                if not evidence[prefix + "start_ns"] <= value <= evidence[prefix + "end_ns"]:
                    raise ValueError("clock reading outside execution")
            else:
                raise ValueError("unexpected clock")
        else:
            raise ValueError("unrecognized or failed syscall")
    return readings


def _positive(value) -> bool:
    return type(value) is int and 0 < value < 2**63


def _load(stdout: bytes, evidence: dict, first: dict, last: dict) -> bool:
    if evidence["platform"] == "win32":
        return stdout == b"false\n"
    before, after = first["loadavg"], last["loadavg"]
    for sample in (before, after):
        if not (isinstance(sample, list) and len(sample) == 3 and
                all(type(x) is float and math.isfinite(x) and x >= 0 for x in sample)):
            return False
    if evidence["platform"] == "linux":
        (_, kind, info), = _readings(evidence)
        if kind != "sysinfo":
            return False
        values = [n / 65536.0 for n in info.loads]
        if not all(min(a, b) - 0.02 <= v <= max(a, b) + 0.02 for a, b, v in zip(before, after, values)):
            return False
        samples = [values]
    else:
        samples = [before, after]
    # Both shortest-round-trip renderers use the same notation cutoffs. Xray
    # omits the leading zero in a single-digit negative exponent.
    return any(stdout == ("true\n3\n" + "".join(f"{x!r}\n".replace("e-0", "e-") for x in values)).encode()
               for values in samples)


def _system(stdout: bytes, evidence: dict, first: dict, last: dict) -> bool:
    calls = _readings(evidence)
    if ([kind for _, kind, _ in calls] != ["sysinfo", "sysinfo", "sysinfo", "getppid"]
            or len({tid for tid, _, _ in calls}) != 1):
        return False
    memory, available, elapsed, parent = (result for _, _, result in calls)
    total, free, uptime = memory.total, available.free, elapsed.uptime
    start, end = first["boot_ns"], last["boot_ns"]
    # Linux sysinfo rounds time since boot up to the next whole second. The
    # program prints milliseconds.
    return (_positive(start) and _positive(end) and start <= end
            and _positive(first["total_bytes"]) and _positive(last["total_bytes"])
            and first["total_bytes"] == total == available.total == elapsed.total == last["total_bytes"]
            and -(-start // 1_000_000_000) <= memory.uptime <= available.uptime <= uptime
            and uptime <= -(-end // 1_000_000_000)
            and parent == evidence["pid"]
            and stdout == f"{total}\n{free}\n{uptime * 1000}\n{parent}\n".encode())


def _integers(stdout: bytes, count: int) -> list[int]:
    lines = stdout.split(b"\n")
    if len(lines) != count + 1 or lines[-1]:
        raise ValueError("wrong line count")
    values = [int(line) for line in lines[:-1]]
    if any(str(number).encode() != line for number, line in zip(values, lines)):
        raise ValueError("noncanonical integer")
    return values


def _wall(value: int, evidence: dict) -> bool:
    start, end = evidence["wall_start_ns"], evidence["wall_end_ns"]
    return (_positive(start) and _positive(end) and start <= end and value > 0
            and start // 1_000_000 <= value <= end // 1_000_000)


def _clocks(stdout: bytes, evidence: dict, first: dict, last: dict) -> bool:
    ns, us, ms, wall, cpu, offset = _integers(stdout, 6)
    start, end = evidence["start_ns"], evidence["end_ns"]
    (_, kind, cpu_ns), = _readings(evidence)
    seconds = first["offset_s"]
    return (kind == "cpu" and 0 <= cpu_ns < 2**63 and cpu_ns == cpu
            and _positive(start) and _positive(end) and start <= ns
            and ns // 1000 <= us and us // 1000 <= ms <= end // 1_000_000
            and ns <= end and us <= end // 1000 and _wall(wall, evidence)
            and (first["tz"] is None or isinstance(first["tz"], str)) and first["tz"] == last["tz"]
            and type(seconds) is int and type(last["offset_s"]) is int and seconds == last["offset_s"]
            and -86400 <= seconds <= 86400 and offset == seconds * 1000)


def matches(key: str, stdout: bytes, evidence: dict) -> bool:
    """Verify the entire stream without consulting the machine replaying it."""
    if (not isinstance(key, str) or key not in PROGRAMS or not isinstance(stdout, bytes)
            or not isinstance(evidence, dict)):
        return False
    try:
        pid, parent = evidence["pid"], evidence["parent_pid"]
        first, last = evidence["before"], evidence["after"]
        platform = evidence["platform"]
        if (platform not in ("linux", "darwin", "win32") or not _positive(pid) or not _positive(parent)
                or pid == parent or not all(isinstance(s, dict) and _positive(s["observer_pid"])
                                            and s["observer_pid"] == parent for s in (first, last))):
            return False
        if key == _PID:
            return stdout == f"{pid}\n".encode()
        if key == _TEMP:
            root = evidence["tmpdir"]
            return (isinstance(root, str) and bool(root) and not any(c in root for c in "\0\r\n")
                    and stdout == root.encode("utf-8") + b"\n")
        if key in _CWD:
            # The runner puts its temporary directory in the working directory.
            root, _, name = evidence["tmpdir"].rpartition("\\" if platform == "win32" else "/")
            return bool(root and name) and not any(c in root for c in "\0\r\n") and stdout == root.encode("utf-8") + b"\n"
        if key in _NOW:
            return _wall(_integers(stdout, 1)[0], evidence)
        if key == _LOAD:
            return _load(stdout, evidence, first, last)
        if platform == "linux" and key == _SYSTEM:
            return _system(stdout, evidence, first, last)
        if platform == "linux" and key == _CLOCKS:
            return _clocks(stdout, evidence, first, last)
    except (AttributeError, KeyError, ValueError, TypeError, OverflowError):
        return False
    return False
