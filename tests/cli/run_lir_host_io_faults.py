"""Check that file operations report every refusal and lose nothing on both backends."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile

WAIT_SECONDS = 60
DEPTH = 71


def lines(*texts):
    return "".join(text + "\n" for text in texts).encode("utf-8")


def limits(**wanted):
    """Lower the named limits of the child only. A write past the file size
    limit reports an error once the signal for it is ignored."""
    def apply():
        import resource
        import signal

        signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
        for name, value in wanted.items():
            kind = getattr(resource, name)
            resource.setrlimit(kind, (value, resource.getrlimit(kind)[1]))
    return apply


def run(command, cwd, env, **options):
    result = subprocess.run(list(map(str, command)), cwd=cwd, env=env, timeout=WAIT_SECONDS,
                            stdin=options.pop("stdin", subprocess.DEVNULL),
                            stdout=options.pop("stdout", subprocess.PIPE), stderr=subprocess.PIPE, **options)
    return result.returncode, result.stdout, result.stderr


def check_permission(command, cwd, env):
    closed = cwd / "tree/closed"
    closed.mkdir(parents=True)
    (closed / "inner").write_bytes(b"inner")
    for name in ("closed.txt", "readonly.txt", "target.txt"):
        (cwd / name).write_bytes(name.encode())
    (cwd / "closed.txt").chmod(0)
    (cwd / "readonly.txt").chmod(0o400)
    closed.chmod(0o100)
    try:
        assert run(command, cwd, env) == (0, lines(
            "permission denied: closed.txt", "permission denied: readonly.txt",
            "permission denied: closed.txt", "permission denied: tree/closed",
            "permission denied: tree/closed", "permission denied: tree/closed", "true"), b"")
    finally:
        closed.chmod(0o700)
    assert (cwd / "target.txt").read_bytes() == b"target.txt"
    assert (cwd / "readonly.txt").read_bytes() == b"readonly.txt"


def check_copy(command, cwd, env):
    (cwd / "folder").mkdir()
    (cwd / "target.txt").write_bytes(b"target")
    script = cwd / "script.sh"
    script.write_bytes(b"#!/bin/sh\n")
    script.chmod(0o4750 if os.name != "nt" else stat.S_IREAD)
    mode = stat.S_IMODE(script.stat().st_mode)
    assert run(command, cwd, env) == (0, lines(
        "is a directory: folder", "no such file: missing", "is a directory: folder", "target", "done", "true"), b"")
    copied = cwd / "copied.sh"
    assert (stat.S_IMODE(copied.stat().st_mode), copied.read_bytes()) == (mode, b"#!/bin/sh\n")
    for path in (script, copied):
        path.chmod(stat.S_IREAD | stat.S_IWRITE)


def check_descriptors(command, cwd, env):
    (cwd / "data.txt").write_bytes(b"still readable")
    assert run(command, cwd, env, preexec_fn=limits(RLIMIT_NOFILE=64)) == (0, lines(
        "cannot open data.txt: too many open files", "still readable"), b"")


def full_outcome(reason):
    return (0, lines(f"write: cannot write full.bin: {reason}", f"flush: cannot write full.bin: {reason}",
                     f"write after it: cannot write full.bin: {reason}", f"close: cannot write full.bin: {reason}",
                     f"close: cannot write full.bin: {reason}", "goes on"), b"")


def check_full(command, cwd, env):
    # Each write arrives in part. Darwin counts an append from the start of
    # that write, so it accepts a part of every one.
    limit = 30000
    assert run(command, cwd, env, preexec_fn=limits(RLIMIT_FSIZE=limit)) == full_outcome("file is too large")
    assert (cwd / "full.bin").read_bytes() in (b"A" * limit, b"A" * limit * 3)
    if not Path("/dev/full").exists():
        return
    (cwd / "full.bin").unlink()
    (cwd / "full.bin").symlink_to("/dev/full")
    assert run(command, cwd, env) == full_outcome("no space left")


def check_deep(command, cwd, env):
    longest = len("/".join(["d"] * DEPTH + ["leaf"]))
    assert run(command, cwd, env) == (0, lines(str(DEPTH + 1), str(longest), "false"), b"")
    assert not (cwd / "root").exists()


def check_lines(command, cwd, env):
    """Every line comes back before the next one is sent."""
    with subprocess.Popen(list(map(str, command)), cwd=cwd, env=env, stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
        try:
            for sent, received in ((b"first\n", b"[first]\n"), ("\u7b2c\u4e8c\r\n".encode(), "[\u7b2c\u4e8c]\n".encode()),
                                   (b"\n", b"[]\n")):
                child.stdin.write(sent)
                child.stdin.flush()
                observed = child.stdout.readline()
                assert observed == received, (sent, observed)
            stdout, stderr = child.communicate(b"no end of line", timeout=WAIT_SECONDS)
        finally:
            if child.poll() is None:
                child.kill()
    assert (child.returncode, stdout, stderr) == (0, lines("[no end of line]", "end"), b"")
    result = subprocess.run(list(map(str, command)), cwd=cwd, env=env, input=b"good\n\xff\xfe\nnever read\n",
                            capture_output=True, timeout=WAIT_SECONDS)
    assert (result.returncode, result.stdout, result.stderr) == (
        0, lines("[good]", "not UTF-8 text: <stdin>"), b""), result


def check_order(command, cwd, env):
    expected = lines(*(f"{word} {i}" for i in range(300) for word in ("print", "file", "again", "module")))
    assert run(command, cwd, env) == (0, expected, b"")
    target = cwd / "output"
    with target.open("xb") as stdout:
        assert run(command, cwd, env, stdout=stdout) == (0, None, b"")
    assert target.read_bytes() == expected


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    root, binary = args.root.resolve(), args.binary.resolve()
    fixtures = root / "tests/fixtures/lir_cli/host_io_faults"
    checks = {name.removeprefix("check_"): check for name, check in globals().items() if name.startswith("check_")}
    assert set(checks) == {path.stem for path in fixtures.glob("*.xr")}
    skipped = {}
    if os.name == "nt":
        skipped = dict.fromkeys(("permission", "descriptors", "full"), "Windows has no such limit or mode")
    elif os.geteuid() == 0:
        skipped = {"permission": "every file is open to the superuser"}

    env = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
    args.output.mkdir(parents=True, exist_ok=True)
    failed = []
    with tempfile.TemporaryDirectory(prefix="host-io-faults-", dir=args.output.resolve()) as directory:
        for name, check in checks.items():
            if name in skipped:
                print(f"{name}: not run, {skipped[name]}")
                continue
            source = fixtures / (name + ".xr")
            work = Path(directory) / name
            program = work / ("program.exe" if os.name == "nt" else "program")
            work.mkdir()
            built = run([binary, "build", source, "-o", program], work, env)
            assert built[0] == 0 and not built[2] and program.is_file(), built
            for executor, command in (("VM", [binary, "run", source]), ("native", [program])):
                cwd = work / executor
                cwd.mkdir()
                try:
                    check(command, cwd, env)
                except (AssertionError, subprocess.TimeoutExpired) as error:
                    failed.append(f"{name} on {executor}")
                    print(f"{name} on {executor}: FAIL {error!r}", file=sys.stderr)
            print(f"{name}: checked on both backends")
    if failed:
        raise SystemExit(f"failed: {', '.join(failed)}")


if __name__ == "__main__":
    main()
