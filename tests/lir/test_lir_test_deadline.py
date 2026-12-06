"""Compare a guarded test deadline in register code and actual generated C."""

import argparse
import os
from pathlib import Path
import tempfile

from test_lir_test_role_startup import invoke
from xraytest.native_suite import compile_command


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("driver", "compiler", "include", "source-root", "work"):
        parser.add_argument("--" + option, type=Path, required=True)
    parser.add_argument("--library", type=Path, nargs="+", required=True)
    parser.add_argument("--kind", choices=("msvc", "gnu"), required=True)
    parser.add_argument("--msvc-runtime", default="MultiThreaded")
    parser.add_argument("--asan", action="store_true")
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="timed-", dir=args.work.resolve()))
    source = args.source_root / "tests/lir/programs/test-role-deadline-controlled.xr"
    generated = work / "deadline.c"
    vm = invoke(work, "vm", [args.driver, source, args.source_root / "stdlib", generated])
    assert vm[:2] == (0, b"91\n41\n") and generated.is_file(), (vm, work)
    assert vm[2].startswith(b"timeout ") and os.fsencode(source.name) + b":11:9-" in vm[2], (vm, work)
    assert len(vm[2].splitlines()) == 1, (vm, work)

    native = work / ("deadline.exe" if args.kind == "msvc" else "deadline-native")
    command = compile_command(args, generated, native)
    define = ("/D" if args.kind == "msvc" else "-D") + "XR_TEST_DEADLINE_NATIVE"
    command[command.index(generated):command.index(generated)] = [define, args.source_root / "tests/lir/test_lir_test_deadline.c"]
    if args.kind == "msvc":
        command = ["/Fo" + str(work) + os.sep if isinstance(arg, str) and arg.startswith("/Fo") else arg for arg in command]
    compiled = invoke(work, "compile", command)
    assert compiled[0] == 0, (compiled, work)
    result = invoke(work, "native", [native])
    assert result == vm, (result, vm, work)


if __name__ == "__main__":
    main()
