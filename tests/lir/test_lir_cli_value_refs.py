"""Run programs that pass inline values by ref through check, the VM and a native build."""
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import proc

FIXTURES = "tests/unit/xir/legacy_consumers/fixtures/"
PROGRAMS = {
    "tests/aot/basic/large_mutable_struct_stable_place.xr": b"155\n",
    "tests/aot/filetests/cgen/byte_array_set_unchecked_from_array_slot_direct.xr": b"0\n",
    "tests/diff/cases/semantics/oop/fixed_array_ref_whole_store.xr": b"11,22,33,44\n11,22,33,44\n",
    FIXTURES + "execution_ports/repr_c_struct_aggregate_param/root.xr": b"42\n45\n37\n37\n26\n20\n",
    FIXTURES + "module_struct_factory/root.xr": b"24\n23\n30\n",
}


def main():
    cli, root = (Path(arg).resolve() for arg in sys.argv[1:3])
    env = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
    env.pop("XRAY_WORKERS", None)
    with TemporaryDirectory(prefix="xray-value-refs-") as directory:
        work = Path(directory)

        def invoke(argv, expected=None):
            result = proc.run(argv, cwd=work, env=env, timeout=60)
            if not result.ok or result.stderr or expected not in (None, result.stdout):
                raise AssertionError((result.argv, result.returncode, result.timed_out,
                                      result.stdout, result.stderr, expected))

        for index, (program, expected) in enumerate(PROGRAMS.items()):
            native = work / (f"program{index}" + (".exe" if os.name == "nt" else ""))
            invoke([cli, "check", root / program], b"")
            invoke([cli, "run", root / program], expected)
            invoke([cli, "build", "--native", root / program, "-o", native])
            invoke([native], expected)


if __name__ == "__main__":
    main()
