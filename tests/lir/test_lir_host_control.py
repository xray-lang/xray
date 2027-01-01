"""Run programs under a host that watches, refuses or drives them, in bytecode and in generated C.

A host answers whether a request still stands, it can make an allocation fail, and it can
own the loop in which main tasks run. The C of all programs is one executable.
"""

from __future__ import annotations

import argparse
import os
import stat
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.artifacts import run_attempt
from xraytest import proc
from xraytest.generated_c import Image, add_arguments, execute, shown, work_folder

WITHDRAWN = b"withdrawn by the host"
# A withdrawal cancels no synchronous caller: the query answers with its
# ordinary refusal, and every caller returns in the usual order.
FILE_SIZES = {
    "host-stat-control": {"run": b"11\n7\n22\n", "withdraw": b"11\n" + WITHDRAWN + b"\n"},
    "host-stat-callback": {"run": b"11\n14\n15\n16\n7\n22\n", "withdraw": b"11\n14\n15\n16\n0\n22\n"},
    # An allocation that fails ends the program at once. A run that succeeds
    # still releases the captured values, the last one first.
    "managed-array-cleanup": {"run": b"7\n0\n71\n22\n", "fail-allocation": (b"7\n", b"6:9-6:34")},
    "managed-inline-array-cleanup": {"run": b"7\n69\n0\n23\n77\n22\n", "fail-allocation": (b"7\n69\n", b"19:11-19:37")},
}
PATH_CHANGES = {"remove": ("run", "before"), "chmod": ("run", "before"), "symlink": ("run", "before"),
                "mkdir": ("run", "before"), "rename": ("run", "before", "destination")}
PEER_RETRY = "host-peer-retry"
# What a program of host-leaves.xr prints before its cancellation.
LEFT = {
    "waitsForTasks": b"alone cancelled\ntree cancelled\nlate cancelled\ntrue\n",
    "waitsForMessageOnMain": b"5\nleft\n",
    "waitsForTaskOnMain": b"5\ntree cancelled\n",
    "waitsForTurnOnMain": b"5\nleft\n",
    "waitsBriefly": b"partner cancelled\nother cancelled\n2\n",
    "waitsInScope": b"2\n",
}
LOOPS = {
    "timer": (0, b"guest root\nhost enter\ntimer start\ntimer resume\nhost return\n", ""),
    "timer_rearm": (0, b"host enter\nlate timer cancelled\nearly timer fired\nhost return\n", ""),
    "panic": (1, b"guest root\nhost enter\npanic start\n",
              "[Uncaught Panic] E0445: hosted timer panic\n    at {source}:10:5\n"),
}


@dataclass
class Host:
    args: object
    work: Path
    image: Image

    @property
    def stdlib(self) -> Path:
        return self.args.source_root / "stdlib"

    def check_file_sizes(self, name: str, runs: dict) -> None:
        source = self.args.source_root / f"tests/lir/programs/{name}.xr"
        for mode, expected in runs.items():
            for command in ([self.args.driver], [self.image.path, name]):
                result = shown(execute([*command, source, self.stdlib, mode], self.work))
                if isinstance(expected, bytes):
                    assert result == (0, expected, b""), (name, mode, command, result)
                    continue
                output, place = expected
                assert result[:2] == (1, output), (name, mode, command, result)
                assert result[2].startswith(b"XR_RUN_6002: value operation rejected (status 3) at "), (name, result)
                assert result[2].endswith(source.name.encode() + b":" + place + b"\n"), (name, result)

    def check_path_change(self, operation: str, mode: str, backend: str) -> None:
        """The host refuses before the change is made, or the change is reported."""
        folder = self.work / f"{operation}-{mode}-{backend}"
        folder.mkdir()
        leaf = folder / ("权限.txt" if operation == "chmod" else "leaf")
        origin = {"symlink": folder / "target", "rename": folder / "源文件"}.get(operation, leaf)
        content = b"original\0bytes" if operation == "rename" else b"original"
        if operation != "mkdir":
            origin.write_bytes(content)
        name = f"host-{operation}-control"
        source = self.args.source_root / f"tests/lir/programs/{name}.xr"
        command = [self.args.driver] if backend == "bytecode" else [self.image.path, name]
        result = shown(execute([*command, source, self.stdlib, mode, operation], folder))
        context = operation, mode, backend, result
        changed = mode == "run"
        assert result == (0, b"11\n" + (b"22" if changed else WITHDRAWN) + b"\n", b""), context
        if operation == "remove":
            assert os.path.lexists(leaf) != changed, context
        elif operation == "chmod":
            permissions = leaf.stat()
            readonly = bool(permissions.st_file_attributes & stat.FILE_ATTRIBUTE_READONLY) if os.name == "nt" else (
                stat.S_IMODE(permissions.st_mode) == 0o400)
            assert readonly == changed, (context, permissions)
            leaf.chmod(0o600)
        elif operation == "symlink":
            assert (leaf.is_symlink() and os.readlink(leaf) == "target") if changed else not os.path.lexists(leaf), context
        elif operation == "mkdir":
            assert (leaf.is_dir() and not list(leaf.iterdir())) if changed else not os.path.lexists(leaf), context
        else:
            assert os.path.lexists(origin) != changed and os.path.lexists(leaf) == changed, context
        kept = leaf if operation == "rename" and changed else origin
        if operation not in ("mkdir", "remove") or (operation == "remove" and not changed):
            assert kept.read_bytes() == content, context

    def check_peer_retry(self) -> None:
        """A read that blocks gives its worker away, although the first thread for it could not be made."""
        source = self.args.source_root / f"tests/lir/programs/{PEER_RETRY}.xr"
        env = dict(os.environ, XRAY_WORKERS="1", NO_COLOR="1")
        for backend, command in (("bytecode", [self.args.driver]), ("native", [self.image.path, PEER_RETRY])):
            folder = self.work / f"peer-{backend}"
            folder.mkdir()
            with subprocess.Popen([*map(str, command), str(source), str(self.stdlib), "retry-peer"], cwd=folder,
                                  env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE) as child:
                try:
                    limit = time.monotonic() + proc.RUN_SECONDS
                    while not (folder / "progress").exists() and child.poll() is None and time.monotonic() < limit:
                        time.sleep(0.002)
                    peer_ran = (folder / "progress").exists()
                    stdout, stderr = child.communicate(b"A", timeout=proc.RUN_SECONDS)
                finally:
                    child.kill()
            assert peer_ran and (child.returncode, stdout.strip(), stderr) == (0, b"1", b""), (backend, stdout, stderr)

    def check_leaving(self, row: tuple[str, str]) -> None:
        """A host that withdraws ends every wait. A native execution withdraws from its
        tasks in test_sched_tasks."""
        name, workers = row
        folder = self.work / f"leave-{name}-{workers}"
        folder.mkdir()
        source = folder / "program.xr"
        text = (self.args.source_root / "tests/lir/programs/host-leaves.xr").read_text(encoding="utf-8")
        entry = "@entry(main)\n" if name.endswith("OnMain") else ""
        source.write_text(f"{entry}{text}\n{name}()\n", encoding="utf-8", newline="\n")
        result = shown(execute([self.args.driver, source, self.stdlib, "leave"], folder,
                               env=dict(os.environ, XRAY_WORKERS=workers, NO_COLOR="1")))
        assert result[:2] == (1, LEFT[name]), (row, result)
        assert result[2].startswith(b"[Uncaught Cancellation] at "), (row, result)

    def check_loop(self, name: str) -> None:
        source = loop_source(self.args, name)
        status, stdout, stderr = LOOPS[name]
        env = dict(os.environ, XRAY_WORKERS="1", NO_COLOR="1", XRAY_BACKTRACE="0")
        for backend, command in (("bytecode", [self.args.vm_driver, source, "--stdlib", self.stdlib, "--hosted"]),
                                 ("native", [self.image.path, name])):
            folder = self.work / f"loop-{name}-{backend}"
            folder.mkdir()
            result = shown(execute(command, folder, env=env))
            assert result == (status, stdout, stderr.format(source=source).encode("utf-8")), (name, backend, result)
            assert (folder / "host.done").is_file() == (status == 0), (name, backend)


def loop_source(args, name: str) -> Path:
    return (args.source_root / f"tests/fixtures/lir_cli/main_host_loop/{name}.xr").resolve()


def build_image(args, work: Path) -> Image:
    tests, stdlib = Path(__file__).resolve().parent, args.source_root / "stdlib"
    sources = {name: args.source_root / f"tests/lir/programs/{name}.xr"
               for name in (*FILE_SIZES, *(f"host-{operation}-control" for operation in PATH_CHANGES), PEER_RETRY)}
    env = dict(os.environ, XRAY_STDLIB_PATH=str(stdlib), NO_COLOR="1")

    def generate(item) -> str:
        name, options = item
        output = work / f"{name}.c"
        command = [args.xray, "build", "--c-only", sources[name], "-o", output] if options is None else [
            args.c_driver, loop_source(args, name), output, "--stdlib", stdlib, *options]
        result = execute(command, work, env=env)
        assert result.returncode == 0, (name, result)
        return output.read_text(encoding="ascii")

    items = {**dict.fromkeys(sources), **dict.fromkeys(LOOPS, ("--hosted",)),
             "managed_result": ("--hosted-root", "produce")}
    with ThreadPoolExecutor(2) as pool:
        texts = dict(zip(items, pool.map(generate, items.items())))
    clients = {name: (tests / f"{name}.c").read_text(encoding="ascii")
               for name in ("lir_host_control_native", "lir_hosted_run", "lir_hosted_managed_run")}
    # The managed root guards its result slot itself; the hosted entry hands it that slot.
    managed = texts["managed_result"]
    assert "xrt_standalone_guard_result((XrtManagedHeader **)context);" in managed
    assert "xrl_invoke(&host->result);" in managed
    folder = ("/I" if args.kind == "msvc" else "-I") + str(tests)
    image = Image(args, work, "hosts", shared='#include "lir_host_control.h"\n', private=True, options=(folder,))
    for name, text in texts.items():
        if name in sources:
            assert text.count("\nint main(") == 1, name
            image.add(name, text.replace("\nint main(", "\nint xrl_main("), clients["lir_host_control_native"])
        else:
            image.add(name, text, clients["lir_hosted_managed_run" if name == "managed_result" else "lir_hosted_run"])
    image.build()
    return image


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("xray", "driver", "c-driver", "vm-driver"):
        parser.add_argument("--" + name, type=Path, required=True)
    add_arguments(parser)
    args = parser.parse_args()
    work = work_folder(args)
    (work / "file.txt").write_bytes(b"measure")
    host = Host(args, work, build_image(args, work))
    for name, runs in FILE_SIZES.items():
        host.check_file_sizes(name, runs)
    for operation, modes in PATH_CHANGES.items():
        for mode in modes:
            for backend in ("bytecode", "native"):
                host.check_path_change(operation, mode, backend)
    host.check_peer_retry()
    with ThreadPoolExecutor(2) as pool:
        list(pool.map(host.check_leaving, [(name, workers) for name in LEFT for workers in ("1", "4")]))
    for name in LOOPS:
        host.check_loop(name)
    # The host reads and drops a managed result after the execution has ended.
    host.image.expect("managed_result")

    # The root of a hosted program has to run without a task of its own.
    output = work / "task-step.c"
    refused = shown(execute([args.c_driver, loop_source(args, "task_step_root"), output, "--stdlib", host.stdlib,
                             "--hosted-root", "main"], work))
    assert refused == (1, b"", b"C emission: C entry requires a synchronous root driver for the selected task step\n")
    assert not output.exists()
    print(f"{len(host.image.programs)} programs do what their host allows in both backends")


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
