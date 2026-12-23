"""A native build writes the requested file and nothing else, and a build that
fails leaves an earlier file at that path as it was."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--xray", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    args = parser.parse_args()
    xray, root = args.xray.resolve(strict=True), args.root.resolve(strict=True)
    case = root / "tests/diff/cases/basic/arith.xr"

    with tempfile.TemporaryDirectory(prefix="native-build-files-") as directory:
        work = Path(directory).resolve()
        sources, products, scratch = (work / name for name in ("sources", "products", "scratch"))
        for folder in (sources, products, scratch):
            folder.mkdir()
        source = sources / "arith.xr"
        source.write_bytes(case.read_bytes())
        environment = dict(os.environ, NO_COLOR="1", XRAY_STDLIB_PATH=str(root / "stdlib"),
                           TMPDIR=str(scratch), TEMP=str(scratch), TMP=str(scratch))

        def files() -> set[str]:
            return {path.relative_to(work).as_posix() for path in work.rglob("*") if path.is_file()}

        def build(output: Path, *options: str) -> subprocess.CompletedProcess[bytes]:
            result = subprocess.run([str(xray), "build", str(source), "-o", str(output), *options],
                                    cwd=products, env=environment, capture_output=True, timeout=300)
            assert not list(scratch.iterdir()), "the build left temporary files behind"
            return result

        expected = {"sources/arith.xr"}
        # The path is taken as it is, so no host adds an extension to it.
        for name in ("arith.exe", "without-extension", "custom.binary"):
            output = products / name
            built = build(output)
            assert built.returncode == 0, (name, built.stdout, built.stderr)
            expected.add("products/" + name)
            assert files() == expected, (name, files())
            ran = subprocess.run([str(output)], executable=str(output), capture_output=True, timeout=60)
            assert (ran.returncode, ran.stdout, ran.stderr) == (0, b"5\n42\n17\n", b""), (name, ran)

        # Any program that is not a C compiler fails this build.
        output = products / "arith.exe"
        before = output.read_bytes()
        failed = build(output, "--cc", sys.executable)
        assert failed.returncode != 0 and failed.stderr, failed
        assert output.read_bytes() == before and files() == expected, "a failed build changed its output directory"
    print("native build files: exact output paths, no leftovers, and a failed build keeps the earlier file")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
