"""Run source programs through the passes that no command turns on yet.

`xray run` and `xray build` take the LIR as it is lowered, and the program catalogues
check that way. Here the same programs, with the results that they state, go through
constant propagation and inlining, twice each. Both backends have to print what
the program states, a second run in the same process included.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.artifacts import run_attempt
from xraytest.generated_c import Image, add_arguments, execute, work_folder

TWICE = """
int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    return xray_lir_entry() != 0 || xray_lir_entry() != 0;
}
"""
FOLDERS = ("scalar_code", "string_owners", "number_conversions", "integer_division")
PROGRAMS = ("fixtures/lir_cli/module_state/calls_before_state", "fixtures/lir_cli/module_state/updates_in_functions",
            "fixtures/lir_cli/module_state/shared_dependency",
            # One call below its `defer` turns out to never fail, the others still do.
            "fixtures/lir_cli/recovery_boundary/json_rows",
            "diff/cases/semantics/string_owning_parameter", "diff/cases/semantics/output/print_terminator_exact",
            "diff/cases/semantics/default_params/default_evaluated_per_call", "diff/cases/limits/string_parts_over_64")
# These have more live values than the VM has registers, with every selection of passes.
SPILLED = ("register_pressure", "register_pressure_text", "f64_i64_spill", "f64_text_spill")
STRING_HOMES = ("string_parts_over_64", "spill_branches", "f64_text_spill")


def stated(path: Path) -> bytes | None:
    """The output of a program that ends normally."""
    spec = json.loads((path.parent / "cases.json").read_text(encoding="utf-8"))[path.stem]
    if "exit" in spec or "source_error" in spec or "lowering_error" in spec:
        return None
    return spec.get("stdout", "").encode("utf-8")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--driver", type=Path, required=True)
    add_arguments(parser)
    args = parser.parse_args()
    work = work_folder(args)
    tests = args.source_root / "tests"
    paths = [path for folder in FOLDERS for path in sorted((tests / "fixtures/lir_cli" / folder).glob("[!_]*.xr"))]
    paths += [tests / f"{name}.xr" for name in PROGRAMS]
    outputs = {path.stem: stated(path) for path in paths}
    assert len(outputs) == len(paths)
    normal = {path.stem: path for path in paths if outputs[path.stem] is not None}
    runs = [("both", path) for path in normal.values()]
    runs += [("raw", normal[name]) for name in dict.fromkeys(SPILLED + STRING_HOMES)]
    runs += [("inline", normal[name]) for name in ("printing_helper", "signs", "fib")]
    done = execute([args.driver, args.source_root / "stdlib", work, *(part for run in runs for part in run)], work,
                   timeout=120)
    assert done.returncode == 0 and not done.stderr, done.stderr.decode("utf-8", errors="replace")
    printed = [part.partition(b"\n")[2] for part in done.stdout.split(b"\x1e")[1:]]
    facts = [json.loads(line) for line in (work / "facts.jsonl").read_text(encoding="ascii").splitlines()]
    assert len(printed) == len(facts) == len(runs)
    image = Image(args, work, "programs")
    for number, (mode, path) in enumerate(runs):
        name, fact = path.stem, facts[number]
        assert printed[number] == outputs[name] * 2, (mode, name, printed[number], outputs[name])
        text = (work / f"{number}.c").read_text(encoding="ascii")
        assert "({" not in text, (mode, name)
        if mode == "both":
            image.add(name, text, TWICE)
        if name in SPILLED or name == "signs" and mode != "raw":
            assert fact["spills"] > 0 and fact["registers"] <= 255, (mode, name, fact)
        if name in STRING_HOMES:
            # Text never moves to a spill slot: each value has its home in the frame.
            assert fact["registers"] <= 255 and fact["reference_spills"] == 0 and fact["payload_bytes"] > 0, fact
            assert max(255, fact["string_slots"] - 1) < fact["string_homes"], fact
            assert fact["string_slots"] <= fact["owner_slots"], fact
        if name in ("fib", "printing_helper"):
            # The C has the functions that are still called, and no other.
            functions = re.findall(r"^static [^\n]+ xrl_f[0-9]+\([^;\n]*\) \{", text, re.MULTILINE)
            assert len(functions) == fact["functions"], (mode, name, len(functions), fact)
        if name == "fib":
            assert fact["self_calls"] > 0, (mode, fact)
        if name == "printing_helper":
            # The helper calls print, which a single round of inlining leaves alone.
            assert (fact["calls"] == 0) == (mode == "both"), (mode, fact)
    image.build()
    image.run_all({name: outputs[name] * 2 for name in normal})
    print(f"{len(normal)} programs keep their output")


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
