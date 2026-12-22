"""Exercise the JSON scanner dependencies under their real stdlib identities."""
import argparse
from pathlib import Path
import shutil
import sys
import tempfile

fixtures = Path(__file__).resolve().parent
sys.path.insert(0, str(fixtures.parents[2] / "lir"))
from test_lir_pipeline_eval import compile_command
from test_lir_test_role_startup import invoke
from xraytest.toolchain import add_native_sanitizers

EXPECTED = b"false\ntrue\nfalse\ntrue\nfalse\ntrue\ntrue\n"


def run_case(args, work, mode, root, source, *, diagnostic=None, expected=EXPECTED):
    work.mkdir()
    entry = root / "json/entry.xr"
    shutil.copyfile(source, entry)
    generated = work / "entry.c"
    executable = work / ("entry.exe" if sys.platform == "win32" else "entry")
    provider = "inspection" if mode == "inspection-catalog" else "syntax"
    driver = [args.driver, mode, args.source_root / "stdlib", args.source_root / f"stdlib/json/{provider}.xr",
              root, entry, generated]
    result = invoke(work, "register-and-emit", driver)
    if diagnostic is not None:
        if (result[0] != 1 or result[1] or diagnostic not in result[2]
                or generated.exists()):
            raise RuntimeError((mode, source, result))
        return
    if result != (0, expected, b""):
        raise RuntimeError((mode, source, result))
    build = invoke(work, "native-build", compile_command(args, generated, executable))
    if build[0] or not executable.is_file():
        raise RuntimeError((mode, build))
    native = invoke(work, "native", [executable])
    if native != result:
        raise RuntimeError((mode, native, result))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("driver", "cli", "compiler", "include", "source-root"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--kind", choices=("msvc", "gnu"), required=True)
    parser.add_argument("--library", type=Path, nargs="+", required=True)
    parser.add_argument("--msvc-runtime", default="MultiThreaded")
    add_native_sanitizers(parser)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="xray-json-deps-") as directory:
        # The driver supplies this physical root as the stdlib I/O authority.
        work = Path(directory).resolve(strict=True)
        disk, empty = work / "disk", work / "source-free"
        for root in (disk, empty):
            (root / "json").mkdir(parents=True)
        for name in ("syntax", "number-decoding", "lexical-string", "inspection"):
            shutil.copyfile(args.source_root / f"stdlib/json/{name}.xr", disk / f"json/{name}.xr")
        (disk / "other").mkdir()
        (disk / "other/syntax.xr").write_text("export fn jsonValid(text:string)->bool {return true}\n", encoding="utf-8")
        (disk / "json/-scan.xr").write_text("export fn value()->i64 {return 7}\n", encoding="utf-8")
        run_case(args, work / "bad-filename", "disk", disk, fixtures / "bad_filename.xr",
                 diagnostic=b"module graph build failed")
        for mode, root in (("disk", disk), ("embedded", empty), ("catalog", empty)):
            run_case(args, work / ("run-" + mode), mode, root, fixtures / "validate.xr")
            run_case(args, work / (mode + "-foreign"), mode, root, fixtures / "foreign.xr", diagnostic=b"module graph build failed")
        public = args.source_root / "tests/unit/xir/json_isvalid/both_owners.xr"
        run_case(args, work / "public-catalog", "catalog", empty, public, expected=b"true\n")
        public_inspection = args.source_root / "tests/fixtures/lir_cli/json_scalar/public_inspection.xr"
        for mode, root in (("disk", disk), ("embedded", empty), ("inspection-catalog", empty)):
            run_case(args, work / ("public-inspection-" + mode), mode, root, public_inspection,
                     expected=public_inspection.with_suffix(".out").read_bytes())
        inspection_entry = work / "inspect-entry.xr"
        inspection_entry.write_text("print(JSON.isInt(7))\n", encoding="utf-8")
        for kind, parameter in (("renamed", "other: JSON.Value"), ("reference", "value: ref JSON.Value")):
            provider = work / ("inspection-" + kind)
            (provider / "json").mkdir(parents=True)
            (provider / "json/inspection.xr").write_text(
                f"export fn jsonIsInt({parameter}) -> bool {{ return true }}\n", encoding="utf-8")
            run_case(args, work / ("inspection-" + kind + "-check"), "disk", provider, inspection_entry,
                     diagnostic=b"JSON inspection requires its exported declaration")
        lexical = disk / "json/lexical-string.xr"
        with lexical.open("ab") as stream:
            stream.write((fixtures / "shadowed_members.xr").read_bytes())
        run_case(args, work / "lexical-bindings", "disk", disk, fixtures / "shadowed_entry.xr", expected=b"true\ntrue\n")
        for kind, parameter in (("renamed", "other: string"), ("optional", 'text: string = "null"')):
            provider = work / kind
            (provider / "json").mkdir(parents=True)
            (provider / "json/syntax.xr").write_text(
                f"export fn jsonValid({parameter}) -> bool {{ return true }}\n", encoding="utf-8")
            run_case(args, work / (kind + "-check"), "disk", provider, fixtures / "public_signature.xr",
                     diagnostic=b"JSON.isValid requires its exported string validator")
        run_case(args, work / "missing", "disk", empty, fixtures / "validate.xr", diagnostic=b"module not found")
        for name, diagnostic in (("bare", b"module not found"), ("private", b"module graph build failed")):
            fixture = fixtures / (name + ".xr")
            image = work / (name + ".exe")
            vm = invoke(work, name+"-vm", [args.cli, "run", fixture])
            build = invoke(work, name+"-build", [args.cli, "build", "--native", fixture, "-o", image])
            if vm != build or vm[0] != 1 or vm[1] or diagnostic not in vm[2] or image.exists():
                raise RuntimeError((vm, build))
        print("Disk, embedded and cold Catalog each ran the same JSON documents on the register VM and native.")


if __name__ == "__main__":
    main()
