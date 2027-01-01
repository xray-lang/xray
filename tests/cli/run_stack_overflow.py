"""Check the stack every thread that runs Xray code gets, and the fatal report
when a call runs past its end.

Deep recursion that fits runs to the end on the register VM and in native
programs. Recursion that never ends, in Xray code or in C code it calls, ends
the program with status 1 and a report that names the recursing function. C
code reaches the 8 MiB on the main thread, on workers, on pinned threads and
on the spare worker that runs while another task blocks, and XRAY_STACK_MB
widens the threads the runtime creates. That stack can end at each register
that a prologue saves.

The list of names in the generated C holds every function on the way to a
recursion and leaves out those whose listing only costs speed.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import sys
from concurrent.futures import ThreadPoolExecutor
from functools import partial
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/lib"))
from xraytest import proc
from xraytest.artifacts import attempt_folder, run_attempt
from xraytest.products import BACKENDS, build_products, run_checks, same

FIXTURES = ROOT / "tests/fixtures/lir_cli"
# What a program prints, or the functions that its report names.
PRINTED = {"deep": "21250\n" * 3, "names": "529714\n13\n", "names_leaf_callback": "333\n"}
REPORTED = {"forever": ("down (",), "forever_task": ("down (", "run")}
LISTED = {"names": ["<closure>", "<init>", "calledTwice", "leadsToRecursion", "main", "mutualInner", "mutualOuter",
                    "recursesThroughCallback", "recursive", "runsCallback"], "names_leaf_callback": []}
ROW = re.compile(r'\(void \(\*\)\(void\)\)(xrl_\w+), ((?:"[^"]*" ?)+),')
# The same of the programs that call C: program, settings and result.
C_PROGRAMS = (
    *(("main", {"XRAY_WORKERS": workers}, "7168\n" * 5 + "300\n") for workers in ("1", "2", "4")),
    *(("forever", {"XRAY_WORKERS": workers}, ("native code (", "dive")) for workers in ("1", "4")),
    # 48 MiB, which only a wider stack holds.
    ("wide", {}, ("native code (", "use")),
    ("wide", {"XRAY_STACK_MB": "64"}, "49152\n"),
    # Its two functions use 80 bytes, and each step moves the end by 16.
    *(("prologue", {"STACK_END": str(end)}, ("native code (", "enter")) for end in range(5)),
)


def check_run(command, environment, folder: Path, expected: str | tuple[str, ...]) -> None:
    result = proc.run(command, cwd=folder, env=environment, timeout=120)
    assert not result.timed_out, "timed out"
    output, errors = (text.replace("\r\n", "\n") for text in (result.stdout_text(), result.stderr_text()))
    if isinstance(expected, str):
        same((result.returncode, output, errors), (0, expected, ""))
        return
    same((result.returncode, output), (1, ""))
    assert errors.startswith("[Fatal] stack overflow\n"), errors
    assert all(f"\n    in {name}" in errors for name in expected), errors


def check_list(generated: Path, expected: list[str]) -> None:
    """The functions the list names by their own address, not through the
    functions that start tasks or the program."""
    table = generated.read_text(encoding="utf-8").partition("xrl_functions[] = {")[2].partition("\n};")[0]
    rows = [(symbol, "".join(re.findall(r'"([^"]*)"', name))) for symbol, name in ROW.findall(table)]
    assert rows and len(rows) == table.count("{"), table
    same(sorted({re.sub(r"closure\d+", "closure", name) for symbol, name in rows if re.match(r"xrl_f\d", symbol)}),
         expected)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--compiler", required=True)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    binary, folder = args.binary.resolve(), attempt_folder("stack-", args.output).resolve()
    environment = {name: value for name, value in os.environ.items() if name != "XRAY_STACK_MB"}
    environment |= {"NO_COLOR": "1", "XRAY_BACKTRACE": "0"}
    expected = PRINTED | REPORTED
    programs = {name: FIXTURES / f"stack_overflow/{name}.xr" for name in expected}
    products = build_products(binary, programs, folder, environment, dict.fromkeys(programs, ()))

    project = folder / "c"
    shutil.copytree(FIXTURES / "stack_depth", project)

    def build(name: str) -> Path:
        product = project / f"{name}.exe"
        result = proc.run([binary, "build", "--native", f"{name}.xr", "-o", product, "--cc", args.compiler],
                          cwd=project, env=environment, timeout=300)
        assert result.ok, f"{name}: {result.combined_text()}"
        return product

    names = sorted({name for name, _, _ in C_PROGRAMS})
    with ThreadPoolExecutor() as pool:
        with_c = dict(zip(names, pool.map(build, names)))

    checks = [(f"{name} on {backend}", partial(check_run, products[name][backend].command,
                                               products[name][backend].environment, folder, expected[name]))
              for name in programs for backend in BACKENDS]
    checks += [(f"{name}: list", partial(check_list, folder / f"{name}.c", listed)) for name, listed in LISTED.items()]
    checks += [(f"C {name} {settings}", partial(check_run, [with_c[name]], environment | settings, project, result))
               for name, settings, result in C_PROGRAMS]
    return run_checks(checks)


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
