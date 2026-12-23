"""Run child process ownership in the VM and a native executable."""
from __future__ import annotations

import argparse
from contextlib import contextmanager
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import time

WINDOWS = os.name == "nt"
# A bare name, so that every launch also exercises the search path.
SHELL, SHELL_ARGS = ("cmd.exe", ["/D", "/C"]) if WINDOWS else ("sh", ["-c"])

HELPER = """import subprocess, sys, time
from pathlib import Path
mode, mark = sys.argv[1], Path(sys.argv[2])
if mode == 'bytes':
    sys.stdout.buffer.write(bytes(range(256)) * 12000)
    sys.stderr.buffer.write(b'\\0\\xff')
    sys.exit(4)
if mode == 'parent':
    subprocess.Popen([sys.executable, __file__, 'mark', str(mark)], stdin=subprocess.DEVNULL,
                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    sys.exit(6)
time.sleep(0.5)
mark.write_text('done', encoding='utf-8')
"""

# The start of every program: how a child ended, as text.
SHOW = """import os

fn show(status: os.ExitStatus) -> string {
    return match (status) {
        os.ExitStatus.Exited { code } => "exit ${code}",
        os.ExitStatus.Signaled { signal } => "signal ${signal}",
    }
}
"""

# More children than the sixty-four that one process could once start, first
# one after another and then all at once.
MANY = SHOW + """
fn main() throws(os.ProcessError) {
    var finished = 0
    for (var i = 0; i < 80; i++) {
        const child = os.start(@shell@, [@prefix@, "exit ${i % 50}"])
        if (show(child.wait()) == "exit ${i % 50}") { finished += 1 }
    }
    print("sequential ${finished}")

    var live: Array<os.Process> = []
    for (var i = 0; i < 70; i++) { live.push(os.start(@shell@, [@prefix@, "exit 7"])) }
    finished = 0
    for (child in live) { if (show(child.wait()) == "exit 7") { finished += 1 } }
    print("parallel ${finished}")
}

main()
"""
MANY_OUTPUT = "sequential 80\nparallel 70\n"

# A launch that the host refuses is an ordinary error, and it says which
# refusal it was.
REFUSED = "import { Path } from path\n" + SHOW + """
fn name(error: os.ProcessError) -> string {
    return match (error) {
        os.ProcessError.NotFound { program } => "not found (${program == @missing@})",
        os.ProcessError.PermissionDenied { program } => "not permitted",
        os.ProcessError.NotExecutable { program } => "not executable",
        os.ProcessError.BadDirectory { path } => "bad directory (${path == @missing@})",
        os.ProcessError.Failed { action, reason } => "failed: ${reason}",
    }
}
fn probe(label: string, program: string, args: Array<string>, cwd: Path? = null) {
    var answer = "started"
    try { os.start(program, args, cwd: cwd) } catch (error) { answer = name(error) }
    print("${label}: ${answer}")
}
probe("missing name", "xray-no-such-program", [])
probe("missing path", @missing@, [])
probe("empty name", "", [])
probe("plain text file", @plain@, [])
probe("directory", @directory@, [])
probe("NUL in name", "sh\\0suffix", [])
probe("NUL in argument", @shell@, ["a\\0b"])
probe("missing directory", @shell@, [], Path(@missing@))

fn collected(program: string) {
    var answer = "ran"
    try { os.run(program) } catch (error) { answer = name(error) }
    print("run ${answer}")
}
collected(@missing@)

fn main() throws(os.ProcessError) {
    const child = os.start(@shell@, [@prefix@, "exit 3"])
    print("signalable ${os.kill(child.pid(), 0)}")
    print("${show(child.wait())} then ${show(child.wait())} ${child.tryWait()!.isSuccess()}")
    print("signalable ${os.kill(child.pid(), 0)} ${child.kill()}")
    // Neither id names one process, although kill(2) would accept both.
    print("group ${os.kill(0, 0)} everyone ${os.kill(-1, 0)} self ${os.kill(os.pid(), 0)}")
}
main()
"""
NUL = "failed: an argument or a variable holds a NUL, or a variable has no valid name"
# Windows looks into a file that is not a program, and refuses a directory.
PLAIN = "not executable" if WINDOWS else "not permitted"
REFUSED_OUTPUT = """missing name: not found (false)
missing path: not found (true)
empty name: not found (false)
plain text file: @plain@
directory: not permitted
NUL in name: @nul@
NUL in argument: @nul@
missing directory: bad directory (true)
run not found (true)
signalable true
exit 3 then exit 3 false
signalable false false
group false everyone false self true
"""

# A finished child leaves what it started alone, a detached child outlives the
# program, and a child that nobody waited for does not.
LIFETIME = SHOW + """
fn main() throws(os.ProcessError) {
    print("parent ${show(os.start(@python@, [@helper@, "parent", @survivor@]).wait())}")
    print("detached ${os.startDetached(@python@, [@helper@, "mark", @detached@]) > 0}")
    const owned = os.start(@python@, [@helper@, "mark", @owned@])
    print("owned ${owned.tryWait() == null}")
}
main()
"""
LIFETIME_OUTPUT = "parent exit 6\ndetached true\nowned true\n"

# The limit falls inside a chunk, and every retained byte must be the one that
# the child wrote at that position. The program saves them and we compare: a
# loop over a million elements measures the build, not the capture.
CAPTURE_LIMIT = 1000003
CAPTURE = "import io\nimport { Path } from path\n" + SHOW + """
fn main() throws(os.ProcessError) {
    const limit = @limit@
    const result = os.run(@python@, [@helper@, "bytes", "-"], maxOutputBytes: limit)
    const kept = result.stdout
    try! io.writeFileBytes(Path(@captured@), kept[:])
    print("${len(kept)} ${result.stdoutTruncated} ${kept[limit - 1]}")
    print("${result.stderr} ${result.stderrTruncated} ${show(result.status())}")
    const shell = os.runShell(@command@, maxOutputBytes: 0)
    print("${len(shell.stdout)} ${shell.stdoutTruncated} ${len(shell.stderr)} ${shell.status().isSuccess()}")
}
main()
"""
CAPTURE_OUTPUT = "1000003 true 66\n[0, 255] false exit 4\n0 true 0 false\n"

# Every kind of input reaches the child as it is, over three pipes at once.
ARGV = "import { Path } from path\n" + SHOW + """
fn main() throws(os.ProcessError) {
    const program = try! os.env("XRAY_PROCESS_PROBE_EXE")!
    const cwd = os.platform() == os.Platform.Windows ? try! os.env("SystemRoot")! : "/"
    const args = ["-I", try! os.env("XRAY_PROCESS_PROBE_SCRIPT")!, cwd, "quoted \\"value\\\\", ""]
    const environment: Map<string, string> = {"XRAY_ARGV_FRAME_MESSAGE": "from argv", "XRAY_UNUSED": "other"}
    const input = os.pipe()
    const out = os.pipe()
    const err = os.pipe()
    const child = os.start(program, args, cwd: Path(cwd), env: environment,
        stdin: input.reader, stdout: out.writer, stderr: err.writer)
    // The child has these ends now, so this side of them is closed.
    print("${len(input.reader.read())} ${out.writer.write([1 as u8])}")
    print(input.writer.write([65, 66, 67, 0, 128, 255]))
    input.writer.close()
    print(out.reader.readAll())
    print(err.reader.readAll())
    print(show(child.wait()))
}
main()
"""
ARGV_OUTPUT = ("0 false\ntrue\n[102, 114, 111, 109, 32, 97, 114, 103, 118, 32, 65, 66, 67, 0, 128, 255]\n"
               "[255, 128, 0, 10]\nexit 23\n")


def check_timeout(run_child, argv, cwd, label, env):
    """A runner that gives up on a program also ends the child in its own group."""
    import fcntl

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


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    xray, root, output = (item.resolve() for item in (args.binary, args.root, args.output))
    sys.path.insert(0, str(root / "scripts"))
    from xray_process import run_child

    output.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix="process-lifecycle-", dir=output) as directory:
        work = Path(directory)
        helper, plain = work / "helper.py", work / "plain.txt"
        helper.write_text(HELPER, encoding="utf-8", newline="\n")
        plain.write_text("text\n", encoding="utf-8", newline="\n")
        env = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1",
                   XRAY_PROCESS_PROBE_EXE=sys.executable, XRAY_PROCESS_PROBE_SCRIPT=str(
                       root / "tests/fixtures/lir_cli/process_lifecycle/argv_child.py"))

        def run(label, argv, start=run_child):
            stdout, stderr = work / f"{label}.stdout", work / f"{label}.stderr"
            with stdout.open("wb") as out, stderr.open("wb") as err:
                status = start(list(map(str, argv)), cwd=work, env=env, stdin=subprocess.DEVNULL,
                               stdout=out, stderr=err, timeout=60)
            return status, stdout.read_bytes().replace(b"\r\n", b"\n"), stderr.read_bytes()

        def check(name, source, expected, after=lambda product: None):
            """Compile once per product, because the marks differ."""
            for product in ("vm", "native"):
                marks = {key: work / f"{product}-{key}" for key in ("survivor", "detached", "owned", "captured")}
                values = {"shell": SHELL, "missing": str(work / "missing"), "plain": str(plain),
                          "directory": str(work), "python": sys.executable, "helper": str(helper),
                          "command": subprocess.list2cmdline([sys.executable, str(helper), "bytes", "-"]),
                          **{key: str(path) for key, path in marks.items()}}
                text = source.replace("@prefix@", ", ".join(map(json.dumps, SHELL_ARGS)))
                for key, value in values.items():
                    text = text.replace(f"@{key}@", json.dumps(value))
                program = work / f"{name}-{product}.xr"
                program.write_text(text, encoding="utf-8", newline="\n")
                command = [xray, "run", program]
                if product == "native":
                    executable = work / (f"{name}.exe" if WINDOWS else name)
                    built = run(f"{name}-build", [xray, "build", "--native", program, "-o", executable])
                    assert built[0] == 0 and executable.is_file(), (name, built)
                    command = [executable]
                # On Windows run_child ends every process that the program leaves
                # behind, and the lifetime program is about those.
                result = run(f"{name}-{product}", command, subprocess.call if name == "lifetime" else run_child)
                assert result == (0, expected.encode(), b""), (name, product, result)
                after(marks)
                if name == "argv" and sys.platform == "linux":
                    check_timeout(run_child, command, work, product, env)
            print(f"{name} matched in both products")

        def check_marks(marks):
            deadline = time.monotonic() + 20
            while not (marks["survivor"].exists() and marks["detached"].exists()):
                assert time.monotonic() < deadline, [path.name for path in marks.values() if not path.exists()]
                time.sleep(0.02)
            time.sleep(0.7)
            assert not marks["owned"].exists(), "an abandoned child outlived its program"

        def check_captured(marks):
            wanted = (bytes(range(256)) * (CAPTURE_LIMIT // 256 + 1))[:CAPTURE_LIMIT]
            assert marks["captured"].read_bytes() == wanted, "the capture differs from what the child wrote"

        check("many", MANY, MANY_OUTPUT)
        check("refused", REFUSED, REFUSED_OUTPUT.replace("@plain@", PLAIN).replace("@nul@", NUL))
        check("lifetime", LIFETIME, LIFETIME_OUTPUT, check_marks)
        check("capture", CAPTURE.replace("@limit@", str(CAPTURE_LIMIT)), CAPTURE_OUTPUT, check_captured)
        check("argv", ARGV, ARGV_OUTPUT)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
