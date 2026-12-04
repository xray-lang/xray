"""Check native parallel Atomic tasks and the serialized paths."""

import os
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import proc


def main():
    binary, source, serial = (Path(value).resolve() for value in sys.argv[1:4])
    compiler = sys.argv[4]
    environment = dict(os.environ, NO_COLOR="1")
    if os.name == "nt":
        environment["PATH"] = str(binary.parent) + os.pathsep + environment.get("PATH", "")

    with tempfile.TemporaryDirectory(prefix="xray-atomic-workers-") as directory:
        work = Path(directory)
        c_file = work / "handshake.c"
        native = work / ("handshake.exe" if os.name == "nt" else "handshake")

        def run(command, expected=None, **settings):
            result = proc.run(command, cwd=work, env=dict(environment, **settings), timeout=30)
            assert result.returncode == 0 and not result.timed_out, (result.argv, result.stderr)
            if expected is not None:
                assert result.stdout == expected and not result.stderr, (result.argv, result.stdout, result.stderr)

        run([binary, "build", "-c", source, "-o", c_file])
        emitted = c_file.read_text(encoding="utf-8")
        assert emitted.count("xrt_native_task_spawn_atomic_arguments(") == 2
        assert emitted.count("xrt_native_task_spawn_arguments(") == 1
        run([binary, "build", source, "-o", native, "--cc", compiler])
        run([native], b"42\n2\n", XRAY_WORKERS="2")
        run([native], b"1\n2\n", XRAY_WORKERS="1")
        run([binary, "run", serial], b"42\n", XRAY_WORKERS="2")


if __name__ == "__main__":
    main()
