"""Run one source program in foreign C loops through register VM and AOT."""

import argparse
import os
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import platform, proc
from xraytest.toolchain import archive_link_arguments, native_c11_options


def compile_native(args, source, output, driver_name="lir_hosted_run.c"):
    driver = Path(__file__).with_name(driver_name)
    includes = [args.source_root / "include", args.source_root / "src"]
    options = native_c11_options(args.compiler, driver=args.kind)
    libraries = archive_link_arguments(args.library, driver=args.kind)
    if args.kind == "msvc":
        crt = {"MultiThreaded": "/MT", "MultiThreadedDebug": "/MTd",
               "MultiThreadedDLL": "/MD", "MultiThreadedDebugDLL": "/MDd"}[args.msvc_runtime]
        options += ["/nologo", "/utf-8", "/W4", "/WX", "/D_CRT_SECURE_NO_WARNINGS", crt,
                    *("/I" + str(i) for i in includes)]
        link = []
        if args.asan:
            options += ["/fsanitize=address", "/Zi"]
            link.append("/INCREMENTAL:NO")
        if args.ubsan:
            options += ["/clang:-fsanitize=undefined", "/clang:-fno-sanitize=function"]
        if args.ubsan_runtime:
            link.append(args.ubsan_runtime)
        if args.lld_no_tail_merge:
            link.append("/OPT:NOLLDTAILMERGE")
        command = [args.compiler, *options, source, driver, "/Fe:" + str(output),
                   "/link", *libraries, *link]
    else:
        options += ["-Wall", "-Wextra", "-Werror", "-pedantic", *("-I" + str(i) for i in includes)]
        for enabled, name in ((args.asan, "address"), (args.ubsan, "undefined"), (args.tsan, "thread")):
            if enabled:
                options.append("-fsanitize=" + name)
        command = [args.compiler, *options, source, driver, *libraries, "-pthread", "-lm", "-o", output]
    result = proc.run(command, cwd=output.parent, timeout=30)
    assert result.ok and output.is_file(), (command, result.combined_text())


def assert_hosted_pair(args, work, name, status, stdout, stderr=""):
    fixture = (args.source_root / "tests" / "fixtures" / "lir_cli" / "main_host_loop" / (name + ".xr")).resolve()
    raw_path = str(fixture)
    escaped_path = "".join(
        f"\\x{ord(char):02x}" if char == "\\" or ord(char) < 32 or ord(char) == 127 else char
        for char in raw_path
    )
    expected_stderr = stderr.format(path=escaped_path, raw_path=raw_path).encode("utf-8")
    case = work / name
    case.mkdir()
    generated = case / "program.c"
    product = case / platform.exe_name("hosted")
    stdlib = args.source_root / "stdlib"
    command = [args.c_driver, fixture, generated, "--stdlib", stdlib, "--hosted"]
    result = proc.run(command, cwd=case, timeout=30)
    assert result.ok and generated.is_file(), (command, result.combined_text())
    compile_native(args, generated, product)

    env = dict(os.environ, XRAY_WORKERS="1", NO_COLOR="1", XRAY_BACKTRACE="0")
    for mode, command in (("vm", [args.vm_driver, fixture, "--stdlib", stdlib, "--hosted"]),
                          ("native", [product])):
        directory = case / mode
        directory.mkdir()
        result = proc.run(command, cwd=directory, env=env, timeout=30)
        assert not result.timed_out and (result.returncode, result.stdout, result.stderr) == (
            status, stdout, expected_stderr), (name, mode, result.returncode, result.combined_text())
        assert (directory / "host.done").is_file() == (status == 0), (name, mode)
    print(f"{name}: hosted register VM and generated native agree")


def assert_hosted_managed_result(args, work):
    fixture = args.source_root / "tests/fixtures/lir_cli/main_host_loop/managed_result.xr"
    generated = work / "managed.c"
    product = work / platform.exe_name("managed")
    command = [args.c_driver, fixture, generated, "--stdlib", args.source_root / "stdlib",
               "--hosted-root", "produce"]
    result = proc.run(command, cwd=work, timeout=30)
    assert result.ok and generated.is_file(), (command, result.combined_text())
    # The managed root guards its result slot itself; the hosted entry hands it that slot.
    text = generated.read_text(encoding="utf-8")
    assert "xrt_standalone_guard_result((XrtManagedHeader **)context);" in text
    assert "xrl_invoke(&host->result);" in text
    compile_native(args, generated, product, "lir_hosted_managed_run.c")
    result = proc.run([product], cwd=work, timeout=30)
    assert result.ok and not result.stdout and not result.stderr, result.combined_text()
    print("managed result: generated native transfers ownership to the host")


def assert_hosted_task_step_rejected(args, work):
    fixture = args.source_root / "tests/fixtures/lir_cli/main_host_loop/task_step_root.xr"
    generated = work / "task-step.c"
    command = [args.c_driver, fixture, generated, "--stdlib", args.source_root / "stdlib",
               "--hosted-root", "main"]
    result = proc.run(command, cwd=work, timeout=30)
    assert result.returncode == 1 and not result.timed_out and not result.stdout, result.combined_text()
    # The fixture driver writes through the host's text-mode stderr.
    expected = ("C emission: C entry requires a synchronous root driver for the selected task step"
                + os.linesep).encode("utf-8")
    assert result.stderr == expected and not generated.exists(), repr(result.stderr)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--c-driver", type=Path, required=True)
    parser.add_argument("--vm-driver", type=Path, required=True)
    parser.add_argument("--compiler", type=Path, required=True)
    parser.add_argument("--kind", choices=("msvc", "gnu"), required=True)
    parser.add_argument("--library", nargs="+", required=True)
    parser.add_argument("--msvc-runtime", default="MultiThreaded")
    parser.add_argument("--source-root", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--asan", action="store_true")
    parser.add_argument("--ubsan", action="store_true")
    parser.add_argument("--tsan", action="store_true")
    parser.add_argument("--ubsan-runtime")
    parser.add_argument("--lld-no-tail-merge", action="store_true")
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="main-host-loop-", dir=args.work.resolve()) as directory:
        work = Path(directory)
        assert_hosted_pair(args, work, "timer", 0,
                           b"guest root\nhost enter\ntimer start\ntimer resume\nhost return\n")
        assert_hosted_pair(args, work, "timer_rearm", 0,
                           b"host enter\nlate timer cancelled\nearly timer fired\nhost return\n")
        assert_hosted_pair(args, work, "panic", 1,
                           b"guest root\nhost enter\npanic start\nhost quit\nhost return\n",
                           "[Unobserved Panic] task #1 (fail), result 445 at {path}:12:1\n"
                           "    panic at {path}:8:5\n"
                           "[Uncaught Panic] E0445: hosted timer panic\n"
                           "    at {raw_path}:8:5\n")
        assert_hosted_managed_result(args, work)
        assert_hosted_task_step_rejected(args, work)


if __name__ == "__main__":
    main()
