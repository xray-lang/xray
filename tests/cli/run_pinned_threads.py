"""Check which threads pinned tasks run on, through a C function that tells threads apart."""

import os
from pathlib import Path
import shutil
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import proc

EXPECTED = b"true\ntrue\ntrue\n1\n1\n"
ROUNDS = 20


def main():
    binary, fixtures = (Path(value).resolve() for value in sys.argv[1:3])
    compiler = sys.argv[3]
    environment = dict(os.environ, NO_COLOR="1", XRAY_BACKTRACE="0")

    with tempfile.TemporaryDirectory(prefix="xray-pinned-threads-") as directory:
        work = Path(directory)
        for name in ("xray.toml", "main.xr", "fixture.c"):
            shutil.copyfile(fixtures / name, work / name)

        def run(command, **settings):
            result = proc.run(command, cwd=work, env=dict(environment, **settings), timeout=60)
            assert not result.timed_out, (result.argv, "timed out")
            return result

        refused = run([binary, "run", "main.xr"])
        assert refused.returncode == 1 and not refused.stdout, (refused.argv, refused.stdout, refused.stderr)
        assert b"native package VM policy" in refused.stderr, (refused.argv, refused.stderr)

        built = run([binary, "build", "main.xr", "-o", "product", "--cc", compiler])
        assert built.returncode == 0, (built.argv, built.stdout, built.stderr)
        product = work / "product"
        for round in range(ROUNDS):
            workers = ("1", "2", "4")[round % 3]
            result = run([product], XRAY_WORKERS=workers)
            assert (result.returncode, result.stdout, result.stderr) == (0, EXPECTED, b""), (
                round, workers, result.returncode, result.stdout, result.stderr)
    print(f"Pinned thread rounds: {ROUNDS}")


if __name__ == "__main__":
    main()
