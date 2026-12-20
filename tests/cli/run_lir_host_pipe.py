"""Run governed Pipe operations in the VM and a native executable."""
from __future__ import annotations

import argparse
from contextlib import contextmanager
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.lir_refusal import require_refusal


def check_timeout(argv, cwd, label, env):
    """The process started by the fixture owns a second group in our session."""
    import fcntl
    from xray_process import run_child

    child = cwd / f"{label}-timeout.py"
    ready = child.with_suffix(".ready")
    child.write_text("""import fcntl, os, time
from pathlib import Path
assert os.getpgrp() == os.getpid() != os.getsid(0) == os.getppid()
with Path(__file__).open('rb') as lock:
    fcntl.flock(lock, fcntl.LOCK_EX)
    ready = Path(__file__).with_suffix('.ready')
    ready.touch()
    deadline = time.monotonic() + 20
    while ready.exists() and time.monotonic() < deadline:
        time.sleep(0.01)
""", encoding="utf-8")

    @contextmanager
    def wait_for_group():
        yield
        deadline = time.monotonic() + 15
        while not ready.exists():
            if time.monotonic() >= deadline:
                raise AssertionError(f"{label}: child group did not start")
            time.sleep(0.01)

    try:
        run_child(list(map(str, argv)), cwd=cwd, env=dict(env, XRAY_PROCESS_PROBE_SCRIPT=str(child)),
                  stdin=subprocess.DEVNULL, timeout=0, spawn_guard=wait_for_group)
    except subprocess.TimeoutExpired:
        with child.open("rb") as lock:
            try:
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError as error:
                raise AssertionError(f"{label}: child group survived timeout") from error
    else:
        raise AssertionError(f"{label}: expected timeout")
    finally:
        ready.unlink(missing_ok=True)


# A task step reads its failure context once into a local.
EXEC = r"(?:xrt_exec_current\(\)|xrl_exec)"


def assert_status_calls(body: str, callee: str, count: int) -> None:
    """Verify the host outcome is consumed before using a success value."""
    calls = list(re.finditer(r"\b" + callee + r"\([^\n]*\);\n", body))
    assert len(calls) == count, (callee, len(calls), count)
    for call in calls:
        check = body[call.end():call.end() + 130]
        assert re.match(r"\s*(?:\}\s*)?if \(" + EXEC + r"->status != XRT_STATUS_OK\) \{\s*"
                        r"goto xrl_driven_failure\d+;", check), (callee, check)


def assert_unwind(body: str, count: int) -> None:
    blocks = re.findall(r"if \(xrt_unwind_begin\(" + EXEC + r"\)\) \{\n"
                        r"((?:\s*xrl_f\d+\([^\n]*\);\n)+)\s*xrt_unwind_end\(" + EXEC + r"\);", body)
    assert len(blocks) == count, (count, blocks)
    assert body.count("xrt_unwind_begin(") == body.count("xrt_unwind_end(") == count, count


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    binary, root = args.binary.resolve(), args.root.resolve()
    sys.path.insert(0, str(root / "scripts"))
    from xray_process import run_child

    fixtures = root / "tests/fixtures/lir_cli/host_pipe"
    env = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
    cases = [
        ("lifetime", b"pipe lifetime\n", []),
        ("task_handoff", b"pipe task handoff\n", []),
        ("read_lifecycle", b"pipe read empty and eof\n", []),
        ("open_cancel", b"1\npipe published and retired\ntask cancelled at checkpoint\n", []),
        ("read_cancel", b"pipe read cancelled and retired\n", []),
        ("roundtrip", b"0\n128\n255\n", []),
        ("write_cancel", b"pipe write cancelled and retired\n", []),
        ("recovered_wait", b"", []),
        ("wrapper_defer", b"cleanup\n", []),
        ("pipe_presence_defer", b"pipe check cleanup\npipe check cleanup\npipe presence\n", []),
        ("nil_return_defer", b"inner cleanup\nouter cleanup\nabsent capture with closed channel\n", []),
        ("pipe_projection_defer", b"checked pipe cleanup\nchecked pipe present\n", []),
    ]
    if os.name == "posix":
        limit_descriptors = (
            "import os, resource, sys\n"
            "_, hard = resource.getrlimit(resource.RLIMIT_NOFILE)\n"
            "resource.setrlimit(resource.RLIMIT_NOFILE, (64, hard))\n"
            "os.execv(sys.argv[1], sys.argv[1:])\n"
        )
        cases.append(("exhaustion", b"pipe exhaustion and recovery\n",
                      [sys.executable, "-c", limit_descriptors]))
        cases.append(("pipe_projection_exhaustion", b"checked pipe cleanup\nchecked pipe cleanup\nchecked pipe absent and recovered\n",
                      [sys.executable, "-c", limit_descriptors]))
    args.output.mkdir(parents=True, exist_ok=True)

    def run(argv, cwd, label, runtime_env=env):
        stdout, stderr = cwd / f"{label}.stdout", cwd / f"{label}.stderr"
        with stdout.open("xb") as out, stderr.open("xb") as err:
            status = run_child(list(map(str, argv)), cwd=cwd, env=runtime_env,
                               stdin=subprocess.DEVNULL, stdout=out, stderr=err, timeout=30)
        return status, stdout.read_bytes(), stderr.read_bytes()

    with tempfile.TemporaryDirectory(prefix="host-pipe-", dir=args.output.resolve()) as scratch:
        work = Path(scratch)
        stdlib = work / "stdlib"
        shutil.copytree(root / "stdlib", stdlib)
        with (stdlib / "os/os.xr").open("ab") as module:
            module.write(b"\n" + (fixtures / "capture_close_observer.xr").read_bytes())
            module.write(b"\n" + (fixtures / "exec_spawn_observer.xr").read_bytes())
            if os.name == "nt":
                module.write(b"\n" + (fixtures / "shell_spawn_observer.xr").read_bytes())
        with (stdlib / "sys/sys.xr").open("ab") as module:
            module.write(b"\n" + (fixtures / "guarded_open_observer.xr").read_bytes())
        capture_env = dict(env, XRAY_STDLIB_PATH=str(stdlib))
        cases.append(("capture_close", b"capture pipe endpoint roles\n", []))
        cases.append(("capture_close_defer", b"[0, 255, 64, 0]\nboth capture defers retired their endpoints\n", []))
        cases.append(("capture_constructor_defer", b"[0, 255, 128, 0]\nguarded Pipe construction and EOF\n", []))
        cases.append(("capture_read_defer", b"[0, 255, 128]\nguarded Pipe read cap and EOF\n", []))
        cases.append(("capture_read_cancel_defer", b"guarded Pipe read cancelled and cleaned up\n", []))
        cases.append(("capture_read_projection", b"Pipe read presence and owned byte length\n", []))
        cases.append(("capture_result_defer", b"[0, 255, 128, 0]\nguarded capture result and EOF\n", []))
        cases.append(("capture_byte_defer", b"0\n255\n", []))
        cases.append(("exec_spawn", b"spawn cleanup\n" * 2 + b"write close cleanup\n" * 4
                      + b"shell helper exit and capture\n", []))
        cases.append(("exec_scope_wait", b"spawn cleanup\nwaited and closed captures after scope drain\n", []))
        cases.append(("exec_result", b"checked exec result and both pipe cleanups\n", []))
        cases.append(("pipe_endpoints_defer", b"pipe endpoint cleanup\nverified both endpoint roles\n", []))
        cases.append(("guarded_open", b"pipe open cleanup\nclosed both ends\n", []))
        # Fatal projections do not unwind active cleanup bodies.
        cases.append(("pipe_projection_unguarded", b"cleanup\n", []))
        cases.append(("argv_spawn", b"ordinary process argv exit\n", []))
        if os.name == "nt":
            cases.append(("shell_spawn", b"shell output roots and bytes\n", []))
        if os.name == "posix":
            cases.append(("guarded_open_exhaustion", b"pipe open cleanup\npipe open cleanup\nrecovered both ends\n",
                          [sys.executable, "-c", limit_descriptors]))
        guarded_c = work / "guarded-pipe-source.c"
        emitted_guard = run([binary, "build", "-c", fixtures / "guarded_open.xr", "-o", guarded_c],
                            work, "guarded-source", capture_env)
        assert emitted_guard[0] == 0 and not emitted_guard[2], emitted_guard
        generated_guard = guarded_c.read_text(encoding="utf-8")
        assert_status_calls(generated_guard, "xrt_native_pipe_open", 1)
        assert_unwind(generated_guard, 1)
        assert "xrt_native_pipe_open_checked(" not in generated_guard
        assert "xrt_native_pipe_open_failure(" not in generated_guard
        checked_wrapper = work / "pipe-wrapper-source.c"
        emitted_wrapper = run([binary, "build", "-c", fixtures / "wrapper_defer.xr", "-o", checked_wrapper],
                              work, "wrapper-source")
        assert emitted_wrapper[0] == 0 and not emitted_wrapper[2], emitted_wrapper
        wrapper_c = checked_wrapper.read_text(encoding="utf-8")
        assert_status_calls(wrapper_c, "xrt_native_pipe_open", 1)
        assert_unwind(wrapper_c, 1)
        assert "xrt_native_pipe_call_checked(" not in wrapper_c and "xrt_fail_pipe_call(" not in wrapper_c
        checked_read = work / "pipe-read-source.c"
        emitted_read = run([binary, "build", "-c", fixtures / "capture_read_defer.xr", "-o", checked_read],
                           work, "checked-read-source", capture_env)
        assert emitted_read[0] == 0 and not emitted_read[2], emitted_read
        read_c = checked_read.read_text(encoding="utf-8")
        assert read_c.count("xrt_native_pipe_read_begin(") == 1
        assert_status_calls(read_c, "xrt_native_pipe_read_finish", 1)
        assert_unwind(read_c, 1)
        assert re.search(r"if \(!xrt_native_task_result_status\([^\n]* && !xrt_native_task_checkpoint_status\([^\n]*\n"
                         r"\s*XrtManagedStatus status = xrt_native_pipe_read_begin\(", read_c)
        checked_spawn = work / "exec-spawn-source.c"
        emitted_spawn = run([binary, "build", "-c", fixtures / "exec_spawn.xr", "-o", checked_spawn],
                            work, "exec-spawn-source", capture_env)
        assert emitted_spawn[0] == 0 and not emitted_spawn[2], emitted_spawn
        spawn_c = checked_spawn.read_text(encoding="utf-8")
        assert "xrt_native_pipe_call_checked(" not in spawn_c and "xrt_fail_pipe_call(" not in spawn_c
        assert_status_calls(spawn_c, "xrt_native_pipe_open", 3)
        assert_status_calls(spawn_c, "xrt_native_exec_shell_spawn", 1)
        assert_status_calls(spawn_c, "xrt_native_process_spawn", 1)
        assert_status_calls(spawn_c, "xrt_native_process_try_wait", 1)
        assert_unwind(spawn_c, 6)
        assert spawn_c.count("xrt_native_exec_pipe_cleanup_close(") == 6
        assert spawn_c.count("xrt_native_exec_pipe_close_write(") == 3
        checked_result = work / "exec-result-source.c"
        emitted_result = run([binary, "build", "-c", fixtures / "exec_result.xr", "-o", checked_result],
                             work, "exec-result-source", capture_env)
        assert emitted_result[0] == 0 and not emitted_result[2], emitted_result
        result_c = checked_result.read_text(encoding="utf-8")
        assert result_c.count("xrt_native_capture_class_create_checked(") == 1
        assert result_c.count("xrt_native_exec_pipe_cleanup_close(") == 2
        assert result_c.count("xrt_fail_pipe_call(") == 1
        generated = work / "pipe-source.c"
        emitted = run([binary, "build", "-c", fixtures / "roundtrip.xr", "-o", generated], work, "source")
        assert emitted[0] == 0 and not emitted[2]
        calls = re.findall(r"\bxrt_native_pipe_open\([^\n]*, UINT32_C\((\d+)\)\);",
                           generated.read_text(encoding="utf-8"))
        assert len(calls) == 1 and int(calls[0]) > 0, calls
        for name, expected, wrapper in cases:
            cwd = work / name
            cwd.mkdir()
            source = fixtures / f"{name}.xr"
            program = cwd / ("probe.exe" if os.name == "nt" else "probe")
            case_env = capture_env if name in {
                "capture_close", "capture_close_defer", "capture_constructor_defer", "exec_spawn", "exec_scope_wait",
                "capture_read_defer", "capture_read_cancel_defer", "capture_read_projection", "capture_result_defer",
                "capture_byte_defer", "exec_result",
                "pipe_endpoints_defer", "guarded_open", "guarded_open_exhaustion", "shell_spawn",
            } else env
            if name in {"argv_spawn", "exec_result"}:
                case_env = dict(case_env, XRAY_PROCESS_PROBE_EXE=sys.executable,
                                XRAY_PROCESS_PROBE_SCRIPT=str(fixtures / "argv_child.py"))
            runtime_env = dict(case_env, XRAY_WORKERS="1") if name in {
                "open_cancel", "read_cancel", "write_cancel", "capture_read_cancel_defer", "recovered_wait",
            } else case_env
            vm = run([*wrapper, binary, "run", source], cwd, "vm", runtime_env)
            built = run([binary, "build", "--native", source, "-o", program], cwd, "build", case_env)
            assert built[0] == 0 and not built[2] and program.is_file(), (vm, built)
            native = run([*wrapper, program], cwd, "native", runtime_env)
            outcome = (0, expected, b"")
            if name == "recovered_wait":
                outcome = (1, b"", f"[Uncaught Panic] E0445: pipe retired\n    at {source}:25:5\n".encode())
            assert vm == native == outcome, (name, vm, native)
            if name == "argv_spawn" and sys.platform == "linux":
                check_timeout([binary, "run", source], cwd, "vm", runtime_env)
                check_timeout([program], cwd, "native", runtime_env)
            print(f"{name} matched on both products")

        def reject(source, diagnostic):
            rejected = work / f"{source.stem}.out"
            vm = run([binary, "run", source], work, f"{source.stem}-vm")
            native = run([binary, "build", "--native", source, "-o", rejected], work, f"{source.stem}-build")
            if source.stem == "pipe_close_defer_unsupported":
                require_refusal(binary, "test_lir_cli_host_pipe/" + source.stem, source, diagnostic.encode(),
                                (vm, native), (rejected,))
            else:
                assert vm == native == (1, b"", f"{source}:{diagnostic}\n".encode()), (source, vm, native)
            assert not rejected.exists(), rejected

        for private in ("__pipeOpen", "__pipeRead", "__pipeWrite", "__pipeClose", "__processTryWait", "__processSpawn"):
            source = work / f"{private}.xr"
            source.write_text(f"import {{ {private} }} from sys\n", encoding="utf-8")
            reject(source, "1:1: error: import requires an exported declaration")
        for private in ("__execPipeClose", "__execPipeCloseWrite", "__execPipeOpen", "__execShellSpawn", "_spawnExecChild"):
            source = work / f"{private}.xr"
            source.write_text(f"import {{ {private} }} from os\n", encoding="utf-8")
            reject(source, "1:1: error: import requires an exported declaration")

        # A repeated endpoint in the ordinary close path must be harmless.
        duplicate = fixtures / "capture_close_duplicate.xr"
        duplicate_output = work / ("duplicate.exe" if os.name == "nt" else "duplicate")
        vm = run([binary, "run", duplicate], work, "capture-close-duplicate-vm", capture_env)
        built = run([binary, "build", "--native", duplicate, "-o", duplicate_output],
                    work, "capture-close-duplicate-build", capture_env)
        assert built[0] == 0 and not built[2] and duplicate_output.exists(), built
        native = run([duplicate_output], work, "capture-close-duplicate-native", capture_env)
        assert vm == native == (0, b"", b""), (vm, native)

        bounds_source = fixtures / "capture_byte_bounds_defer.xr"
        bounds_program = work / ("capture-byte-bounds.exe" if os.name == "nt" else "capture-byte-bounds")
        built = run([binary, "build", "--native", bounds_source, "-o", bounds_program],
                    work, "capture-byte-bounds-build", capture_env)
        assert built[0] == 0 and not built[2] and bounds_program.is_file(), built
        vm = run([binary, "run", bounds_source], work, "capture-byte-bounds-vm", capture_env)
        native = run([bounds_program], work, "capture-byte-bounds-native", capture_env)
        assert vm == native and vm[0] == 1 and not vm[1], (vm, native)
        assert vm[2] == b"[Uncaught Panic] E0430: array index out of range: 1 (length 1)\n", vm

        reject(fixtures / "pipe_close_defer_unsupported.xr",
               "8:5: CLASS_METHOD_REF is not supported by LIR lowering yet")
        reject(fixtures / "read_nosuspend.xr",
               "3:14: error: declared no_suspend function may suspend or call an unqualified callable. "
               "Reason readOnce -> read -> __pipeRead (suspending operation)")
        reject(fixtures / "write_nosuspend.xr",
               "3:14: error: declared no_suspend function may suspend or call an unqualified callable. "
               "Reason writeOnce -> write -> __pipeWrite (suspending operation)")

        # Without its presence check a projection is an unguarded unwrap
        # both products build it, and the
        # program ends with the fatal report where the value is absent (the
        # spawn probes never see an absent value). With the check inverted
        # the probe's own assertion fails the same way on both products.
        os_module = stdlib / "os/os.xr"
        os_source = os_module.read_bytes()
        for kind, probe, presence, absent in (
            ("read", "capture_read_projection", b"    if (chunk == null) { return -1 }",
             b"[Uncaught Panic] E0413: null value unwrapped at "),
            ("process", "exec_spawn", b"    if (spawned == null) { return false }", None),
            ("capture", "exec_spawn", b"    if (ready == null) { return false }", None),
        ):
            assert os_source.count(presence) == 1
            projection = fixtures / f"{probe}.xr"
            for case, guard in (("missing", b""), ("inverted", presence.replace(b"==", b"!="))):
                os_module.write_bytes(os_source.replace(presence, guard))
                label = f"{kind}-projection-{case}"
                program = work / (f"{label}.exe" if os.name == "nt" else label)
                built = run([binary, "build", "--native", projection, "-o", program],
                            work, f"{label}-build", capture_env)
                assert built[0] == 0 and not built[2] and program.is_file(), (label, built)
                vm = run([binary, "run", projection], work, f"{label}-vm", capture_env)
                native = run([program], work, f"{label}-native", capture_env)
                assert vm == native, (label, vm, native)
                if case == "inverted":
                    assert vm[0] == 1 and not vm[1] and vm[2].startswith(b"[Uncaught Panic] E0445: "), (label, vm)
                elif absent is None:
                    assert vm[0] == 0 and not vm[2], (label, vm)
                else:
                    assert vm[0] == 1 and not vm[1] and vm[2].startswith(absent), (label, vm)
        os_module.write_bytes(os_source)

        result_source = fixtures / "capture_result_defer.xr"
        foreign_result = work / "foreign-capture-class.out"
        os_module.write_bytes(os_source.replace(b"_CapturedOutput", b"_ForeignCapture"))
        vm = run([binary, "run", result_source], work, "foreign-capture-vm", capture_env)
        native = run([binary, "build", "--native", result_source, "-o", foreign_result],
                     work, "foreign-capture-build", capture_env)
        require_refusal(binary, "test_lir_cli_host_pipe/foreign-capture", result_source,
                        b":288:5: cleanup frontier, captures or exit order is invalid\n",
                        (vm, native), (foreign_result,), stdlib=stdlib)
        os_module.write_bytes(os_source)

        result_source = fixtures / "exec_result.xr"
        second_cleanup = rb"    defer \{ __execPipeClose\(stderrRead, stderrWrite\) }\r?\n(?=    if \(exitCode < 0\))"
        assert len(re.findall(second_cleanup, os_source)) == 1
        for label, source, diagnostic in (
            ("missing-result-cleanup", re.sub(second_cleanup, b"", os_source),
             f"{os_module}:416:5: cleanup frontier, captures or exit order is invalid\n".encode()),
            ("foreign-exec-result", re.sub(rb"\bExecResult\b", b"ForeignExecResult", os_source),
             f"{os_module}:417:5: cleanup frontier, captures or exit order is invalid\n".encode()),
        ):
            os_module.write_bytes(source)
            forbidden = work / f"{label}.out"
            vm = run([binary, "run", result_source], work, f"{label}-vm", capture_env)
            native = run([binary, "build", "--native", result_source, "-o", forbidden],
                         work, f"{label}-build", capture_env)
            require_refusal(binary, "test_lir_cli_host_pipe/" + label, result_source,
                            diagnostic.removeprefix(str(os_module).encode()),
                            (vm, native), (forbidden,), stdlib=stdlib)
        os_module.write_bytes(os_source)

        sys_module = stdlib / "sys/sys.xr"
        original = sys_module.read_bytes()
        read_field = b"this._readHandle = readHandle"
        write_field = b"this._writeHandle = writeHandle"
        assert original.count(read_field) == original.count(write_field) == 1
        sys_module.write_bytes(original.replace(read_field, b"this._readHandle = writeHandle")
                                       .replace(write_field, b"this._writeHandle = readHandle"))
        constructor = fixtures / "capture_constructor_defer.xr"
        reversed_output = work / "reversed-endpoints.out"
        vm = run([binary, "run", constructor], work, "reversed-endpoints-vm", capture_env)
        native = run([binary, "build", "--native", constructor, "-o", reversed_output],
                     work, "reversed-endpoints-build", capture_env)
        require_refusal(binary, "test_lir_cli_host_pipe/reversed-endpoints", constructor,
                        b"checked Pipe constructor must preserve the endpoint roles in the new Pipe\n",
                        (vm, native), (reversed_output,), stdlib=stdlib)

        read_call = b"return __pipeRead(this._readHandle, maxBytes)"
        assert original.count(read_call) == 1
        sys_module.write_bytes(original.replace(read_call, b"return __pipeRead(this._writeHandle, maxBytes)"))
        read = fixtures / "capture_read_defer.xr"
        read_output = work / "unsupported-read-role.out"
        vm = run([binary, "run", read], work, "unsupported-read-role-vm", capture_env)
        native = run([binary, "build", "--native", read, "-o", read_output],
                     work, "unsupported-read-role-build", capture_env)
        require_refusal(binary, "test_lir_cli_host_pipe/unsupported-read-role", read,
                        b":270:5: CLASS_METHOD_REF is not supported by LIR lowering yet\n",
                        (vm, native), (read_output,), stdlib=stdlib)


if __name__ == "__main__":
    main()
