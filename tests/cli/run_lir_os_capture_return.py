"""Verify the owned OS capture result on both sides of a suspension."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory


sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.lir_refusal import require_refusal

CHILD = """
import os
import sys
from threading import Thread

written = {}

def write(fd, prefix):
    count = 0
    with os.fdopen(os.dup(fd), "wb", buffering=0) as stream:
        for _ in range(128):
            data = memoryview(prefix * 2048)
            while data:
                size = stream.write(data)
                if not size:
                    return
                data = data[size:]
                count += size
    written[fd] = count

stdout = Thread(target=write, args=(1, bytes([0, 128, 255, 65])))
stderr = Thread(target=write, args=(2, bytes([255, 0, 129, 66])))
stdout.start()
stderr.start()
stdout.join()
stderr.join()
sys.exit(47 if written == {1: 1048576, 2: 1048576} else 48)
"""


def capture_module(root):
    shipped = (root / "stdlib/os/os.xr").read_text(encoding="utf-8")
    read_chunk = next(line for line in shipped.splitlines() if line.startswith("const EXEC_READ_CHUNK_BYTES:"))
    capture = shipped[shipped.index("// A capture limit"):shipped.index("// Path separator")]
    carrier = shipped[shipped.index("final class _CapturedOutput"):shipped.index("// A capture limit")]
    observer = (root / "tests/fixtures/lir_cli/os_capture_return/observer.xr").read_text(encoding="utf-8")
    return ("import sys\nimport time\nimport { Pipe, Process, ProcessOptions } from sys\n" +
            read_chunk + "\n" + carrier + capture + observer)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    xray, root, output = (item.resolve() for item in (args.binary, args.root, args.output))
    sys.path.insert(0, str(root / "scripts"))
    from xray_process import run_child

    output.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix="capture-result-", dir=output) as directory:
        work = Path(directory)
        stdlib = work / "stdlib"
        shutil.copytree(root / "stdlib", stdlib)
        module = stdlib / "os/os.xr"
        code = capture_module(root)
        module.write_text(code, encoding="utf-8", newline="\n")
        child = work / "dual-bytes.py"
        child.write_text(CHILD, encoding="utf-8", newline="\n")
        program = work / "main.xr"
        program.write_text("import os\nos.verifyCaptures()\nos.verifyCaptureTasks()\n"
            "os.verifyCancelledCaptureTask()\n"
            "os.verifyScopedCapture()\n"
            "os.verifyCancelledCaptureScope()\n"
            "os.verifyOnePipe()\n"
            f"assert(os.drainChild({json.dumps(sys.executable)}, {json.dumps(str(child))}) == 47)\n"
            f"assert(os.drainChild({json.dumps(sys.executable)}, {json.dumps(str(child))}, 1) == 47)\n"
            'print("both streams retired")\n', encoding="utf-8", newline="\n")
        env = dict(os.environ, XRAY_STDLIB_PATH=str(stdlib), NO_COLOR="1")

        def run(label, argv, options=env):
            stdout, stderr = work / f"{label}.stdout", work / f"{label}.stderr"
            with stdout.open("wb") as out, stderr.open("wb") as err:
                status = run_child(list(map(str, argv)), cwd=work, env=options,
                                   stdin=subprocess.DEVNULL, stdout=out, stderr=err, timeout=30)
            return status, stdout.read_bytes(), stderr.read_bytes()

        generated = work / "capture.c"
        emitted = run("generated", [xray, "build", "-c", program, "-o", generated])
        assert emitted[0] == 0 and not emitted[2], emitted
        text = generated.read_text(encoding="utf-8")
        # A failed allocation ends the process: the capture buffer is created
        # and grown without checked exits.
        assert "xrt_native_array_empty_checked(" not in text
        assert "xrt_native_array_update_place_checked(" not in text
        assert "xrt_native_task_receive_nullable_capture(dependency, true," in text
        assert "xrt_native_task_receive_nullable_capture(dependency, false," in text
        assert "XrtManagedHeader *xrl_made = xrt_native_task_receive_nullable_capture(" in text
        assert all("XrtNativeFileResult" not in line for line in text.splitlines()
                   if "xrt_native_task_receive_nullable_capture(" in line or "xrt_native_scope_finish_capture(" in line)
        # The waiting function keeps its worker's handle until the capture has
        # landed; its failure edge releases the handle instead.
        assert "xrt_native_task_unwind_release(" in text
        assert "xrt_native_scope_finish_capture(" in text
        executable = work / ("capture.exe" if os.name == "nt" else "capture")
        built = run("build", [xray, "build", "--native", program, "-o", executable])
        assert built[0] == 0 and not built[2] and executable.is_file(), built
        expected = (0, b"capture owners\ncapture task owners\ncapture task cancellation\n"
                    b"scoped capture owners\n"
                    b"capture worker retired\ncapture worker retired\ncancelled capture scope retired\n"
                    b"one pipe retired\nboth streams retired\n", b"")
        for workers in ("1", "4"):
            options = dict(env, XRAY_WORKERS=workers)
            vm = run(f"vm-{workers}", [xray, "run", program], options)
            native = run(f"native-{workers}", [executable], options)
            assert vm == native == expected, (workers, vm, native)
            print(f"capture owner and genuine dual drain matched with {workers} worker(s)")

        # Waiting for a result cannot turn a worker panic into a task value.
        for verifier, message in (("verifyFailedCaptureTask", b"capture worker failed"),
                                  ("verifyFailedCaptureTaskResult", b"capture worker failed"),
                                  ("verifyFailedCaptureScope", b"scoped capture worker failed"),
                                  ("verifyFailedCaptureScopeResult", b"scoped capture worker failed")):
            fatal = work / f"{verifier}.xr"
            fatal.write_text(f"import os\nos.{verifier}()\n", encoding="utf-8", newline="\n")
            product = work / (f"{verifier}.exe" if os.name == "nt" else verifier)
            built = run(f"{verifier}-build", [xray, "build", "--native", fatal, "-o", product])
            assert built[0] == 0 and not built[2] and product.is_file(), built
            vm = run(f"{verifier}-vm", [xray, "run", fatal])
            native = run(f"{verifier}-native", [product])
            assert vm == native and vm[0] == 1 and not vm[1], (verifier, vm, native)
            assert vm[2].startswith(b"[Uncaught Panic] E0445: " + message + b"\n"), (verifier, vm)
            print(f"{verifier} ended both products with the fatal report")

        duplicate = work / "duplicate.xr"
        duplicate.write_text("import os\nos.verifyDuplicateCapture()\n", encoding="utf-8", newline="\n")
        module.write_text(code + """
export fn verifyDuplicateCapture() {
    scope {
        const pending = go capturedAfter(1, 1)
        await pending
        await pending
    }
}
""", encoding="utf-8", newline="\n")
        rejected = work / "rejected"
        vm = run("duplicate-scope-vm", [xray, "run", duplicate])
        native = run("duplicate-scope-native", [xray, "build", "--native", duplicate, "-o", rejected])
        require_refusal(xray, "test_lir_cli_os_capture_return/duplicate", duplicate,
                        b"task scope with non-linear body control flow", (vm, native), (rejected,), stdlib=stdlib)

        module.write_text(code.replace("_CapturedOutput", "_OtherOutput"), encoding="utf-8", newline="\n")
        direct = work / "direct.xr"
        direct.write_text("import os\nos.verifyCaptures()\n", encoding="utf-8", newline="\n")
        def check_direct_result(label, source):
            product = work / (label + (".exe" if os.name == "nt" else ""))
            built = run(label + "-build", [xray, "build", "--native", source, "-o", product])
            assert built[0] == 0 and not built[2] and product.is_file(), built
            vm = run(label + "-vm", [xray, "run", source])
            native = run(label + "-native", [product])
            assert vm == native == (0, b"capture owners\n", b""), (label, vm, native)

        check_direct_result("renamed-direct", direct)

        scoped = work / "scoped.xr"
        scoped.write_text("import os\nos.verifyScopedCapture()\n", encoding="utf-8", newline="\n")
        vm = run("unrelated-scope-vm", [xray, "run", scoped])
        native = run("unrelated-scope-native", [xray, "build", "--native", scoped, "-o", rejected])
        require_refusal(xray, "test_lir_cli_os_capture_return/scoped", scoped,
                        b"task scope with an unsupported observed result", (vm, native), (rejected,), stdlib=stdlib)

        foreign = work / "foreign.xr"
        carrier = code[code.index("final class _CapturedOutput"):code.index("// A capture limit")]
        show = code[code.index("fn capturedAfter("):code.index("export fn verifyCaptureTasks(")]
        foreign.write_text("import time\n" + carrier + show + "verifyCaptures()\n", encoding="utf-8", newline="\n")
        check_direct_result("foreign-direct", foreign)

        # Use the published module for the direct caller of os.exec. Each real
        # child writes a MiB to both pipes even when the retained limit is zero.
        module.write_bytes((root / "stdlib/os/os.xr").read_bytes())
        exec_probe = root / "tests/fixtures/lir_cli/os_capture_return/exec_result_suspend.xr"
        exec_c = work / "exec-result.c"
        emitted = run("exec-result-c", [xray, "build", "-c", exec_probe, "-o", exec_c])
        assert emitted[0] == 0 and not emitted[2], emitted
        generated = exec_c.read_text(encoding="utf-8")
        assert "xrt_native_task_receive_exec_result(dependency, false, &xrl_value_image" in generated
        assert "xrt_native_task_receive_exec_result(dependency, true, &xrl_value_image" in generated
        assert "XrtManagedHeader *xrl_made = xrt_native_task_receive_exec_result(" in generated
        assert all("XrtNativeFileResult" not in line for line in generated.splitlines()
                   if "xrt_native_task_receive_exec_result(" in line)
        # Retain the second caller across a real call boundary.
        body, call, tail = exec_probe.read_text(encoding="utf-8").rpartition("\ncheckExec()")
        assert call and not tail.strip()
        wrapped = work / "exec-wrapped.xr"
        wrapped.write_text(body + '\nfn invokeExec() { checkExec() }\ninvokeExec()\n',
                           encoding="utf-8", newline="\n")
        for label, probe in (("exec-result", exec_probe), ("exec-wrapped", wrapped)):
            native_exec = work / (label + (".exe" if os.name == "nt" else ""))
            built = run(f"{label}-native", [xray, "build", "--native", probe, "-o", native_exec])
            assert built[0] == 0 and not built[2] and native_exec.is_file(), built
            for workers in ("1", "4"):
                options = dict(env, XRAY_WORKERS=workers, XRAY_OS_CAPTURE_PYTHON=sys.executable,
                               XRAY_OS_CAPTURE_CHILD=str(child))
                for product, command in (("vm", [xray, "run", probe]), ("native", [native_exec])):
                    result = run(f"{label}-{product}-{workers}", command, options)
                    assert result == (0, b"both ExecResult owners survived native suspension\n", b""), (
                        label, product, workers, result)


if __name__ == "__main__":
    main()
