"""One program in one backend, and the runs of it that a check needs."""

from __future__ import annotations

import os
import subprocess
import sys
import tempfile
import time
from contextlib import contextmanager
from pathlib import Path
from typing import Mapping, Sequence

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests" / "lib"))
from xraytest import proc  # noqa: E402
from xraytest.products import Checks, same  # noqa: E402

WINDOWS = os.name == "nt"
# This only ends a hang. The VM compiles its program first, on a machine that runs other tests.
WAIT_SECONDS = 60

# Sets the limits and signals of a process and then becomes the program, because the
# threads of this process cannot run code between fork and exec.
LAUNCH = """import os, resource, signal, sys
signal.signal(signal.SIGPIPE, signal.SIG_DFL)
for setting in sys.argv[1].split():
    name, value = setting.split("=")
    if name.startswith("SIG"):
        signal.signal(getattr(signal, name), signal.SIG_IGN if value == "ignored" else signal.SIG_DFL)
    else:
        kind = getattr(resource, "RLIMIT_" + name)
        resource.setrlimit(kind, (int(value), resource.getrlimit(kind)[1]))
os.execvp(sys.argv[2], sys.argv[2:])
"""


def lines(*texts) -> str:
    return "".join(f"{text}\n" for text in texts)


class Child:
    """A program that still runs, whose files tell how far it is."""

    def __init__(self, process: subprocess.Popen, directory: Path):
        self.process, self.directory = process, directory
        self.deadline = time.monotonic() + proc.scaled_timeout(WAIT_SECONDS)

    def wait_for(self, name: str) -> None:
        while not (self.directory / name).exists():
            assert self.process.poll() is None, f"the program ended before {name}: {self.finish()}"
            assert time.monotonic() < self.deadline, f"the program made no {name}"
            time.sleep(0.002)

    def finish(self, data: bytes | None = None) -> tuple[int, str, str]:
        """How the program ended. One that hangs shows its stacks, and then the check kills it."""
        try:
            stdout, stderr = self.process.communicate(data, timeout=max(1, self.deadline - time.monotonic()))
        except subprocess.TimeoutExpired as expired:
            proc.report_hang(self.process, self.process.args, expired.timeout)
            raise TimeoutError(f"the program still runs after {expired.timeout:.0f} s") from None
        return self.process.returncode, (stdout or b"").decode("utf-8"), (stderr or b"").decode("utf-8")


class Guest:
    def __init__(self, backend: str, source: Path, command: Sequence, environment: Mapping[str, str], folder: Path,
                 xray: Path, faults: Path | None = None):
        self.backend, self.source, self.command, self.xray = backend, source, tuple(command), xray
        self.faults = faults
        self.environment, self.folder = dict(environment, NO_COLOR="1", XRAY_BACKTRACE="0"), folder

    def directory(self) -> Path:
        """A new directory for one run."""
        return Path(tempfile.mkdtemp(prefix=f"{self.source.stem}-{self.backend}-", dir=self.folder))

    def line(self, arguments: Sequence, limits: str) -> list[str]:
        launch = [sys.executable, "-E", "-S", "-c", LAUNCH, limits] if limits else []
        return [*launch, *self.command, *map(str, arguments)]

    def run(self, *arguments, cwd: Path, stdin: bytes | None = None, limits: str = "",
            settings: Mapping[str, str] | None = None) -> tuple[int, str, str]:
        result = proc.run(self.line(arguments, limits), cwd=cwd, stdin=stdin, timeout=WAIT_SECONDS,
                          env=dict(self.environment, **(settings or {})))
        assert not result.timed_out, f"timed out after {result.combined_text()!r}"
        return result.returncode, result.stdout_text(), result.stderr_text()

    @contextmanager
    def start(self, *arguments, cwd: Path, limits: str = "", settings: Mapping[str, str] | None = None,
              within: Sequence = (), **streams):
        """Run the program beside the check, which kills it if it does not end. WITHIN is a command that
        becomes the program once it has prepared something."""
        streams = {"stdin": subprocess.DEVNULL, "stdout": subprocess.PIPE, "stderr": subprocess.PIPE, **streams}
        with subprocess.Popen([*within, *self.line(arguments, limits)], cwd=cwd,
                              env=dict(self.environment, **(settings or {})), **streams) as process:
            try:
                yield Child(process, cwd)
            finally:
                if process.poll() is None:
                    process.kill()


__all__ = ["Checks", "Child", "Guest", "ROOT", "WAIT_SECONDS", "WINDOWS", "lines", "proc", "same"]
