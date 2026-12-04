"""Exercise real Catalog-backed register VM and native programs."""

import argparse
import os
from pathlib import Path
import shutil
import tempfile

from test_lir_pipeline_eval import compile_command
from test_lir_test_role_startup import invoke


def require(condition, evidence):
    if not condition:
        raise RuntimeError(evidence)


def run_case(args, work, fixtures, binding, root, expected, *, closure=None):
    work.mkdir()
    generated = work / "consumer.c"
    binary = work / ("consumer.exe" if os.name == "nt" else "consumer")
    provider = fixtures / "provider"
    consumer = fixtures / "consumer"
    guest = [
        binding, provider, provider / "time/catalog_count.xr", consumer,
        consumer / "main.xr", root, generated, fixtures / "provider-input.xr",
    ]
    if closure:
        guest.append(closure)
    if expected is None:
        mismatch = (1, b"", b"Source status 1 at 0:0: module graph build failed\n")
        for mode in ("vm", "native"):
            result = invoke(work, mode, [args.driver, mode, *guest])
            require(result == mismatch, (mode, result, work))
            require(not generated.exists() and not binary.exists(), work)
        return

    # The same lowered entry is emitted and run in the register VM.
    vm = invoke(work, "vm-and-emit", [args.driver, "both", *guest])
    require(vm == (0, expected, b""), (vm, work))
    require(generated.is_file() and not binary.exists(), work)
    build = invoke(work, "native-build", compile_command(args, generated, binary))
    require(build[0] == 0 and binary.is_file(), (build, work))
    native = invoke(work, "native", [binary])
    require(native == (0, expected, b""), (native, work))


def run_transitive(args, work):
    fixtures = work / "transitive-fixtures"
    entries = {
        "provider/time/catalog_leaf.xr": b"export fn seed() -> i64 { return 17 }\n",
        "provider-input.xr": (
            b'import "std/time/catalog_leaf" as leaf\n'
            b'export fn count() -> i64 { return leaf.seed() + 25 }\n'
        ),
        "consumer/main.xr": (
            b'import "std/time/catalog_count" as provider\n'
            b'import "./helper" as helper\n'
            b'print(provider.count())\nprint(helper.direct())\n'
        ),
        "consumer/helper.xr": (
            b'import "std/time/catalog_leaf" as leaf\n'
            b'export fn direct() -> i64 { return leaf.seed() }\n'
        ),
    }
    for name, text in entries.items():
        path = fixtures / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(text)
    root = fixtures / "provider"
    run_case(args, work / "transitive-native", fixtures, "native", root, b"42\n17\n", closure="transitive")
    run_case(args, work / "transitive-slash", fixtures, "slash", root.as_posix(), b"42\n17\n", closure="transitive")


def run_generic_forward(args, work, fixtures):
    root = work / "generic-fixtures"
    shutil.copytree(fixtures / "generic_forward", root)
    provider = root / "provider"
    (provider / "time").mkdir(parents=True)
    run_case(args, work / "generic-forward", root, "native", provider, b"ok\ntrue\nok\nmono\ntrue\n")


def run_json_parse(args, work, fixtures):
    root = work / "json-parse-fixtures"
    shutil.copytree(fixtures / "json_number", root)
    provider = root / "provider"
    (provider / "time").mkdir(parents=True)
    run_case(args, work / "json-parse", root, "native", provider,
             b"42\n-0.0\nOutOfRange\nfalse\nTypeMismatch\n", closure="json-parse")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--driver", type=Path, required=True)
    parser.add_argument("--compiler", type=Path, required=True)
    parser.add_argument("--kind", choices=("msvc", "gnu"), required=True)
    parser.add_argument("--include", type=Path, required=True)
    parser.add_argument("--library", type=Path, nargs="+", required=True)
    parser.add_argument("--msvc-runtime", default="MultiThreaded")
    parser.add_argument("--source-root", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--asan", action="store_true")
    args = parser.parse_args()
    fixtures = (args.source_root / "tests/fixtures/lir_catalog_root").resolve()
    same, other = fixtures / "provider", fixtures / "other"
    cases = (
        ("native", "native", same, b"42\n"),
        ("slash", "slash", same.as_posix(), b"42\n"),
        ("wrong-root", "slash", other, None),
        ("same-source-only", "disk", same, b"73\n"),
        ("other-source-only", "disk", other, b"99\n"),
    )
    args.work.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="catalog-root-", dir=args.work)).resolve()
    for name, binding, root, output in cases:
        run_case(args, work / name, fixtures, binding, root, output)
    run_transitive(args, work)
    run_generic_forward(args, work, fixtures)
    run_json_parse(args, work, fixtures)
    print(f"Catalog root execution controls passed in {work}")


if __name__ == "__main__":
    main()
