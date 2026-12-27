#!/usr/bin/env python3
"""A program that computes while compiling works with every library module.

What `comptime` runs is lowered together with the whole program, so a table
that one module brings can break the evaluation of a program that only adds two
numbers. A checked build looks at the whole lowered program; the list of
modules comes from the library, so a new module is covered without a change.
"""

from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.proc import scaled_timeout  # noqa: E402

BODY = 'print(comptime (1 + 2))\nprint(len("a1b".findAll(re"[a-z]")))\n'
EXPECTED = "3\n2\n"


def modules(library):
    return sorted(entry.name for entry in library.iterdir() if (entry / f"{entry.name}.xr").is_file())


def run(binary, output, name, imports):
    program = output / f"{name}.xr"
    program.write_text("".join(f"import {module}\n" for module in imports) + BODY, encoding="utf-8", newline="\n")
    result = subprocess.run([binary, "run", program], capture_output=True, cwd=output,
                            timeout=scaled_timeout(120))
    text = result.stdout.decode("utf-8", "replace").replace("\r\n", "\n")
    if result.returncode or text != EXPECTED:
        return f"{name}: exit {result.returncode}, {text!r}, {result.stderr.decode('utf-8', 'replace')[:400]}"
    return None


def main():
    binary, library, output = (Path(argument).resolve() for argument in sys.argv[1:4])
    output.mkdir(parents=True, exist_ok=True)
    names = modules(library)
    assert len(names) > 20, names
    cases = [("none", []), ("all", names), *((name, [name]) for name in names)]
    with ThreadPoolExecutor(max_workers=2) as pool:
        failures = [line for line in pool.map(lambda case: run(binary, output, *case), cases) if line]
    if failures:
        sys.exit("\n".join(failures))
    print(f"comptime with {len(names)} modules: OK")


if __name__ == "__main__":
    main()
