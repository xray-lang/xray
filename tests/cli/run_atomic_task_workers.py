"""Check native parallel Atomic tasks and the serialized paths."""

import os
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import proc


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

        def check_native(fixture, parallel, single, atomic_count=2, ordinary_spawn="xrt_native_task_spawn_arguments_status"):
            c_file = work / (fixture.stem + ".c")
            native = work / (fixture.stem + (".exe" if os.name == "nt" else ""))
            run([binary, "build", "-c", fixture, "-o", c_file])
            emitted = c_file.read_text(encoding="utf-8")
            assert emitted.count("xrt_native_task_spawn_atomic_arguments_status(") == atomic_count
            assert emitted.count(ordinary_spawn + "(") == 1
            run([binary, "build", fixture, "-o", native, "--cc", compiler])
            run([native], parallel, XRAY_WORKERS="2")
            if single is not None:
                run([native], single, XRAY_WORKERS="1")

        check_native(source, b"42\n2\n", b"1\n2\n")
        check_native(gap, b"7\n42\n", b"7\n1\n")
        check_native(timer, b"1\n42\n", b"1\n-1\n", atomic_count=1, ordinary_spawn="xrt_native_task_spawn_owned_status")
        run([binary, "run", serial], b"42\n", XRAY_WORKERS="2")
        # The root cancels the already resumed worker during its atomic loop.
        check_native(checkpoint, b"2\n", None, atomic_count=0)
        run([binary, "run", checkpoint], b"2\n", XRAY_WORKERS="2")


if __name__ == "__main__":
    main()
