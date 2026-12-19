"""Report Linux CPU usage over an isolated, serial command interval."""
from __future__ import annotations

import json
from pathlib import Path
import sys


STAT = Path("/sys/fs/cgroup/cpu.stat")
COUNTERS = ("usage_usec", "nr_periods", "nr_throttled", "throttled_usec")
# Log fast completions as well as slow ones for the known timeout cases.
WATCH = {
    "bench/native/coro/call_abi/product_stored.xr",
    "tests/benchmarks/aot_c90/runtime/string_eq_hash.xr",
    "tests/compile_errors/generics/e0388_mono_breadth_budget.xr",
}


def snapshot() -> dict[str, int]:
    import resource

    cpu = dict(line.split() for line in STAT.read_text(encoding="ascii").splitlines())
    children = resource.getrusage(resource.RUSAGE_CHILDREN)
    return dict(child_user_us=round(children.ru_utime * 1_000_000),
                child_system_us=round(children.ru_stime * 1_000_000),
                **{key: int(cpu[key]) for key in COUNTERS})


def start(jobs: int) -> dict[str, int] | None:
    # Both counters include other tasks if several commands share this runner.
    if jobs != 1 or sys.platform != "linux" or not STAT.is_file():
        return None
    try:
        return snapshot()
    except (KeyError, OSError):
        # Outside a container the CPU controller may be unavailable.
        return None


def interval(before: dict[str, int] | None) -> dict[str, int] | None:
    if before is None:
        return None
    after = snapshot()
    delta = {name: after[name] - value for name, value in before.items()}
    if any(value < 0 for value in delta.values()):
        raise ValueError("CPU counter decreased during a command")
    return delta


def report(delta: dict[str, int] | None, key: str, stage: str, status: str, wall_ns: int) -> None:
    if delta is None or (wall_ns < 1_000_000_000 and status != "timeout" and key not in WATCH):
        return
    # The cgroup includes the observer. Reaped child times are a separate accounting scope.
    print("XRAY_USAGE " + json.dumps(dict(key=key, stage=stage, status=status, wall_ns=wall_ns,
                                          **delta), sort_keys=True), file=sys.stderr, flush=True)


def check_limits() -> None:
    """Verify the effective cgroup v2 settings inside each CI measurement container."""
    limits = {name: STAT.with_name(name).read_text(encoding="ascii").strip()
              for name in ("cpu.max", "memory.max", "memory.swap.max", "pids.max")}
    print("XRAY_LIMITS " + json.dumps(dict(limits=limits, initial=snapshot()), sort_keys=True), flush=True)
    quota, period = map(int, limits["cpu.max"].split())
    if (period <= 0 or quota != 4 * period or int(limits["memory.max"]) != 8 * 1024**3
            or limits["memory.swap.max"] != "0" or limits["pids.max"] != "256"):
        raise ValueError("unexpected acceptance container limits")
