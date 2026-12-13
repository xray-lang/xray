"""Exercise shared error cleanup at different owner depths in both backends."""

from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from task362_workloads import grid, write


def failing(payload: bool) -> str:
    worker = grid(8, 4, True).split("print(try!")[0]
    if payload:
        worker = worker.replace("enum Failure { Zero }", "enum Failure { Zero { detail: string } }")
        worker = worker.replace("throw Failure.Zero", 'throw Failure.Zero { detail: "bad-" + string(n) }')
        handler = 'catch (Failure.Zero { detail }) { print(detail) } catch (err) { print("wrong") }'
    else:
        handler = 'catch (err: Failure) { print("zero") }'
    return "import runtime\n" + worker + f"""fn exercise() {{
    try {{ print(grid(8)) }} {handler}
    try {{ print(grid(31)) }} {handler}
}}
exercise()
const warm = runtime.liveBytes()
exercise()
print(runtime.liveBytes() == warm)
"""


def check(command, output=None):
    run = subprocess.run(command, capture_output=True, timeout=60)
    if run.returncode or run.stderr or (output is not None and run.stdout.replace(b"\r\n", b"\n") != output):
        raise AssertionError((command, run.returncode, run.stdout, run.stderr))


def main(binary: str, directory: Path):
    with tempfile.TemporaryDirectory(dir=directory) as tmp:
        root = Path(tmp)
        generated = root / "grid.c"
        for depth in (1, 4, 8, 16):
            for points in (1, 4, 16) if depth <= 8 else (1,):
                source = write(root / "grid.xr", grid(depth, points, True))
                check([binary, "build", "-c", source, "-o", generated])
                body = generated.read_bytes()
                # Each extra point at the same depth has the very same live set.
                clears = body.count(b"xrt_managed_home_clear(")
                if body.count(b" / ") != depth * points or clears != 4 * depth:
                    raise AssertionError((depth, points, clears))
        for payload in (False, True):
            source = write(root / "error.xr", failing(payload))
            expected = (b"bad-0\n" if payload else b"zero\n") * 4 + b"true\n"
            check([binary, "run", source], expected)
            exe = root / ("error.exe" if sys.platform == "win32" else "error")
            check([binary, "build", "--native", source, "-o", exe])
            check([exe], expected)


if __name__ == "__main__":
    main(sys.argv[1], Path(sys.argv[2]))
