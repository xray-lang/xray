"""Record the CPU ceiling shared by the benchmark's child processes."""

import ctypes
import os
import platform
import subprocess
from pathlib import Path


def linux_cpu_limits():
    # A leaf can be unlimited while an ancestor throttles the whole subtree.
    memberships = {}
    for line in Path("/proc/self/cgroup").read_text().splitlines():
        _, controllers, relative = line.split(":", 2)
        for controller in controllers.split(","):
            memberships[controller] = relative
    limits = {}
    for line in Path("/proc/self/mountinfo").read_text().splitlines():
        mount, fs = line.split(" - ", 1)
        kind, _, options = fs.split()[:3]
        if kind == "cgroup2":
            controller = ""
        elif kind == "cgroup" and "cpu" in options.split(","):
            controller = "cpu"
        else:
            continue
        if controller not in memberships:
            continue
        root, point = (Path(p.replace(r"\040", " ")) for p in mount.split()[3:5])
        membership = Path(memberships[controller])
        try:
            relative = membership.relative_to(root)
        except ValueError:
            relative = Path(str(membership).lstrip("/"))
        # A cgroup namespace may expose only the subtree at the mount point.
        current = (point / relative).resolve()
        filename = "cpu.max" if not controller else "cpu.cfs_quota_us"
        if point not in (current, *current.parents) or not (current / filename).exists():
            current = point
        while True:
            path = current / filename
            if path.is_file():
                raw = path.read_text().strip().split()
                if controller:
                    raw.append((current / "cpu.cfs_period_us").read_text().strip())
                limits[str(path)] = None if raw[0] in ("max", "-1") else int(raw[0]) / int(raw[1])
            if current == point:
                break
            current = current.parent
    return limits


def host_capacity(affinity_count):
    report = {"system": platform.platform(), "arch": platform.machine(), "logical_cpus": os.cpu_count()}
    ceiling = report["logical_cpus"]
    if hasattr(os, "sched_getaffinity"):
        allowed = sorted(os.sched_getaffinity(0))
        report["initial_affinity"] = allowed
        if affinity_count is not None:
            if not 1 <= affinity_count <= len(allowed):
                raise ValueError("requested CPU affinity exceeds the initial mask")
            os.sched_setaffinity(0, allowed[:affinity_count])
        report["applied_affinity"] = sorted(os.sched_getaffinity(0))
        ceiling = len(report["applied_affinity"])
        limits = linux_cpu_limits()
        report["cgroup_cpu_quotas"] = limits
        ceiling = min([ceiling] + [n for n in limits.values() if n is not None])
    elif affinity_count is not None:
        raise ValueError("--affinity-cpus requires Linux sched_setaffinity")
    elif platform.system() == "Darwin":
        ceiling = int(subprocess.check_output(["sysctl", "-n", "hw.activecpu"], text=True))
        report["active_logical_cpus"] = ceiling
        report["cpu_quota"] = "no cgroup CPU quota on macOS"
    elif os.name == "nt":
        kernel = ctypes.windll.kernel32
        proc = ctypes.c_void_p(-1)
        allowed, system = ctypes.c_size_t(), ctypes.c_size_t()
        if not kernel.GetProcessAffinityMask(proc, ctypes.byref(allowed), ctypes.byref(system)):
            raise ctypes.WinError()
        ceiling = bin(allowed.value).count("1")
        report["process_affinity_mask"] = hex(allowed.value)
        in_job = ctypes.c_int()
        if not kernel.IsProcessInJob(proc, None, ctypes.byref(in_job)):
            raise ctypes.WinError()
        report["in_job"] = bool(in_job.value)
        if in_job.value:
            rate = (ctypes.c_uint32 * 2)()
            if not kernel.QueryInformationJobObject(None, 15, rate, ctypes.sizeof(rate), None):
                report["job_cpu_rate"] = "unavailable"
                ceiling = None
            else:
                flags, value = rate
                report["job_cpu_rate_flags"] = flags
                report["job_cpu_rate_value"] = value
                if flags & 1 and flags & (4 | 16):
                    max_rate = value >> 16 if flags & 16 else value
                    ceiling = min(ceiling, report["logical_cpus"] * max_rate / 10000)
    report["visible_cpu_ceiling"] = ceiling
    return report
