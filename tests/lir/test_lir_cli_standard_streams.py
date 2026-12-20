"""Verify redirected standard streams as exact bytes on both execution paths."""

import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import proc


def main():
    cli, root = (Path(arg).resolve() for arg in sys.argv[1:3])
    env = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
    env.pop("XRAY_WORKERS", None)
    fixtures = root / "tests/fixtures"
    text = root / "tests/diff/cases/semantics/stdlib/io_read_stdin_shared_core.xr"
    payload = b"\0\r\n\x1a\xff"
    large = b"alpha\n" + b"e" * 262144 + b"\nbeta\nomega\n"
    cases = {
        text: [
            (text.with_suffix(".stdin").read_bytes(), b"20\nfalse\nfalse\nfalse\n", b""),
            (text.with_suffix(".xr.stdin").read_bytes(), b"23\ntrue\ntrue\ntrue\n", b""),
            (large, b"262162\ntrue\ntrue\ntrue\n", b""),
            (b"", b"0\nfalse\nfalse\nfalse\n", b""),
        ],
        fixtures / "io_stdin_binary.xr": [(b"\0\x1a\xffA\n", b"true\n" * 3, b"")],
        fixtures / "io_raw_streams.xr": [(b"", b"stdout-without-newline", b"stderr-without-newline")],
        fixtures / "io_borrowed_streams.xr": [
            (b"x" + payload, b"write to stdin: cannot write <stdin>: file is not open for writing\n"
             b"read from stdout: cannot read <stdout>: file is not open for reading\nclose stdin done\n"
             b"read after close: cannot read <stdin>: file is closed\nclose alias done\n"
             b"write after close: cannot write <stdout>: file is closed\nclose again done\n" + payload +
             b"again\n", b"error\n"),
        ],
    }
    with TemporaryDirectory(prefix="xray-streams-") as directory:
        work = Path(directory)
        for source, samples in cases.items():
            native = work / (source.stem + (".exe" if os.name == "nt" else ""))
            build = proc.run([cli, "build", "--native", source, "-o", native], cwd=work, env=env, timeout=30)
            if not build.ok or not native.is_file():
                raise AssertionError((source, build.returncode, build.timed_out, build.stdout, build.stderr))
            for stdin, stdout, stderr in samples:
                for command in ([cli, "run", source], [native]):
                    result = proc.run(command, stdin=stdin, cwd=work, env=env, timeout=30)
                    if not result.ok or result.stdout != stdout or result.stderr != stderr:
                        raise AssertionError((result.argv, len(stdin), result.returncode, result.timed_out,
                                              result.stdout, result.stderr, stdout, stderr))


if __name__ == "__main__":
    main()
