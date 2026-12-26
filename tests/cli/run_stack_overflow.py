"""Check the stack every thread that runs Xray code gets, and the fatal report
when a call runs past its end.

Deep recursion that fits runs to the end on the register VM and in native
programs. Recursion that never ends, in Xray code or in C code it calls, ends
the program with status 1 and a report that names the recursing function. C
code reaches the 8 MiB on the main thread, on workers, on pinned threads and
on the spare worker that runs while another task blocks, and XRAY_STACK_MB
widens the threads the runtime creates.

The list of names in the generated C holds every function on the way to a
recursion and leaves out those whose listing only costs speed.
"""

import argparse
import os
import re
from pathlib import Path
import shutil
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.artifacts import attempt_folder, run_attempt
from xraytest import proc

HEADER = b"[Fatal] stack overflow\n"
DEEP = b"21250\n" * 3
DEPTH = b"7168\n" * 5 + b"300\n"


LISTED = re.compile(r'\(void \(\*\)\(void\)\)(xrl_\w+), ((?:"[^"]*" ?)+),')
NAMES = {
    "names.xr": (b"529714\n13\n", ["<closure>", "<init>", "calledTwice", "leadsToRecursion", "main", "mutualInner",
                                   "mutualOuter", "recursesThroughCallback", "recursive", "runsCallback"]),
    "names_leaf_callback.xr": (b"333\n", []),
}


def product_name(stem):
    return stem + (".exe" if os.name == "nt" else "")


class Runner:
    def __init__(self, binary, compiler, work):
        self.binary = binary
        self.compiler = compiler
        self.work = work
        self.environment = dict(os.environ, NO_COLOR="1", XRAY_BACKTRACE="0")
        self.environment.pop("XRAY_STACK_MB", None)
        self.failures = []
        self.checked = 0

    def run(self, command, cwd, **settings):
        result = proc.run([str(part) for part in command], cwd=cwd, env=dict(self.environment, **settings),
                          timeout=120)
        assert not result.timed_out, (result.argv, "timed out")
        return result.returncode, result.stdout.replace(b"\r\n", b"\n"), result.stderr.replace(b"\r\n", b"\n")

    def build(self, cwd, source):
        product = cwd / product_name(Path(source).stem)
        status, out, err = self.run([self.binary, "build", "--native", source, "-o", product,
                                     "--cc", self.compiler], cwd)
        if status != 0 or not product.is_file():
            self.failures.append((str(cwd / source), "native build failed", status, out, err))
            return None
        return product

    def expect_output(self, label, result, output):
        self.checked += 1
        if result != (0, output, b""):
            self.failures.append((label, "expected output", result))

    def expect_overflow(self, label, result, *frames):
        self.checked += 1
        status, out, err = result
        if status != 1 or out or not err.startswith(HEADER) or any(frame not in err for frame in frames):
            self.failures.append((label, "expected a stack overflow report naming " + repr(frames), result))


def check_xray(runner, fixtures):
    """Plain Xray recursion on both backends."""
    cwd = runner.work / "xray"
    shutil.copytree(fixtures / "stack_overflow", cwd)
    for backend in ("vm", "native"):
        def execute(source):
            if backend == "vm":
                return runner.run([runner.binary, "run", source], cwd)
            product = runner.build(cwd, source)
            return runner.run([product], cwd) if product else None

        deep = execute("deep.xr")
        if deep: runner.expect_output(f"{backend} deep", deep, DEEP)
        forever = execute("forever.xr")
        if forever: runner.expect_overflow(f"{backend} forever", forever, b"\n    in down (")
        task = execute("forever_task.xr")
        if task: runner.expect_overflow(f"{backend} forever_task", task, b"\n    in down (", b"\n    in run")


def listed_names(text):
    """The functions the list names by their own address, not through the
    functions that start tasks or the program."""
    table = text.partition("xrl_functions[] = {")[2].partition("\n};")[0]
    rows = [(symbol, "".join(re.findall(r'"([^"]*)"', name))) for symbol, name in LISTED.findall(table)]
    assert rows and len(rows) == table.count("{"), table
    return sorted({re.sub(r"closure\d+", "closure", name) for symbol, name in rows if re.match(r"xrl_f\d", symbol)})


def check_names(runner, fixtures):
    """Which functions the generated C lists for the report."""
    cwd = runner.work / "names"
    shutil.copytree(fixtures / "stack_overflow", cwd)
    for source, (output, names) in NAMES.items():
        product = runner.build(cwd, source)
        if product: runner.expect_output(f"native {source}", runner.run([product], cwd), output)
        runner.expect_output(f"vm {source}", runner.run([runner.binary, "run", source], cwd), output)
        runner.checked += 1
        generated = cwd / (source + ".c")
        result = runner.run([runner.binary, "build", "-c", source, "-o", generated], cwd)
        listed = listed_names(generated.read_text(encoding="utf-8")) if result[0] == 0 else None
        if listed != names: runner.failures.append((source, "expected the listed names " + repr(names), listed, result))


def check_c(runner, fixtures):
    """C code called from Xray, which only native programs run."""
    cwd = runner.work / "c"
    shutil.copytree(fixtures / "stack_depth", cwd)
    depth, forever, wide = (runner.build(cwd, source) for source in ("main.xr", "forever.xr", "wide.xr"))
    if depth:
        for workers in ("1", "2", "4"):
            runner.expect_output(f"depth XRAY_WORKERS={workers}", runner.run([depth], cwd, XRAY_WORKERS=workers),
                                 DEPTH)
    if forever:
        for workers in ("1", "4"):
            runner.expect_overflow(f"C forever XRAY_WORKERS={workers}",
                                   runner.run([forever], cwd, XRAY_WORKERS=workers),
                                   b"\n    in native code (", b"\n    in dive")
    if wide:
        runner.expect_overflow("C 48 MiB on a default worker", runner.run([wide], cwd),
                               b"\n    in native code (", b"\n    in use")
        runner.expect_output("C 48 MiB with XRAY_STACK_MB=64", runner.run([wide], cwd, XRAY_STACK_MB="64"),
                             b"49152\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--compiler", required=True)
    args = parser.parse_args()
    fixtures = args.root.resolve() / "tests/fixtures/lir_cli"
    args.output.mkdir(parents=True, exist_ok=True)
    work = attempt_folder("stack-", args.output.resolve())
    runner = Runner(args.binary.resolve(), args.compiler, work)
    check_xray(runner, fixtures)
    check_names(runner, fixtures)
    check_c(runner, fixtures)
    if runner.failures:
        for failure in runner.failures:
            print(repr(failure), file=sys.stderr)
        raise SystemExit(f"Stack failures: {len(runner.failures)}. Artifacts: {work}")
    print(f"Stack cases: {runner.checked}")


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
