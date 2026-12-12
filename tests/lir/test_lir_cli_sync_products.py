"""Run the unmodified Sync examples against the public module on both products."""

import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import proc


def main():
    cli, root = (Path(arg).resolve() for arg in sys.argv[1:])
    env = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
    env.pop("XRAY_WORKERS", None)
    cases = root / "tests/diff/cases/semantics/stdlib"
    expected = {
        "sync_cache_padded": b"42\nhot\n",
        "sync_fence_alias": b"1\nnamespace-ok\nnamed-ok\n42\nok\n",
        "sync_result_group_partial_batch": (cases / "sync_result_group_partial_batch.xr.expected").read_bytes(),
    }
    with TemporaryDirectory(prefix="xray-sync-products-") as directory:
        work = Path(directory)
        for name, stdout in expected.items():
            source = cases / (name + ".xr")
            native = work / (name + (".exe" if os.name == "nt" else ""))
            build = proc.run([cli, "build", "--native", source, "-o", native], cwd=work, env=env, timeout=30)
            assert build.ok and native.is_file(), (name, build.stdout, build.stderr)
            for command in ([cli, "run", source], [native]):
                result = proc.run(command, cwd=work, env=env, timeout=30)
                assert result.ok and result.stdout == stdout and not result.stderr, (
                    result.argv, result.returncode, result.stdout, result.stderr)


if __name__ == "__main__":
    main()
