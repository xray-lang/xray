"""Qualify the hosted process exit contract using independent subprocesses."""

from __future__ import annotations

import argparse
import errno
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import proc
from xraytest.artifacts import complete_native_artifacts
from xraytest.diagnostics import fixture_stderr
from xraytest.toolchain import CC_DRIVER_MSVC, native_c11_options


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--compiler", type=Path, required=True)
    parser.add_argument("--compiler-id", required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()

    args.output.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="process-exit-", dir=args.output.resolve()))
    env = dict(os.environ, XRAY_STDLIB_PATH=str(args.root.resolve() / "stdlib"), NO_COLOR="1")
    binary, compiler = args.binary.resolve(), args.compiler.resolve()
    suffix = ".exe" if os.name == "nt" else ""
    witness = b"before exit\n"
    print(f"Process exit evidence: {work}", flush=True)
    records = []

    def stage(label, command):
        result = proc.run(command, cwd=work, env=env, timeout=30)
        (work / f"{label}.stdout").write_bytes(result.stdout)
        (work / f"{label}.stderr").write_bytes(result.stderr)
        records.append({"case": label, "argv": result.argv, "exit": result.returncode,
                        "timed_out": result.timed_out})
        (work / "result.json").write_text(json.dumps(records, indent=2) + "\n", encoding="utf-8")
        assert not result.timed_out, label
        return result.returncode, result.stdout, result.stderr

    def write(name, text):
        path = work / name
        path.write_text(text, encoding="utf-8")
        return path

    def build(label, source):
        native = work / (source.stem + suffix)
        result = stage(label + "-build", [binary, "build", "--cc", compiler, source, "-o", native])
        assert result[0] == 0 and native.is_file(), (label, result)
        return native

    version, _, _ = stage("version", [binary, "--version", "--json"])
    assert version == 0
    reference = write("exit-reference.c", """#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
int main(int argc, char **argv) {
    if (argc != 2) return 90;
#ifdef _WIN32
    if (_setmode(_fileno(stdout), _O_BINARY) == -1) return 91;
#endif
    fputs("before exit\\n", stdout);
    exit((int)strtol(argv[1], NULL, 10));
}
""")
    reference_exe = work / ("exit-reference" + suffix)
    msvc = args.compiler_id == "MSVC" or compiler.name.lower() in ("clang-cl", "clang-cl.exe")
    driver = CC_DRIVER_MSVC if msvc else "cc"
    options = native_c11_options(compiler, driver=driver)
    flags = ["/Fe:" + str(reference_exe)] if msvc else ["-o", reference_exe]
    assert stage("reference-build", [compiler, *options, reference, *flags])[0] == 0
    for label, code, c_status in [
        ("default", "", 0), ("positive", "7", 7), ("negative", "-1", -1),
        ("wide", "4294967305", 9), ("sign-bit", "2147483648", -2147483648),
    ]:
        source = write(label + ".xr", f"""import os

fn run() {{
    defer {{ print("guest defer") }}
    print("before exit")
    os.exit({code})
    print("after exit")
}}

run()
""")
        expected = stage(label + "-reference", [reference_exe, str(c_status)])
        assert expected[1:] == (witness, b""), (label, expected)
        native = build(label, source)
        assert stage(label + "-vm", [binary, "run", source]) == expected, label
        assert stage(label + "-native", [native]) == expected, label

    shadow = write("shadow.xr", """fn __exit(code: i64) { print(code) }
__exit(7)
print(9)
""")
    assert stage("shadow-vm", [binary, "run", shadow]) == (0, b"7\n9\n", b"")
    assert stage("shadow-native", [build("shadow", shadow)]) == (0, b"7\n9\n", b"")
    lost = write("lost-output.xr", 'print("a")\nprint("b")\n')
    cleanup = write("cleanup.xr", """import time
import io
fn waiting() -> i64 {
    time.sleep(60000)
    return 1
}
fn run() {
    defer { try! io.writeStderr("outer\\n") }
    defer { print("inner") }
    var pending = go waiting()
    pending.cancel()
    const value = await pending
    print(value)
}
run()
""")
    explicit = write("explicit.xr", """import io
fn attempt(action: fn() throws(io.IoError)) -> string {
    try { action(); return "written" } catch (e: io.IoError) { return io.describe(e) }
}
const first = attempt(() => io.writeStdout("out"))
if (first == "written") {
    print(" " + attempt(() => io.writeStderr("err")))
} else {
    try! io.writeStderr(first)
}
""")
    unwritable = work / "read-only-output"
    unwritable.write_bytes(b"")

    def redirected(label, command, sink, side="stdout"):
        if sink == "pipe":
            # Close the read end before launching the child to avoid a race.
            read_end, write_end = os.pipe()
            os.close(read_end)
            stream = os.fdopen(write_end, "wb", buffering=0)
        else:
            stream = unwritable.open("rb")
        other = "stderr" if side == "stdout" else "stdout"
        with stream:
            result = subprocess.run(command, cwd=work, env=env, timeout=30,
                                    **{side: stream, other: subprocess.PIPE})
        observed = getattr(result, other)
        name = f"{label}-{side}-{sink}"
        (work / f"{name}.{other}").write_bytes(observed)
        (work / f"{name}.exit").write_text(str(result.returncode), encoding="utf-8")
        return result.returncode, observed

    system = "win32=5" if os.name == "nt" else f"errno={errno.EBADF}"
    for source, site in ((lost, "1:1"), (cleanup, "9:13")):
        expected = fixture_stderr(f"xray: output write failed at {{source}}:{site}-{site} [{system}]\n", source)
        native = build("lost" if source == lost else "cleanup", source)
        control = (0, b"a\nb\n", b"") if source == lost else (
            1, b"inner\n", fixture_stderr("outer\n[Uncaught Cancellation] at {source}:11:5-11:5\n", source))
        for executor, command in (("vm", [binary, "run", source]), ("native", [native])):
            label = f"{source.stem}-{executor}"
            assert stage(label, command) == control, label
            assert redirected(label, command, "pipe") == (74, b""), label
            assert redirected(label, command, "readonly") == (74, expected), label

    for executor, command in (("vm", [binary, "run", explicit]), ("native", [build("explicit", explicit)])):
        label = f"explicit-{executor}"
        assert stage(label, command) == (0, b"out written\n", b"err"), label
        readonly = b"permission denied: <std%s>" if os.name == "nt" else (
            b"cannot write <std%s>: file is not open for writing")
        for sink, refused in (("pipe", b"cannot write <std%s>: broken pipe"), ("readonly", readonly)):
            assert redirected(label, command, sink) == (0, refused % b"out"), label
            assert redirected(label, command, sink, "stderr") == (0, b"out " + refused % b"err" + b"\n"), label
    assert not unwritable.read_bytes()

    denied = write("test-owner.xr", """import os
@test
fn refusesExit() { os.exit(17) }

@test
fn keepsRunning() { print("continued"); expectEqual(2 + 2, 4) }
""")
    result = stage("test-owner", [binary, "test", denied])
    # An unbound process exit is fatal, so the file's next test never starts.
    assert result[:2] == (1, b""), result
    assert result[2].startswith(b"XR_RUN_6021: this execution has no receiving binding at unknown source\n"), result
    assert b"the test process ended during @test refusesExit (exit 1), 1 test(s) not run\n" in result[2], result
    assert result[2].endswith(b"xray test: 0 passed, 1 failed, 0 skipped, 1 not run\n"), result
    isolated = stage("test-next", [binary, "test", denied, "--filter", "keepsRunning"])
    assert isolated[0] == 0 and b"continued\n" in isolated[1], isolated
    assert b"1 passed, 0 failed, 1 skipped" in isolated[1] + isolated[2], isolated
    const = write("ctfe.xr", """import os
fn processExit() -> i64 {
    os.exit(17)
    return 42
}
const denied = comptime processExit()
print(denied)
""")
    result = stage("ctfe", [binary, "check", const])
    assert result[0] == 1 and b"`comptime` cannot run this: it only computes from values known while compiling" in result[2], result
    complete_native_artifacts(work)


if __name__ == "__main__":
    main()
