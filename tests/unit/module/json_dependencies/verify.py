"""Exercise the JSON scanner dependencies under their real stdlib identities."""
import argparse
import json
import shutil
import sys
from pathlib import Path

fixtures = Path(__file__).resolve().parent
sys.path.insert(0, str(fixtures.parents[2] / "lib"))
from xraytest.artifacts import run_attempt
from xraytest.generated_c import Image, add_arguments, execute, own_main, shown, work_folder

EXPECTED = b"false\ntrue\nfalse\ntrue\nfalse\ntrue\ntrue\n"


def run_case(args, image, work, mode, root, source, *, diagnostic=None, expected=EXPECTED, native=False):
    work.mkdir()
    entry = root / "json/entry.xr"
    shutil.copyfile(source, entry)
    generated = work / "entry.c"
    provider = "inspection" if mode == "inspection-catalog" else "syntax"
    driver = [args.driver, mode, args.source_root / "stdlib", args.source_root / f"stdlib/json/{provider}.xr",
              root, entry, generated]
    result = shown(execute(driver, work))
    if diagnostic is not None:
        if (result[0] != 1 or result[1] or diagnostic not in result[2]
                or generated.exists()):
            raise RuntimeError((mode, source, result))
        return
    if result != (0, expected, b""):
        raise RuntimeError((mode, source, result))
    if native:
        image.add(work.name, own_main(generated.read_text(encoding="ascii")), "")
        image.expected[work.name] = result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--driver", type=Path, required=True)
    add_arguments(parser)
    args = parser.parse_args()
    # The driver supplies this physical root as the stdlib I/O authority.
    work = work_folder(args).resolve(strict=True)
    image = Image(args, work, "entries")
    image.expected = {}
    disk, empty = work / "disk", work / "source-free"
    for root in (disk, empty):
        (root / "json").mkdir(parents=True)
    for name in ("syntax", "number-decoding", "lexical-string", "inspection"):
        shutil.copyfile(args.source_root / f"stdlib/json/{name}.xr", disk / f"json/{name}.xr")
    (disk / "other").mkdir()
    (disk / "other/syntax.xr").write_text("export fn jsonValid(text:string)->bool {return true}\n", encoding="utf-8")
    (disk / "json/-scan.xr").write_text("export fn value()->i64 {return 7}\n", encoding="utf-8")
    run_case(args, image, work / "bad-filename", "disk", disk, fixtures / "bad_filename.xr",
             diagnostic=b"E0502: module './-scan' cannot be imported from here")
    for mode, root in (("disk", disk), ("embedded", empty), ("catalog", empty)):
        run_case(args, image, work / ("run-" + mode), mode, root, fixtures / "validate.xr", native=mode == "catalog")
        run_case(args, image, work / (mode + "-foreign"), mode, root, fixtures / "foreign.xr", diagnostic=b"E0502: module '../other/syntax' cannot be imported from here")
    run_case(args, image, work / "error-type", "catalog", empty, fixtures / "error_type.xr", expected=b"true\n")
    public_inspection = args.source_root / "tests/fixtures/lir_cli/json_scalar/public_inspection.xr"
    stated = json.loads(public_inspection.with_name("cases.json").read_text(encoding="utf-8"))
    for mode, root in (("disk", disk), ("embedded", empty), ("inspection-catalog", empty)):
        run_case(args, image, work / ("public-inspection-" + mode), mode, root, public_inspection,
                 expected=stated["public_inspection"]["stdout"].encode("utf-8"), native=mode == "inspection-catalog")
    lexical = disk / "json/lexical-string.xr"
    with lexical.open("ab") as stream:
        stream.write((fixtures / "shadowed_members.xr").read_bytes())
    run_case(args, image, work / "lexical-bindings", "disk", disk, fixtures / "shadowed_entry.xr", expected=b"true\ntrue\n",
             native=True)
    run_case(args, image, work / "missing", "disk", empty, fixtures / "validate.xr", diagnostic=b"E0501: module")
    # The C of the entries is one executable.
    image.build()
    for name, expected in image.expected.items():
        result = shown(image.run(name))
        if result != expected:
            raise RuntimeError((name, result, expected))
    print("Disk, embedded and catalog modules ran the same JSON documents.")


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
