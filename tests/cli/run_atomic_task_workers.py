"""Check native parallel Atomic tasks and the serialized paths."""

import os
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import proc

# With two workers the wait must outlast a busy machine. One worker counts the
# whole limit before the other task can run, and a sanitizer makes each step
# many times slower, so that run gets the same program with a short limit.
LONG_WAIT, SHORT_WAIT = "2000000000", "8000000"


def main():
    binary, source, gap, timer, serial, checkpoint = (Path(value).resolve() for value in sys.argv[1:7])
    compiler = sys.argv[7]
    environment = dict(os.environ, NO_COLOR="1")
    if os.name == "nt":
        environment["PATH"] = str(binary.parent) + os.pathsep + environment.get("PATH", "")

    with tempfile.TemporaryDirectory(prefix="xray-atomic-workers-") as directory:
        work = Path(directory)

        def run(command, expected=None, **settings):
            result = proc.run(command, cwd=work, env=dict(environment, **settings), timeout=30)
            assert result.returncode == 0 and not result.timed_out, (result.argv, result.stderr)
            if expected is not None:
                assert result.stdout == expected and not result.stderr, (result.argv, result.stdout, result.stderr)

        def short_wait(fixture):
            text = fixture.read_text(encoding="utf-8")
            assert text.count(LONG_WAIT) == 2, fixture
            copy = work / (fixture.stem + "_short.xr")
            copy.write_bytes(text.replace(LONG_WAIT, SHORT_WAIT).encode("utf-8"))
            return copy

        def check_native(fixture, outputs, atomic_count=2):
            """Build the program once and run it with each count of workers."""
            c_file = work / (fixture.stem + ".c")
            native = work / (fixture.stem + (".exe" if os.name == "nt" else ""))
            run([binary, "build", "-c", fixture, "-o", c_file])
            emitted = c_file.read_text(encoding="utf-8")
            assert emitted.count("xrt_native_task_spawn_atomic_arguments_status(") == atomic_count
            assert emitted.count("xrt_native_task_spawn_arguments_status(") == 1
            run([binary, "build", fixture, "-o", native, "--cc", compiler])
            for workers, expected in outputs.items():
                run([native], expected, XRAY_WORKERS=workers)

        check_native(source, {"2": b"42\n2\n"})
        check_native(short_wait(source), {"1": b"1\n2\n"})
        check_native(gap, {"2": b"7\n42\n"})
        check_native(short_wait(gap), {"1": b"7\n1\n"})
        check_native(timer, {"2": b"1\n42\n", "1": b"1\n-1\n"}, atomic_count=1)
        run([binary, "run", serial], b"42\n", XRAY_WORKERS="2")
        # The root cancels the already resumed worker during its atomic loop.
        check_native(checkpoint, {"2": b"2\n"}, atomic_count=0)
        run([binary, "run", checkpoint], b"2\n", XRAY_WORKERS="2")


if __name__ == "__main__":
    main()
