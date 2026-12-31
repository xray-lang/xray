"""proc tests: bytes by default, timeouts return rather than raise, check=True
raises with full context. Uses the test's own interpreter as the child.
"""

import contextlib
import io
import os
import re
import sys
import time
import unittest
from unittest import mock

from _support import bootstrap_xraytest

bootstrap_xraytest()
from xraytest import platform, proc  # noqa: E402

PY = sys.executable


def _windows_process_is_running(pid: int) -> bool:
    """Return whether an owned child PID still has a live process handle."""
    import ctypes
    from ctypes import wintypes

    synchronize = 0x00100000
    wait_timeout = 0x00000102
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    kernel32.OpenProcess.restype = wintypes.HANDLE
    kernel32.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    kernel32.WaitForSingleObject.restype = wintypes.DWORD
    kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    kernel32.CloseHandle.restype = wintypes.BOOL

    handle = kernel32.OpenProcess(synchronize, False, pid)
    if not handle:
        return False
    try:
        return kernel32.WaitForSingleObject(handle, 0) == wait_timeout
    finally:
        kernel32.CloseHandle(handle)


class RunTest(unittest.TestCase):
    def test_captures_stdout_as_bytes(self):
        r = proc.run([PY, "-c", "import sys; sys.stdout.write('hi')"])
        self.assertTrue(r.ok)
        self.assertEqual(r.stdout, b"hi")
        self.assertIsInstance(r.stdout, bytes)

    def test_nonzero_exit_is_not_ok_but_does_not_raise(self):
        r = proc.run([PY, "-c", "import sys; sys.exit(3)"])
        self.assertFalse(r.ok)
        self.assertEqual(r.returncode, 3)

    def test_stdin_is_passed_through(self):
        r = proc.run(
            [PY, "-c", "import sys; sys.stdout.write(sys.stdin.read())"],
            stdin=b"echoed",
        )
        self.assertEqual(r.stdout, b"echoed")

    def test_an_instrumented_build_stretches_the_limit(self):
        script = [PY, "-c", "import time; time.sleep(1)"]
        with mock.patch.dict(os.environ, XRAY_TEST_TIMEOUT_SCALE="100"):
            self.assertTrue(proc.run(script, timeout=0.3).ok)
            self.assertEqual(proc.run_passthrough(script, timeout=0.3), 0)

    def test_check_raises_command_error_on_failure(self):
        with self.assertRaises(proc.CommandError):
            proc.run([PY, "-c", "import sys; sys.exit(1)"], check=True)

    def test_check_passes_through_on_success(self):
        r = proc.run([PY, "-c", "pass"], check=True)
        self.assertTrue(r.ok)

    def test_decode_helpers_only_when_asked(self):
        r = proc.run([PY, "-c", "import sys; sys.stdout.write('text')"])
        self.assertEqual(r.stdout_text(), "text")


class EnvTimeoutTest(unittest.TestCase):
    def test_a_number_replaces_the_default_and_zero_removes_the_limit(self):
        for value, limit in ((None, 120.0), ("0", None), ("45", 45.0), ("notanumber", 120.0)):
            with self.subTest(value=value), mock.patch.dict(os.environ, {"XT_TO": value} if value else {}):
                self.assertEqual(platform.env_timeout("XT_TO", 120), limit)


# Looking at the threads of a command first takes as long as the host's debugger does.
@mock.patch.object(proc, "_report_hang", new=mock.Mock())
class TimeoutTest(unittest.TestCase):
    def test_timeout_kills_child_process_tree(self):
        # The child spawns a grandchild that inherits both capture pipes. The
        # timeout must kill the complete tree, preserve output already written,
        # and return without waiting for the grandchild to close those pipes.
        code = (
            "import subprocess, sys, time; "
            "child = subprocess.Popen([sys.executable, '-c', "
            "'import time; time.sleep(30)']); "
            "print(f'child_pid={child.pid};stdout=ready', flush=True); "
            "print('stderr=ready', file=sys.stderr, flush=True); "
            "time.sleep(30)"
        )
        start = time.monotonic()
        argv = [sys.executable, "-c", code]
        r = proc.run(argv, timeout=0.5)
        elapsed = time.monotonic() - start
        self.assertEqual(r.argv, tuple(argv))
        self.assertTrue(r.timed_out)
        self.assertFalse(r.ok)
        self.assertNotEqual(r.returncode, 0)
        self.assertEqual(len(r.stdout.splitlines()), 1)
        self.assertRegex(r.stdout.strip(), rb"^child_pid=\d+;stdout=ready$")
        self.assertEqual(r.stderr.splitlines(), [b"stderr=ready"])
        self.assertLess(elapsed, 10)
        child_pid = int(re.search(rb"child_pid=(\d+)", r.stdout).group(1))
        if os.name == "nt":
            self.assertFalse(_windows_process_is_running(child_pid))


class MissingExecutableTest(unittest.TestCase):
    """A missing tool is a red verdict, not a traceback.

    Runners call proc.run for tools that a partial build may not have produced.
    Raising there aborts the runner mid-report; the shell predecessors printed
    one line and carried a 127, so that is what callers are written against.
    """

    def test_missing_binary_reports_127(self):
        result = proc.run(["/nonexistent/xray_tool_that_is_absent"])
        self.assertEqual(result.returncode, 127)
        self.assertFalse(result.ok)
        self.assertIn("xray_tool_that_is_absent", result.stderr.decode())
        self.assertFalse(result.timed_out)

    def test_missing_binary_with_check_raises_command_error(self):
        with self.assertRaises(proc.CommandError):
            proc.run(["/nonexistent/xray_tool_that_is_absent"], check=True)


@unittest.skipIf(sys.platform not in ("darwin", "linux"), "thread stacks need a POSIX host")
class HangReportTest(unittest.TestCase):
    """A timed-out command tells where it was before it is killed."""

    def _timeout(self, runner, script, timeout):
        report = io.StringIO()
        with contextlib.redirect_stderr(report):
            result = runner([PY, "-c", script], timeout=timeout)
        return result, report.getvalue()

    def test_names_every_thread_of_the_command_and_its_child(self):
        child = "import os,time;print(os.getpid(),flush=True);time.sleep(60)"
        script = (
            "import subprocess,sys,threading,time\n"
            f"child=subprocess.Popen([sys.executable,'-c',{child!r}],stdout=subprocess.PIPE,text=True)\n"
            "other=threading.Thread(target=time.sleep,args=(60,),daemon=True);other.start()\n"
            "print(threading.get_native_id(),other.native_id,child.stdout.readline().strip(),flush=True)\n"
            "time.sleep(60)")
        result, report = self._timeout(proc.run, script, 3)
        self.assertTrue(result.timed_out)
        self.assertEqual(result.stderr, b"")
        main, other, nested = result.stdout.decode().split()
        stacks, nested_stacks = report.split(f"---- threads of {nested} ")
        self.assertIn(main, stacks.split("---- threads of ", 1)[1])
        self.assertIn(other, stacks)
        self.assertIn("thread", nested_stacks.lower())
        self.assertTrue(report.endswith("---- end of threads\n"))

    def test_says_that_only_a_leftover_process_holds_the_output(self):
        script = "import subprocess,sys;subprocess.Popen([sys.executable,'-c','import time;time.sleep(60)'])"
        result, report = self._timeout(proc.run, script, 2)
        self.assertTrue(result.timed_out)
        self.assertIn("the command has exited", report)

    def test_a_passthrough_command_is_reported_too(self):
        code, report = self._timeout(proc.run_passthrough, "import time;time.sleep(60)", 1)
        self.assertEqual(code, 124)
        self.assertIn("---- threads of ", report)

    def test_a_command_that_finishes_prints_nothing(self):
        result, report = self._timeout(proc.run, "pass", 30)
        self.assertTrue(result.ok)
        self.assertEqual(report, "")


if __name__ == "__main__":
    unittest.main()
