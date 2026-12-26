"""Bind reviewed dynamic results to the original command, raw streams and host observations."""
from __future__ import annotations

import base64
import ctypes
import hashlib
import os
from pathlib import Path, PurePosixPath, PureWindowsPath
import sys
import time

import acceptance_host as host
import acceptance_parallel as parallel
import acceptance_timing as timing

_RULES = {name: module for module in (host, parallel, timing) for name in module.PROGRAMS}
_EMPTY = hashlib.sha256(b"").hexdigest()


def _wall_ns() -> int:
    if os.name != "nt":
        return time.time_ns()
    # Older Python builds use a coarse FILETIME clock on Windows.
    stamp = ctypes.c_uint64()
    ctypes.windll.kernel32.GetSystemTimePreciseAsFileTime(ctypes.byref(stamp))
    return (stamp.value - 116444736000000000) * 100


def require_inventory(programs: list[dict]) -> None:
    """The revision that holds these rules has to hold exactly the programs they were written for."""
    rows = {row["id"]: row for row in programs if row["id"] in _RULES}
    missing = _RULES.keys() - rows.keys()
    if missing:
        raise ValueError(f"missing reviewed programs: {sorted(missing)}")
    for key, row in rows.items():
        if not reviewed(row):
            raise ValueError(f"{key}: input differs from the reviewed program")


def reviewed(row: dict) -> bool:
    """Whether a rule was written for exactly this input.

    An earlier revision may hold another version of the program. No rule here can
    judge that one, so it counts as an ordinary program whose input changed.
    """
    key = row["id"]
    if key not in _RULES:
        return False
    group = "negative" if key.startswith("tests/compile_errors/") else "source"
    return not (row["path"] != key or row["group"] != group or row["sha256"] != _RULES[key].PROGRAMS[key]
                or row["args"] != [] or row["stdin"] is not None or row["stdin_sha256"] != _EMPTY
                or row.get("test") is True or row.get("has_tests") or row.get("text") is not None
                or row["fixed_ids"] or row["smoke_ids"] or row.get("oracle") is not None
                or row.get("exclusive") is not False or row.get("workers", 2) != 2)


def vm_limit(key: str, seconds: float) -> float:
    """Four successful runs are required, so a slow machine must be able to finish them."""
    return max(seconds, timing.VM_SECONDS.get(key, 0))


def _command(key, platform, argv, trace):
    if key in host.TRACED and platform == "linux":
        return ["/usr/bin/strace", "-f", "-qq", "-v", "-e", "trace=sysinfo,clock_gettime,getppid",
                "-o", str(trace), "--", *argv]
    return argv


def _snapshot(key):
    return host.snapshot(key) if key in host.PROGRAMS else {}


def observe(key: str, stage: str, argv: list[str], temp: Path, evidence: dict, run, **kwargs):
    """Keep a single bounded invocation. The observer never reads the program's output."""
    trace = temp.parent.parent / (stage + ".syscalls")
    command = _command(key, sys.platform, argv, trace)
    evidence.update(program=key, stage=stage, tmpdir=str(temp), command=command,
                    platform=sys.platform, parent_pid=os.getpid(), pid=None, before=_snapshot(key))
    evidence["wall_start_ns"] = _wall_ns()
    evidence["start_ns"] = time.perf_counter_ns()
    try:
        return run(command, on_started=lambda pid: evidence.update(pid=pid), **kwargs)
    finally:
        evidence["end_ns"] = time.perf_counter_ns()
        evidence["wall_end_ns"] = _wall_ns()
        evidence["after"] = _snapshot(key)
        if command != argv and trace.is_file():
            evidence["syscalls"] = trace.read_bytes().decode("ascii")


def raw_streams(record: dict) -> dict[str, bytes]:
    raw = {}
    for channel in ("stdout", "stderr"):
        encoded = record[channel + "_base64"]
        data = base64.b64decode(encoded, validate=True)
        if (base64.b64encode(data).decode("ascii") != encoded
                or hashlib.sha256(data).hexdigest() != record[channel + "_sha256"]
                or len(data) != record[channel + "_bytes"]):
            raise ValueError(f"stale trace {channel}")
        raw[channel] = data
    return raw


def matches(key: str, stage: str, record: dict) -> bool:
    raw = raw_streams(record)
    sample = record["observation"]
    platform = sample["platform"]
    path = PureWindowsPath if platform == "win32" else PurePosixPath
    temp = path(sample["tmpdir"])
    trace = temp.parent.parent / (stage + ".syscalls")
    if (sample["program"] != key or sample["stage"] != stage or platform not in {"linux", "win32", "darwin"}
            or not temp.is_absolute() or ".." in temp.parts or temp.parts[-2:] != ("cwd", "tmp")
            or str(temp) != sample["tmpdir"]
            or sample["command"] != _command(key, platform, record["argv"], trace)
            or not all(type(sample[k]) is int and sample[k] > 0 for k in
                       ("parent_pid", "pid", "start_ns", "end_ns", "wall_start_ns", "wall_end_ns"))
            or sample["parent_pid"] == sample["pid"]
            or type(record["seconds"]) not in (int, float)
            or not 0 < sample["end_ns"] - sample["start_ns"] <= round(record["seconds"] * 1_000_000_000)
            or sample["wall_start_ns"] >= sample["wall_end_ns"]
            or not all(isinstance(sample[k], dict) for k in ("before", "after"))):
        raise ValueError(f"{key}: invalid {stage} execution evidence")
    return (record["exit_code"] == 0 and not raw["stderr"] and not record["first_diagnostic"]
            and "sanitizer" not in record and _RULES[key].matches(key, raw["stdout"], sample))


def validate_pair(row: dict, target: str | None = None) -> None:
    """Reject evidence copied across engines, invocation directories or host platforms."""
    key = row["id"]
    vm = row["vm"]["observation"]
    platform = vm["platform"]
    path = PureWindowsPath if platform == "win32" else PurePosixPath
    if target and not target.startswith({"linux": "linux-", "win32": "windows-", "darwin": "macos-"}[platform]):
        raise ValueError(f"{key}: wrong observation platform")
    output = path(row["build"]["argv"][4])
    base = output.parent.parent
    compiler, action, source = row["check"]["argv"]
    if (not path(compiler).is_absolute() or not path(source).is_absolute()
            or not path(source).as_posix().endswith("/" + key) or action != "check"
            or row["vm"]["argv"] != [compiler, "run", source]
            or row["build"]["argv"] != [compiler, "build", source, "-o", str(output)]
            or not base.name.startswith("xa-") or not output.parent.name.startswith("link-")
            or output.name != ("program.exe" if platform == "win32" else "program")
            or path(vm["tmpdir"]) != base / "cwd" / "tmp"):
        raise ValueError(f"{key}: wrong observed working directory")
    if row["build"]["status"] == "pass":
        native = row["native"]["observation"]
        if (row["native"]["argv"] != [str(output)]
                or any(vm[k] != native[k] for k in ("tmpdir", "platform", "parent_pid"))
                or vm["pid"] == native["pid"] or vm["end_ns"] > native["start_ns"]
                or vm["wall_end_ns"] > native["wall_start_ns"]):
            raise ValueError(f"{key}: incompatible execution records")


def independent(old: dict, new: dict) -> bool:
    """A relabelled directory cannot turn one recorded run into a second execution."""
    first, last = old["vm"]["observation"], new["vm"]["observation"]
    path = PureWindowsPath if first["platform"] == "win32" else PurePosixPath
    if first["platform"] != last["platform"] or path(first["tmpdir"]) == path(last["tmpdir"]):
        return False
    runs = [row[stage]["observation"] for row in (old, new) for stage in ("vm", "native")]
    # Hosts can reuse process IDs. Finishing times cannot establish a new launch.
    return (len({(run["pid"], run["wall_start_ns"]) for run in runs}) == 4
            and len({(run["parent_pid"], run["pid"], run["start_ns"]) for run in runs}) == 4)
