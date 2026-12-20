"""Run child process ownership in the VM and a native executable."""
from __future__ import annotations

import argparse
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

# More children than the sixty-four that one process could once start, first
# one after another and then all at once.
MANY = """import { Process, ProcessOptions } from sys

var finished = 0
for (var i = 0; i < 80; i++) {
    const child = Process.spawn(@shell@, [@prefix@, "exit ${i % 50}"], ProcessOptions())
    if (child == null) { print("sequential refusal ${i}"); break }
    if (child!.wait() == i % 50) { finished += 1 }
}
print("sequential ${finished}")

var live: Array<Process> = []
for (var i = 0; i < 70; i++) {
    const child = Process.spawn(@shell@, [@prefix@, "exit 7"], ProcessOptions())
    if (child == null) { print("parallel refusal ${i}"); break }
    live.push(child!)
}
finished = 0
for (child in live) { if (child.wait() == 7) { finished += 1 } }
print("parallel ${finished}")
"""
MANY_OUTPUT = "sequential 80\nparallel 70\n"

# A launch that the host refuses is an ordinary result, never a fatal error.
REFUSED = """import os
import { Process, ProcessOptions } from sys

const none: Array<string> = []
const nul: Array<string> = ["a\\0b"]
fn probe(label: string, program: string, args: Array<string>, cwd: string? = null) {
    const child = Process.spawn(program, args, ProcessOptions(cwd))
    print("${label} ${child == null ? "refused" : "started"}")
}
probe("missing name", "xray-no-such-program", none)
probe("missing path", @missing@, none)
probe("empty name", "", none)
probe("plain text file", @plain@, none)
probe("directory", @directory@, none)
probe("NUL in name", "sh\\0suffix", none)
probe("NUL in argument", @shell@, nul)
probe("missing directory", @shell@, none, @missing@)

const child = Process.spawn(@shell@, [@prefix@, "exit 3"], ProcessOptions())!
print("signalable ${os.kill(child.id(), 0)}")
const first = child.wait()
print("exit ${first} then ${child.wait()} signalable ${os.kill(child.id(), 0)}")
// Neither id names one process, although kill(2) would accept both.
print("group ${os.kill(0, 0)} everyone ${os.kill(-1, 0)} self ${os.kill(os.getpid(), 0)}")
"""
REFUSED_OUTPUT = """missing name refused
missing path refused
empty name refused
plain text file refused
directory refused
NUL in name refused
NUL in argument refused
missing directory refused
signalable true
exit 3 then -1 signalable false
group false everyone false self true
"""

# A finished child leaves what it started alone, a detached child outlives the
# program, and a child that nobody waited for does not.
LIFETIME = """import { Process, ProcessOptions } from sys

print("parent ${Process.spawn(@python@, [@helper@, "parent", @survivor@], ProcessOptions())!.wait()}")
const detached = Process.spawn(@python@, [@helper@, "mark", @detached@],
    ProcessOptions(null, null, null, null, null, true))!
print("detached ${detached.id() > 0} ${detached.wait()}")
const owned = Process.spawn(@python@, [@helper@, "mark", @owned@], ProcessOptions())!
print("owned ${owned.tryWait() == null}")
"""
LIFETIME_OUTPUT = "parent 6\ndetached true -1\nowned true\n"

# The limit falls inside a chunk, and every retained byte must be the one that
# the child wrote at that position.
CAPTURE = """import os

const limit = 1000003
const result = os.exec(@command@, limit)!
var wrong = 0
for (var i = 0; i < len(result.stdout); i++) {
    if ((result.stdout[i] as i64) != i % 256) { wrong += 1 }
}
print("${len(result.stdout)} ${result.stdoutTruncated} ${wrong}")
print("${result.stderr} ${result.stderrTruncated} ${result.exitCode}")
"""
CAPTURE_OUTPUT = "1000003 true 0\n[0, 255] false 4\n"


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
        env = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")

        def run(label, argv):
            stdout, stderr = work / f"{label}.stdout", work / f"{label}.stderr"
            with stdout.open("wb") as out, stderr.open("wb") as err:
                status = run_child(list(map(str, argv)), cwd=work, env=env, stdin=subprocess.DEVNULL,
                                   stdout=out, stderr=err, timeout=60)
            return status, stdout.read_bytes().replace(b"\r\n", b"\n"), stderr.read_bytes()

        def check(name, source, expected, after=lambda product: None):
            """Compile once per product, because the marks differ."""
            for product in ("vm", "native"):
                marks = {key: work / f"{product}-{key}" for key in ("survivor", "detached", "owned")}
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
                result = run(f"{name}-{product}", command)
                assert result == (0, expected.encode(), b""), (name, product, result)
                after(marks)
            print(f"{name} matched in both products")

        def check_marks(marks):
            deadline = time.monotonic() + 20
            while not (marks["survivor"].exists() and marks["detached"].exists()):
                assert time.monotonic() < deadline, [path.name for path in marks.values() if not path.exists()]
                time.sleep(0.02)
            time.sleep(0.7)
            assert not marks["owned"].exists(), "an abandoned child outlived its program"

        check("many", MANY, MANY_OUTPUT)
        check("refused", REFUSED, REFUSED_OUTPUT)
        check("lifetime", LIFETIME, LIFETIME_OUTPUT, check_marks)
        check("capture", CAPTURE, CAPTURE_OUTPUT)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
