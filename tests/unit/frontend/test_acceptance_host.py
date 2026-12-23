"""Exercise host output replay without consulting a live Linux system."""

import hashlib
import json
import os
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest
from unittest.mock import call, patch

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "scripts"))
import acceptance_host as host


NOW = ("tests/aot/filetests/link/runtime_time_symbol.xr", "tests/fixtures/canonical_run/time_now.xr")
TEMP = "tests/fixtures/lir_cli/host_environment/temp_root.xr"
CWD = "tests/fixtures/lir_cli/host_environment/lost_directory.xr"
REAL = "tests/aot/filetests/link/no_alloc_io_module_reject.xr"
LOAD = "tests/fixtures/lir_cli/target_platform/loadavg.xr"
PID = "tests/fixtures/lir_cli/target_platform/self_pid.xr"
SYSTEM = "tests/fixtures/lir_cli/target_platform/system_scalar.xr"
CLOCKS = "tests/fixtures/xir_time/clocks.xr"


def info(free=61, loads="16384, 65536, 81920", unit=1024, uptime=101):
    return (f"307   sysinfo({{uptime={uptime}, loads=[{loads}], totalram=256, freeram={free}, "
            "sharedram=0, bufferram=0, totalswap=0, freeswap=0, procs=88, totalhigh=0, "
            f"freehigh=0, mem_unit={unit}}}) = 0\n")


PARENT = "307   getppid()                         = 201\n"
CPU = "307   clock_gettime(CLOCK_PROCESS_CPUTIME_ID, {tv_sec=1, tv_nsec=32999999}) = 0\n"
OTHER = "310   clock_gettime(CLOCK_MONOTONIC, {tv_sec=8, tv_nsec=166666}) = 0\n"
SYSTEM_TRACE = info(free=62) + info(free=61) + info(free=60, uptime=102) + PARENT
OUTPUTS = {
    NOW[0]: b"1700000000000\n", NOW[1]: b"1700000000001\n",
    PID: b"201\n", TEMP: "/tmp/路径 1/cwd/tmp\n".encode(),
    CWD: "/tmp/路径 1/cwd\n".encode(), REAL: "/tmp/路径 1/cwd\n".encode(),
    SYSTEM: b"262144\n62464\n102000\n201\n",
    LOAD: b"true\n3\n0.25\n1.0\n1.25\n",
    CLOCKS: b"8000166666\n8000167\n8001\n1700000000000\n1032999999\n-1859000\n",
}


def observation(key):
    first, last = dict(observer_pid=101), dict(observer_pid=101)
    data = dict(pid=201, parent_pid=101, platform="linux", tmpdir="/tmp/路径 1/cwd/tmp",
                wall_start_ns=1_700_000_000_000_999_999, wall_end_ns=1_700_000_000_001_000_000,
                start_ns=8_000_166_666, end_ns=8_001_000_001, before=first, after=last)
    if key == SYSTEM:
        first.update(total_bytes=262144, boot_ns=100_999_999_999)
        last.update(total_bytes=262144, boot_ns=101_000_000_001)
        data["syscalls"] = SYSTEM_TRACE
    elif key == CLOCKS:
        for sample in first, last:
            sample.update(offset_s=-1859, tz=None)
        data["syscalls"] = CPU
    elif key == LOAD:
        first.update(loadavg=[0.25, 1.0, 1.25])
        last.update(loadavg=[0.375, 1.125, 1.25])
        data["syscalls"] = info()
    return data


class HostOutputs(unittest.TestCase):
    def test_exact_reviewed_sources(self):
        self.assertEqual(host.PROGRAMS, {key: hashlib.sha256((ROOT / key).read_bytes()).hexdigest()
                                         for key in OUTPUTS})
        self.assertEqual(host.TRACED, {LOAD, SYSTEM, CLOCKS})

    def test_every_program_requires_exact_complete_lines_and_the_same_observer(self):
        for key, stream in OUTPUTS.items():
            evidence = json.loads(json.dumps(observation(key)))
            self.assertTrue(host.matches(key, stream, evidence), key)
            for broken in (b"", stream[:-1], stream + b"\n", b" " + stream, stream + b"\0", stream * 2,
                           stream.replace(b"\n", b"\r\n"), b"\xff" + stream, stream.decode(), bytearray(stream)):
                self.assertFalse(host.matches(key, broken, evidence), (key, broken))
            for field in ("before", "after", "pid", "parent_pid", "platform"):
                self.assertFalse(host.matches(key, stream, dict(evidence, **{field: None})), (key, field))
            evidence["after"]["observer_pid"] = 201
            self.assertFalse(host.matches(key, stream, evidence))
        for unknown in (None, [], "./" + PID, "test"):
            self.assertFalse(host.matches(unknown, OUTPUTS[PID], observation(PID)))

    def test_pid_and_directory_come_from_the_same_command(self):
        for bad in (b"1\n", b"101\n", b"0201\n", b"+201\n", b"202\n"):
            self.assertFalse(host.matches(PID, bad, observation(PID)))
        self.assertFalse(host.matches(PID, b"1\n", dict(observation(PID), pid=True)))
        self.assertFalse(host.matches(TEMP, b"/tmp\n", observation(TEMP)))
        for path in ("", "/tmp/\0", "/tmp\nother", "/tmp/\r"):
            self.assertFalse(host.matches(TEMP, path.encode() + b"\n", dict(observation(TEMP), tmpdir=path)))
        for path in ("", "tmp", "/tmp", "/tmp/\0/tmp", "/a\nb/tmp"):
            root = path.rpartition("/")[0]
            for key in (CWD, REAL):
                self.assertFalse(host.matches(key, root.encode() + b"\n", dict(observation(key), tmpdir=path)), path)
        for key in (CWD, REAL):
            self.assertFalse(host.matches(key, OUTPUTS[TEMP], observation(key)))
        self.assertTrue(host.matches(CWD, b"C:\\w\\cwd\n",
                                     dict(observation(CWD), platform="win32", tmpdir="C:\\w\\cwd\\tmp")))

    def test_wall_clock_uses_floor_of_both_boundaries(self):
        for key in NOW:
            data = observation(key)
            for value in (1_700_000_000_000, 1_700_000_000_001):
                self.assertTrue(host.matches(key, f"{value}\n".encode(), data))
            for raw in (b"1699999999999\n", b"1700000000002\n", b"+1700000000000\n", b"01700000000000\n"):
                self.assertFalse(host.matches(key, raw, data))
            for invalid in (True, None, data["wall_start_ns"] - 1, float(data["wall_end_ns"])):
                self.assertFalse(host.matches(key, OUTPUTS[key], dict(data, wall_end_ns=invalid)))

    def test_system_reads_each_corresponding_call_and_unit(self):
        data = observation(SYSTEM)
        for index, wrong in enumerate((b"256", b"63488", b"101000", b"101")):
            fields = OUTPUTS[SYSTEM].split(b"\n")
            fields[index] = wrong
            self.assertFalse(host.matches(SYSTEM, b"\n".join(fields), data))
        for source, change in ((b"62464", b"61"), (b"62464", b"61440"), (b"102000", b"102"),
                               (b"102000", b"102.0"), (b"102000", b"102001")):
            self.assertFalse(host.matches(SYSTEM, OUTPUTS[SYSTEM].replace(source, change), data))
        for one, two, three in ((info(), info(unit=0), info()), (info(), info(free=257), info()),
                                (info(), info(), info(uptime=103)), (info(), info(unit=1), info())):
            self.assertFalse(host.matches(SYSTEM, OUTPUTS[SYSTEM], dict(data, syscalls=one + two + three + PARENT)))
        for bad in (SYSTEM_TRACE.replace("307   getppid", "310   getppid"), SYSTEM_TRACE.replace("= 201", "= 101"),
                    info() + PARENT, SYSTEM_TRACE + info(), PARENT + SYSTEM_TRACE[:-len(PARENT)]):
            self.assertFalse(host.matches(SYSTEM, OUTPUTS[SYSTEM], dict(data, syscalls=bad)))
        for field, bad in (("total_bytes", 262143), ("boot_ns", 100_999_999_999), ("boot_ns", True)):
            self.assertFalse(host.matches(SYSTEM, OUTPUTS[SYSTEM],
                                          dict(data, after=dict(data["after"], **{field: bad}))))

    def test_load_requires_the_real_three_values_even_inside_the_host_window(self):
        data = observation(LOAD)
        for bad in (b"false\n", b"true\n2\n0.25\n1.0\n", b"true\n3\n0.25\n1.125\n1.25\n",
                    b"true\n3\n0.375\n1.125\n1.25\n", b"true\n3\n0.25\n1\n1.25\n",
                    b"true\n3\n0.25\n1.0\n1.250\n", b"true\n3\nnan\n1.0\n1.25\n"):
            self.assertFalse(host.matches(LOAD, bad, data))
        for sample in ([], [True, 1.0, 1.25], [-0.5, 1.0, 1.25], [float("nan"), 1.0, 1.25],
                       [float("inf"), 1.0, 1.25], [0.4, 1.0, 1.25]):
            data["before"]["loadavg"] = sample
            self.assertFalse(host.matches(LOAD, OUTPUTS[LOAD], data))
        windows = dict(observation(PID), platform="win32")
        self.assertTrue(host.matches(LOAD, b"false\n", windows))
        self.assertFalse(host.matches(LOAD, OUTPUTS[LOAD], windows))

    def test_clocks_check_order_scaling_epoch_timezone_and_the_actual_child_cpu(self):
        data = observation(CLOCKS)
        for index, wrong in enumerate(((8000166665, 8001000002, 8000999000), (8000165, 8001001),
                                       (7999, 8002), (1699999999999, 1700000000002), (1032999998, 1033000000), (-1860000, -30))):
            for replacement in wrong:
                lines = OUTPUTS[CLOCKS].split(b"\n")
                lines[index] = str(replacement).encode()
                self.assertFalse(host.matches(CLOCKS, b"\n".join(lines), data))
        for name, bad in (("offset_s", 0), ("tz", "UTC"), ("offset_s", -1859.0)):
            self.assertFalse(host.matches(CLOCKS, OUTPUTS[CLOCKS], dict(data, after=dict(data["after"], **{name: bad}))))
        zero = dict(data, syscalls=CPU.replace("tv_sec=1, tv_nsec=32999999", "tv_sec=0, tv_nsec=500000"))
        self.assertTrue(host.matches(CLOCKS, OUTPUTS[CLOCKS].replace(b"1032999999", b"500000"), zero))

    def test_trace_thread_ids_and_runtime_clock_bounds(self):
        realtime = OTHER.replace("MONOTONIC", "REALTIME").replace(
            "tv_sec=8, tv_nsec=166666", "tv_sec=1700000000, tv_nsec=999999")
        for key in (LOAD, SYSTEM, CLOCKS):
            data = observation(key)
            trace = data["syscalls"]
            self.assertTrue(host.matches(key, OUTPUTS[key], dict(data, syscalls=OTHER + realtime + trace)))
            for bad in (trace.replace("307   ", "2147483648   "),
                        OTHER.replace("tv_sec=8", "tv_sec=9") + trace,
                        OTHER.replace("166666", "166665") + trace,
                        realtime.replace("999999", "1000001") + trace,
                        realtime.replace("999999", "999998") + trace):
                with self.subTest(key=key, trace=bad):
                    self.assertFalse(host.matches(key, OUTPUTS[key], dict(data, syscalls=bad)))

    def test_trace_pairing_is_per_thread_and_requires_success(self):
        load = info().replace("sysinfo(", "sysinfo( <unfinished ...>\n" + OTHER + "307   <... sysinfo resumed>")
        self.assertTrue(host.matches(LOAD, OUTPUTS[LOAD], dict(observation(LOAD), syscalls=load)))
        for bad in (load.replace("307   <", "310   <"), load.replace("sysinfo resumed", "getppid resumed")):
            self.assertFalse(host.matches(LOAD, OUTPUTS[LOAD], dict(observation(LOAD), syscalls=bad)))
        start = "307   clock_gettime(CLOCK_PROCESS_CPUTIME_ID,  <unfinished ...>\n"
        end = "307   <... clock_gettime resumed>{tv_sec=1, tv_nsec=32999999}) = 0\n"
        data = observation(CLOCKS)
        self.assertTrue(host.matches(CLOCKS, OUTPUTS[CLOCKS], dict(data, syscalls=start + OTHER + end)))
        for bad in (start, end, start + CPU + end, start + end.replace("307", "310"), CPU + start,
                    start + end.replace("clock_gettime", "sysinfo"), CPU.replace("32999999", "1000000000"),
                    CPU.replace("CLOCK_PROCESS_CPUTIME_ID", "CLOCK_THREAD_CPUTIME_ID"), CPU.replace("307", "201")):
            self.assertFalse(host.matches(CLOCKS, OUTPUTS[CLOCKS], dict(data, syscalls=bad)), bad)
        for key in host.TRACED:
            trace = observation(key).pop("syscalls")
            for bad in (None, "", 1, trace[:-1], trace + trace, trace.replace("= 0", "= -1"),
                        trace.replace("307   ", ""), trace + "307   unknown() = 0\n"):
                self.assertFalse(host.matches(key, OUTPUTS[key], dict(observation(key), syscalls=bad)))

    def test_snapshot_captures_only_the_relevant_independent_values(self):
        with (patch.object(sys, "platform", "linux"), patch.object(os, "getpid", return_value=101),
              patch.object(Path, "read_text", autospec=True, return_value="MemTotal: 256 kB\nMemFree: 64 kB\n") as read,
              patch.object(host.time, "CLOCK_BOOTTIME", 7, create=True),
              patch.object(host.time, "clock_gettime_ns", return_value=100_999_999_999, create=True),
              patch.object(os, "getloadavg", return_value=(0.25, 1.0, 1.25), create=True),
              patch.object(host.time, "localtime", return_value=SimpleNamespace(tm_gmtoff=-1859)),
              patch.dict(os.environ, {"UNRELATED": "unused"}, clear=True)):
            for key in OUTPUTS:
                self.assertEqual(host.snapshot(key), observation(key)["before"])
            self.assertEqual(read.call_args_list, [call(Path("/proc/meminfo"), encoding="ascii")])
            for error in (OSError("unavailable"), UnicodeDecodeError("ascii", b"\xff", 0, 1, "invalid byte")):
                with self.subTest(error=error):
                    read.side_effect = error
                    self.assertFalse(host.snapshot(SYSTEM))


if __name__ == "__main__":
    unittest.main()
