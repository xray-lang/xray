"""Check the blocking fixtures and the evidence required for a successful run."""

from contextlib import contextmanager
from copy import deepcopy
from hashlib import sha256
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import threading
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / name) for name in ("tests/lib", "tests/cli", "scripts")]
from xraytest import host_blocking as host
import acceptance_inputs as inputs
import run_host_blocking as cli


PIPE = r"\\.\pipe\xray-host-blocking-0123456789abcdef0123456789abcdef"


def success(plan):
    proof = dict(pid=177, settings=plan.settings(), events=list(plan.events),
                 pipes={name: "fifo" for name in plan.pipes})
    if plan.name == "write":
        proof.update(filled=8192, drained=8192)
    if plan.name == "peer_latency":
        proof["waited_ns"] = 5845
    if plan.name == "windows_read":
        proof["pipe_name"] = PIPE
    return dict(exit_code=0, first_diagnostic="", status="pass", host_observation=proof)


class HostBlocking(unittest.TestCase):
    def test_supported_inputs_and_original_worker_matrix(self):
        expected = {
            "main_backpressure": (1, 1, b"1\n2\n3\n3\n"),
            "capacity": (1, 2, b"3\n"),
            "read": (2, 1, b"65\n1\n"),
            "peer_latency": (1, None, b"1\n"),
            "write": (2, 1, b"1\n1\n"),
            "windows_read": (2, 1, b"65\n1\n"),
        }
        folder = ROOT / "tests/fixtures/lir_cli/host_blocking"
        self.assertEqual(set(host.PROGRAMS), {f.relative_to(ROOT).as_posix() for f in folder.glob("*.xr")})
        for key, plan in host.PROGRAMS.items():
            name = Path(key).stem
            workers, maximum, output = expected[name]
            self.assertEqual((plan.workers, plan.maximum, plan.stdout), (workers, maximum, output))
            metadata = plan.manifest()
            row, = inputs._program_rows(ROOT, set(host.PROGRAMS), key, "source", extras=metadata)
            self.assertIs(row["exclusive"], True)
            self.assertEqual(metadata["oracle"], dict(exit=0, stdout_sha256=sha256(output).hexdigest(),
                                                      stderr_sha256=sha256(b"").hexdigest()))
            self.assertEqual(metadata["workers"], workers)
            for platform in ("linux", "darwin", "win32"):
                supported = (name == "windows_read") == (platform == "win32")
                self.assertEqual(host.plan_for(key, platform), plan if supported else None)
                if supported:
                    self.assertEqual(inputs.host_plan(row, platform), plan)
                    with self.assertRaises(ValueError):
                        inputs.host_plan(dict(row, exclusive=False), platform)
            self.assertIsNone(host.plan_for(key, "other"))
            self.assertIsNone(host.plan_for("other/" + key, "linux"))
            if workers == 2:
                self.assertEqual(host.case(name, 2), plan)
                self.assertEqual(host.case(name, 1).settings(), {"XRAY_WORKERS": "1"})
        self.assertEqual(host.EXHAUST.settings(), dict(XRAY_WORKERS="1", XRAY_BLOCKING_THREADS="1",
                                                       XRAY_BLOCKING_THREADS_MAX="1"))

    def test_complete_streams_and_required_observations(self):
        for plan in host.PROGRAMS.values():
            good = success(plan)
            self.assertTrue(host.verify(plan, good, plan.stdout, b""))
            for bad in (b"", b"\x00" + plan.stdout, plan.stdout[:-1], plan.stdout + b"\n"):
                self.assertFalse(host.verify(plan, good, bad, b""))
            self.assertFalse(host.verify(plan, good, plan.stdout, b"unexpected"))
            for wrong in (dict(exit_code=False), dict(exit_code=1), dict(status="timeout"), dict(status="crash"),
                          dict(sanitizer="runtime error"), dict(host_observation={}), dict(first_diagnostic="panic")):
                self.assertFalse(host.verify(plan, dict(good, **wrong), plan.stdout, b""))
            for field in good["host_observation"]:
                bad = deepcopy(good)
                del bad["host_observation"][field]
                self.assertFalse(host.verify(plan, bad, plan.stdout, b""), (plan.name, field))
            good["host_observation"]["settings"]["XRAY_WORKERS"] = "3"
            self.assertFalse(host.verify(plan, good, plan.stdout, b""))

    def test_panic_and_ordinary_files_cannot_substitute_for_fifos(self):
        plan = host.case("main_backpressure")
        old = dict(success(plan), status="failure", exit_code=1, first_diagnostic="[Unobserved Panic]")
        self.assertFalse(host.verify(plan, old, b"1\n2\n", b"panic"))
        for bad in ({"first.fifo": "fifo"}, {"first.fifo": "fifo", "second.fifo": "regular"}, {}):
            record = success(plan)
            record["host_observation"]["pipes"] = bad
            self.assertFalse(host.verify(plan, record, plan.stdout, b""))
        with tempfile.TemporaryDirectory() as directory, patch.object(host.os, "mkfifo", create=True,
                                                                    side_effect=lambda path: path.touch()):
            with self.assertRaisesRegex(ValueError, "not a FIFO"):
                with host.prepare(plan, Path(directory), {}):
                    self.fail("ran without FIFOs")

    def test_two_fifos_and_thread_limits_before_launch(self):
        plan = host.case("main_backpressure")
        parent = {"XRAY_WORKERS": "99", "XRAY_BLOCKING_THREADS_MAX": "87", "EXTRA": "preserved"}
        names = []

        def launch(env, started, timeout):
            self.assertEqual(names, ["first.fifo", "second.fifo"])
            self.assertEqual(timeout, 30)
            self.assertEqual(env, dict(EXTRA="preserved", XRAY_WORKERS="1", NO_COLOR="1",
                                       XRAY_BLOCKING_THREADS="1", XRAY_BLOCKING_THREADS_MAX="1"))
            started(177)
            return 0

        with (tempfile.TemporaryDirectory() as folder,
              patch.object(host.os, "mkfifo", create=True, side_effect=lambda path: names.append(path.name)),
              patch.object(Path, "lstat", return_value=SimpleNamespace(st_mode=stat.S_IFIFO))):
            code, proof = host.run_fixture(plan, Path(folder), parent, 30, launch)
        self.assertEqual((code, proof), (0, success(plan)["host_observation"]))
        self.assertEqual(parent["XRAY_WORKERS"], "99")

    def test_release_after_progress_and_cleanup_on_timeout(self):
        plan = host.case("windows_read")
        released, closed = threading.Event(), threading.Event()

        @contextmanager
        def pipe():
            try:
                yield PIPE, released.set
            finally:
                closed.set()

        with tempfile.TemporaryDirectory() as folder, patch.object(host, "windows_pipe", pipe):
            def launch(env, started, timeout):
                self.assertEqual(env["XRAY_TEST_READ_PIPE"], PIPE)
                started(177)
                self.assertFalse(released.is_set())
                (Path(folder) / "progress").touch()
                self.assertTrue(released.wait(2))
                return 0

            def expire(env, started, timeout):
                started(178)
                raise subprocess.TimeoutExpired("guest", timeout)

            with self.assertRaises(subprocess.TimeoutExpired):
                host.run_fixture(plan, Path(folder), {}, 30, expire)
            self.assertTrue(closed.is_set())
            closed.clear()
            code, proof = host.run_fixture(plan, Path(folder), {}, 30, launch)
            self.assertTrue(closed.is_set())
            self.assertEqual((code, proof), (0, success(plan)["host_observation"]))
            with self.assertRaisesRegex(ValueError, "stale marker"):
                host.run_fixture(plan, Path(folder), {}, 30, launch)

    def test_corrupt_transfer_records(self):
        for name, field, wrong in (("write", "filled", 1), ("write", "drained", True),
                                   ("read", "events", ["wrote A", "progress"]), ("capacity", "events", ["started"]),
                                   ("windows_read", "pipe_name", "data.fifo"), ("peer_latency", "waited_ns", -1)):
            plan = host.case(name)
            record = success(plan)
            record["host_observation"][field] = wrong
            self.assertFalse(host.verify(plan, record, plan.stdout, b""), name)

    def test_posix_handoffs_and_descriptor_cleanup(self):
        for name in ("read", "write", "peer_latency", "capacity", "exhaust"):
            plan = host.EXHAUST if name == "exhaust" else host.case(name)
            markers = []
            guest = Mock()
            guest.O_NONBLOCK, guest.O_RDONLY, guest.O_WRONLY = 8, 0, 1
            guest.path.lexists.return_value = False
            guest.open.side_effect = [30, 31]
            guest.write.return_value = 1
            guest.read.side_effect = [b"Z" * 4096, b"Z" * 4096, b"A"]
            with (patch.object(host, "os", guest), patch.object(host, "fill_pipe", return_value=8192),
                  patch.object(Path, "lstat", return_value=SimpleNamespace(st_mode=stat.S_IFIFO)),
                  patch.object(Path, "read_text", return_value="5845")):
                with host.prepare(plan, ROOT, {}) as fixture:
                    fixture.proof["pid"] = 177
                    if name in ("capacity", "exhaust"):
                        self.assertFalse(guest.open.called)
                    self.assertFalse(guest.write.called)
                    fixture.transfer(markers.append)
                    fixture.finish()
                self.assertEqual(fixture.proof, success(plan)["host_observation"], name)
                if name == "capacity":
                    self.assertEqual(markers, ["started", "progress"])
                    guest.open.assert_called_once_with(ROOT / "data.fifo", 9)
                elif name == "exhaust":
                    self.assertEqual(markers, ["started"])
                    guest.open.assert_not_called()
                else:
                    self.assertEqual(markers, ["progress"])
                    if name == "write":
                        guest.read.assert_called_with(30, 1)
                    else:
                        guest.write.assert_called_once_with(31, b"A")
                self.assertEqual(guest.open.call_count, guest.close.call_count)

    def test_peer_latency_still_rejects_three_samples_at_the_limit(self):
        limit = 1_000_000
        with tempfile.TemporaryDirectory() as directory, patch.object(cli, "run_case") as run:
            run.return_value = {"waited_ns": limit}
            with self.assertRaises(AssertionError):
                cli.best_peer_latency([], Path(directory) / "slow", limit)
            self.assertEqual(run.call_count, 3)
            run.side_effect = [{"waited_ns": limit}, {"waited_ns": limit - 1}]
            self.assertEqual(cli.best_peer_latency([], Path(directory) / "fast", limit), limit - 1)

    def test_exhaustion_requires_the_complete_fatal_diagnostic(self):
        diagnostic = ("[Fatal] E0704: blocking call thread limit exhausted (2 blocked, 1 tasks waiting, limit 1)\n"
                      f"  2 stopped in __fileOpen at io.xr:{cli.open_position()}\n")
        with (tempfile.TemporaryDirectory() as directory, patch.object(host.os, "mkfifo", create=True),
              patch.object(Path, "lstat", return_value=SimpleNamespace(st_mode=stat.S_IFIFO)),
              patch.object(cli, "wait_marker") as wait, patch.object(subprocess, "Popen") as popen):
            child = popen.return_value.__enter__.return_value
            child.returncode = 1
            child.communicate.return_value = ("", diagnostic)
            cli.run_capacity(["guest"], Path(directory) / "exhaust")
            self.assertEqual(wait.call_args.args[1].name, "started")
            for index, bad in enumerate(("", diagnostic[:-1], diagnostic + "extra\n", "[Unobserved Panic]")):
                child.communicate.return_value = ("", bad)
                with self.assertRaises(AssertionError):
                    cli.run_capacity(["guest"], Path(directory) / str(index))
        self.assertFalse(host.verify(host.EXHAUST, success(host.EXHAUST), b"", b""))


if __name__ == "__main__":
    unittest.main()
