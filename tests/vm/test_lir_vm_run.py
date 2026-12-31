"""Check what the bytecode test driver shows and a program run by `xray run` does not.

That is the thread a program's root may use, a second execution of one compiled
program, an execution inside a host loop, and the driver's own refusals.
"""
import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.artifacts import run_attempt
from xraytest.generated_c import execute, shown

ROOT = Path(__file__).resolve().parents[2]
PROGRAMS = ROOT / "tests/fixtures/lir_cli"
STDLIB = ROOT / "stdlib"

# The sleep moves the root to a worker. The report of its uncaught error is
# written after the program and its frames are gone, so it must own the text.
RESUMED_ROOT = """import time
enum Failure { Bad { text: string, number: i64 } }
fn resume(prefix: string) throws(Failure) {
    const text = prefix + "-owner"
    defer { print("retire") }
    time.sleep(2)
    throw Failure.Bad { text: text, number: 42 }
}
resume("root")
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--driver", type=Path, required=True)
    parser.add_argument("--scratch", type=Path, required=True)
    args = parser.parse_args()
    args.scratch.mkdir(parents=True, exist_ok=True)

    def check(expected, *arguments):
        result = shown(execute([args.driver, *arguments], args.scratch))
        assert result == expected, (arguments, result, expected)

    def write(name, text):
        path = args.scratch / name
        path.write_text(text, encoding="utf-8", newline="\n")
        return path

    # Only a program marked @entry(main) keeps its root on the entry thread.
    affinity = {PROGRAMS / "main_affinity" / (name + ".xr"): roams for name, roams in (
        ("ordinary_domain", "1"), ("roaming_root", "1"), ("roaming_root_panic", "1"),
        ("main_only_timer", "0"), ("worker_wakeup", "0"), ("scoped_root_state", "0"))}
    for name, mark, second in (("twice", "", "go work()"), ("marked", "@entry(main)\n", "go work()"),
                               ("main", "@entry(main)\n", "go(main) work()"),
                               ("scoped-main", "@entry(main)\n", "scope { go(main) work() }")):
        program = write(name + ".xr", mark + "fn work() { print(1) }\ngo work()\n" + second + "\n")
        affinity[program] = "0" if mark else "1"
    resumed = write("resumed-root.xr", RESUMED_ROOT)
    affinity[resumed] = "1"
    for path, roams in affinity.items():
        check((0, b"", b""), path, "--stdlib", STDLIB, "--root-roams", roams)

    rows = PROGRAMS / "recovery_boundary/json_rows.xr"
    shared = PROGRAMS / "module_state/shared_dependency.xr"
    for options in ((), ("--optimize",)):
        check((1, b"retire\n", b'[Uncaught Error] Failure.Bad("root-owner", 42)\n'),
              resumed, "--stdlib", STDLIB, "--hosted", *options)
        for path in (rows, shared):
            cases = json.loads(path.with_name("cases.json").read_text(encoding="utf-8"))
            output = cases[path.stem]["stdout"].encode()
            check((0, output * 2, b""), path, "--stdlib", STDLIB, "--twice", *options)

    malformed, missing = write("malformed.xr", "fn broken(\n"), args.scratch / "missing.xr"
    for arguments, code, text in (((malformed,), 1, b"source " + str(malformed).encode() + b":"),
                                  ((missing,), 1, str(missing).encode()), ((), 2, b"usage:")):
        returncode, stdout, stderr = shown(execute([args.driver, *arguments], args.scratch))
        assert (returncode, stdout) == (code, b"") and text in stderr, (arguments, returncode, stdout, stderr)
    print(f"{len(affinity)} roots use the right thread; repeated, hosted and refused programs agree")


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
