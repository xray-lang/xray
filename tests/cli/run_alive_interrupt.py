#!/usr/bin/env python3
"""SIGINT while the end of a program waits for its tasks, on the VM and natively.

Each case waits for the timed report, so its tasks have reached the state the
report shows, then sends SIGINT. With SIGINT at its default action the program
lists the tasks again and dies by SIGINT; with SIGINT ignored, as it may be
inherited, the program prints nothing more and goes on until it is killed.
"""
import argparse
import os
import signal
import subprocess
import sys
import time
from pathlib import Path

# The report's subject, what ended, and its task rows.
CASES = {
    "running": ("2 tasks keep", "the top-level code ended",
                "  task 1 (spin) started at {source}:15:1-15:1: running\n"
                "  task 2 (waiter) started at {source}:16:1-16:1: waits at {source}:11:5-11:5\n"),
    "cancelled": ("1 cancelled background task keeps", "the end of the program cancelled it",
                  "  task 1 (busy) started at {source}:10:1-10:1: running\n"),
}
WARNING = ("[Warning] task #1 (busy) still runs 100 ms after its cancellation, started at {source}:10:1; "
           "call Task.checkCancelled() in its loop\n")


def drain(stream, buffer, until, deadline):
    while until not in buffer and time.monotonic() < deadline:
        chunk = stream.read()
        if chunk:
            buffer += chunk.decode()
        else:
            time.sleep(0.02)
    return buffer


def run_case(command, environment, name, source, disposition):
    subject, when, rows = CASES[name]
    timed = "[Note] " + subject + " the program running 200 ms after " + when + "\n"
    rows = rows.format(source=source)
    process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=environment,
                               preexec_fn=lambda: signal.signal(signal.SIGINT, disposition))
    os.set_blocking(process.stderr.fileno(), False)
    error = drain(process.stderr, "", rows, time.monotonic() + 60)
    if rows not in error:
        process.kill()
        process.communicate()
        return "no timed report: " + repr(error)
    process.send_signal(signal.SIGINT)
    if disposition == signal.SIG_IGN:
        error = drain(process.stderr, error, "interrupted", time.monotonic() + 0.5)
        process.kill()
        output, rest = process.communicate()
        if process.returncode != -signal.SIGKILL:
            return "ignored SIGINT ended the program with " + str(process.returncode)
        expected_returncode = -signal.SIGKILL
        interrupted = ""
    else:
        try:
            output, rest = process.communicate(timeout=60)
        except subprocess.TimeoutExpired:
            process.kill()
            process.communicate()
            return "SIGINT did not end the program"
        expected_returncode = -signal.SIGINT
        interrupted = "[Note] interrupted: " + subject + " the program running after " + when + "\n" + rows
    error += rest.decode()
    expected = (WARNING.format(source=source) if name == "cancelled" else "") + timed + rows + interrupted
    if process.returncode != expected_returncode:
        return "exit " + str(process.returncode)
    if output.decode() != "root done\n":
        return "stdout " + repr(output.decode())
    if error != expected:
        return "stderr " + repr(error) + "\nexpected " + repr(expected)
    return None


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--compiler", help="Use this native C provider")
    args = parser.parse_args()
    binary, root = args.binary.resolve(), args.root.resolve()
    args.output.mkdir(parents=True, exist_ok=True)
    environment = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1", XRAY_BACKTRACE="0",
                       XRAY_ALIVE_REPORT_MS="200")
    failures = []
    for name in CASES:
        source = str(root / "tests/fixtures/lir_cli/alive_interrupt" / (name + ".xr"))
        executable = args.output / name
        build = [str(binary), "build", "-o", str(executable), source]
        if args.compiler:
            build[2:2] = ["--cc", args.compiler]
        built = subprocess.run(build, capture_output=True, timeout=180)
        if built.returncode != 0:
            failures.append((name, "build", built.stderr.decode()))
            continue
        for backend, command in (("vm", [str(binary), "run", source]), ("native", [str(executable)])):
            for label, disposition in (("default", signal.SIG_DFL), ("ignored", signal.SIG_IGN)):
                problem = run_case(command, environment, name, source, disposition)
                if problem:
                    failures.append((name, backend + "-" + label, problem))
    for failure in failures:
        print(failure)
    if failures:
        sys.exit(1)
    print("alive interrupt cases passed")


if __name__ == "__main__":
    main()
