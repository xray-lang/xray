"""Compare checked directory leaves on VM and native using a private io overlay."""

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading


sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.lir_refusal import require_refusal
from owned_case_workers import SpawnGate, run_ordered


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--compiler", type=Path, help="Absolute path to the host C compiler")
    args = parser.parse_args()
    if args.compiler and (not args.compiler.is_absolute() or not args.compiler.is_file()):
        parser.error("--compiler must name an existing absolute compiler path")
    binary, root, output = args.binary.resolve(), args.root.resolve(), args.output.resolve()
    sys.path.insert(0, str(root / "scripts"))
    sys.path.insert(0, str(root / "tests/lib"))
    from xraytest.diagnostics import fixture_stderr
    from xray_process import RecoveryRequired, run_child

    fixtures = root / "tests/fixtures/lir_cli/host_directory"
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="host-directory-", dir=output) as directory:
        work = Path(directory)
        stdlib = work / "stdlib"
        shutil.copytree(root / "stdlib", stdlib)
        with (stdlib / "io/io.xr").open("ab") as source:
            source.write(b"\n" + (fixtures / "wrappers.xr").read_bytes())
        io_source = stdlib / "io/io.xr"
        io_lines = io_source.read_text(encoding="utf-8").splitlines()

        def point(function, expression):
            start = next(n for n, line in enumerate(io_lines)
                         if line.startswith(f"export fn directoryProbe{function}("))
            for n in range(start, len(io_lines)):
                line = io_lines[n]
                if expression in line:
                    return f"{n + 1}:{line.index(expression) + 1}"
                if line == "}":
                    break
            raise AssertionError((function, expression))

        def fatal(function, expression):
            site = point(function, expression)
            return fixture_stderr(f"XR_RUN_6002: value operation rejected (status 1) at {{source}}:{site}-{site}\n",
                                  io_source)

        env = dict(os.environ, XRAY_STDLIB_PATH=str(stdlib), NO_COLOR="1")
        gate = SpawnGate()
        progress = threading.Lock()
        finished = {}
        reports = []
        published = 0

        def run(command, cwd, label):
            out, err = cwd / (label + ".stdout"), cwd / (label + ".stderr")
            with out.open("xb") as stdout, err.open("xb") as stderr:
                status = run_child(list(map(str, command)), cwd=cwd, env=env,
                                   stdin=subprocess.DEVNULL, stdout=stdout, stderr=stderr, timeout=30,
                                   spawn_guard=gate.launch)
            return status, out.read_bytes(), err.read_bytes()

        name = "目录项.txt"
        successes = {
            "roundtrip": f"{name}\ntrue\n".encode(), "same_spelling": b"true\n",
            "recovered_stale": f"{name}\n".encode(),
            "recovered_cleanup": f"{name}\n".encode(),
            "cleanup_late": f"{name}\n".encode(), "cleanup_pair": b"17\n",
            "cleanup_next": f"{name}\ntrue\n".encode(), "cleanup_next_non_tail": f"{name}\ntrue\n".encode(),
            "cleanup_loop": b"3\n0\n", "cleanup_loop_late_control": b"7\n3\n",
            "cleanup_loop_retired": b"2\n0\n",
            "cleanup_loop_live_owner": b"2\n1\n1\n0\n1\n0\n",
            "cleanup_loop_present_name": b"7\n0\n",
            "cleanup_loop_path_formal": b"1\n1\n0\n-1\n",
            "cleanup_loop_checked_array": b"1\n1\n0\n-1\n",
            "cleanup_loop_optional_array": b"true\n0\ntrue\n0\ntrue\n1\nmarker\n",
            "read_dir_real_names": (f"4\n.hidden\nalpha\nzeta\n{name}\n0\nno such file: missing\n"
                                    "not a directory: one/alpha\n").encode(),
            "cleanup_managed_exit": b"23\n",
            "cleanup_cross_frame": b"71\n23\n",
            "cleanup_loop_checked_array_prior_owner": b"2\n",
            "cleanup_loop_write": b"1\n",
            "cleanup_loop_escape": f"{name}\n1\n".encode(),
        }
        # A fatal read ends the process at that call. A stale close in a
        # deferred body never runs and cannot add a secondary diagnostic.
        stale_read = fatal("Next", "__dirNext")
        stale_close = fatal("Close", "__dirClose")
        pair_read = fatal("NextPair", "__dirNext")
        append_close = fatal("AppendCloseFailure", "__dirClose")
        unwrap = point("UnguardedName", "return len(name!)")
        absent = fixture_stderr(f"[Uncaught Panic] E0413: null value unwrapped at {{source}}:{unwrap}-{unwrap}\n",
                                io_source)
        faults = {
            "invalid_close": stale_close, "invalid_next": stale_read, "stale_next": stale_read,
            "recovered_stale_read": stale_read, "recovered_stale_close": stale_close,
            "recovered_cleanup_read": fatal("NextLate", "__dirNext"),
            "recovered_cleanup_first": stale_close, "recovered_cleanup_second": stale_close,
            "recovered_cleanup_append": append_close, "recovered_cleanup_empty": stale_close,
            "recovered_cleanup_absent": absent, "cleanup_loop_unguarded_name": absent,
            "cleanup_lifo_failure": fatal("CleanupPair", "__dirClose(second)"),
            "recovered_dual": pair_read, "cleanup_next_read_failure": pair_read,
            "cleanup_next_dual_failure": pair_read, "cleanup_next_cross_frame": pair_read,
            "cleanup_next_close_failure": fatal("NextPair", "__dirClose(second)"),
            "cleanup_next_bound_read_failure": fatal("NextNonTail", "__dirNext"),
            "cleanup_next_reassigned": fatal("NextReassigned", "__dirNext"),
            "cleanup_loop_live_owner_failure": fatal("LoopLiveArray", "__dirNext"),
            "cleanup_loop_live_owner_close_failure": fatal("LoopLiveClosePair", "__dirClose(second)"),
            "cleanup_loop_optional_array_close_failure": fatal("OptionalArrayCloseFailure", "__dirClose(stale)"),
            "cleanup_loop_checked_append_close_failure": append_close,
        }
        partial = point("CleanupPartial", "defer { __dirClose(second)")
        reused = point("LoopPathReused", "return len(directory.toString())")
        rejections = {
            "private_leaf": f"{fixtures / 'private_leaf.xr'}:1:1: error: import requires an exported declaration\n",
            "cleanup_partial": f"{io_source}:{partial}: cleanup frontier, captures or exit order is invalid\n",
            "cleanup_loop_path_reused": f"{io_source}:{reused}: CLASS_METHOD_REF is not supported by LIR lowering yet\n",
        }

        def execute(index, case):
            nonlocal published
            vm_dir, native_dir = work / (case + "-vm"), work / (case + "-native")
            for cwd in (vm_dir, native_dir):
                (cwd / "one").mkdir(parents=True)
                (cwd / "one" / name).write_bytes(b"entry")
                (cwd / "empty").mkdir()
                if case in ("cleanup_loop_write", "cleanup_loop_escape"):
                    (cwd / "directory").mkdir()
                    (cwd / "directory" / name).write_bytes(b"entry")
                if case == "read_dir_real_names":
                    for path in ("zeta", "alpha", ".hidden"):
                        (cwd / "one" / path).write_bytes(b"entry")
                if case in ("cleanup_loop", "cleanup_loop_late_control"):
                    (cwd / "other").mkdir()
                    (cwd / "directory").mkdir()
                    for entry in ("Zulu", name, "alpha"):
                        (cwd / "directory" / entry).write_bytes(b"entry")
            source = fixtures / (case + ".xr")
            executable = native_dir / ("program.exe" if os.name == "nt" else "program")
            vm = run([binary, "run", source], vm_dir, "run")
            build = [binary, "build", "--native", "-o", executable, source]
            if args.compiler:
                build += ["--cc", args.compiler]
            built = run(build, native_dir, "build")
            if case in rejections:
                if case == "private_leaf":
                    assert vm == built and vm[0] == 1 and not vm[1] and not executable.exists(), (case, vm, built)
                    assert vm[2] == rejections[case].encode(), (case, vm)
                else:
                    diagnostic = rejections[case].removeprefix(str(io_source)).encode()
                    require_refusal(binary, "test_lir_cli_host_directory/" + case, source, diagnostic,
                                    (vm, built), (executable,), stdlib=stdlib, report=reports.append)
            else:
                assert built[0] == 0 and not built[2] and executable.is_file(), (case, built)
                native = run([executable], native_dir, "run")
                assert vm == native, (case, vm, native)
                if case in successes:
                    assert vm == (0, successes[case], b""), (case, vm)
                else:
                    assert vm == (1, b"", faults[case]), (case, vm, faults[case])
            with progress:
                finished[index] = case
                while published in finished:
                    completed = finished.pop(published)
                    print(f"{completed}: VM and native agree on the directory contract", flush=True)
                    published += 1

        run_ordered((*successes, *faults, *rejections), execute, 2, gate, RecoveryRequired)
        for report in sorted(reports):
            print(report)


if __name__ == "__main__":
    main()
