"""Run the Range members the specification declares, on both backends.

Section 14.12 lists `contains`, `toArray`, `toString` and `iterator` beside
`count`; `iterator()` is not covered here because its return type has to match the
iterator protocol, which is a separate decision. The program below is written once
and executed twice, once through the VM and once as a native binary, and both
outputs must equal the same independently written answer.
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

PROGRAM = """var pages = 1..=3
print(pages.contains(3))
print(pages.contains(4))
print(pages.contains(0))
print(len(pages))
print(pages.toString())
var listed = pages.toArray()
print(len(listed))
print(listed[0])
print(listed[2])
var half = 1..3
print(half.contains(3))
print(half.toString())
var empty = 5..5
print(len(empty))
print(empty.toString())

fn mark(n: i64) -> Range {
    print(n)
    return Range(-n, n, n > 1)
}
print(mark(1), string(mark(2)), "x=${mark(3)}")
var low = -9223372036854775807 - 1
var high = 9223372036854775807
print(low..=high)
print(string(high..low))
print(string(1..5) + "!", "empty=${10..10}")

fn produce() -> Range {
    print("read")
    return 1..=3
}
for (i in produce()) { print(i) }
var original = 4..=6
for (n in original) {
    original = 10..20
    print(n)
}
var emptyMin = low..low
for (i in emptyMin) { print("bad") }
var singleMin = low..=low
for (i in singleMin) { print(i); continue }
var reversed = high..=low
for (i in reversed) { print("bad") }
var full = low..=high
for (i in full) { print(i); break }
var almost = (high - 1)..high
for (i in almost) { print(i) }
fn first(r: Range) -> i64 {
    for (i in r) { return i }
    return 8
}
print(first(low..=high), first(high..=low))
var outer = 1..=3
var inner = 1..=3
items: for (i in outer) {
    for (j in inner) {
        if (i == 2) { continue items }
        if (j == 2) { break }
        print(i, j)
    }
}
"""

EXPECTED_STDOUT = (
    "true\n"
    "false\n"
    "false\n"
    "3\n"
    "1..=3\n"
    "3\n"
    "1\n"
    "3\n"
    "false\n"
    "1..3\n"
    "0\n"
    "5..5\n"
    "1\n2\n3\n"
    "-1..1 -2..=2 x=-3..=3\n"
    "-9223372036854775808..=9223372036854775807\n"
    "9223372036854775807..-9223372036854775808\n"
    "1..5! empty=10..10\n"
    "read\n1\n2\n3\n4\n5\n6\n"
    "-9223372036854775808\n"
    "-9223372036854775808\n"
    "9223372036854775806\n"
    "-9223372036854775808 8\n"
    "1 1\n3 1\n"
)

# A spelling, a matching method or a text conversion does not establish
# canonical Range identity or an implementation of Stringable.
REJECTIONS = (
    ('var r = 1..=3\nfor (i, v in r) { print(i, v) }', "a range for-in binds one name"),
    ('var r = 1..=3\nfor (i in r) { i = 2 }', "E0353: only a `var` can be assigned to"),
    ('class Range { start: i64 = 1\nend: i64 = 3\ncontains(value: i64) -> bool { return true } }\n'
     'for (i in Range()) { print(i) }', "E0323: `for` cannot go through a value of this type"),
    ('class Range { toString() -> string { return "fake" } }\nprint(Range())',
     "a value of this type cannot be shown as text"),
    ('class Other { toString() -> string { return "fake" } }\nprint(string(Other()))',
     "a value of this type cannot be shown as text"),
    ('fn text<T: Stringable>(v: T) -> string { return v.toString() }\nprint(text(1..3))',
     "E0358: this type argument does not satisfy the constraint of its parameter"),
    ('var r = 1..3\nprint("r=" + r)', "E0324: this operator does not take values of these types"),
)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", required=True, help="xray binary under test")
    parser.add_argument("--root", default=None,
                        help="source root; defaults to the checkout containing this script")
    arguments = parser.parse_args()
    if not arguments.root:
        arguments.root = str(Path(__file__).resolve().parents[2])

    environment = dict(os.environ, XRAY_STDLIB_PATH=str(Path(arguments.root) / "stdlib"),
                       NO_COLOR="1")

    def run(command):
        return subprocess.run(command, cwd=arguments.root, capture_output=True, env=environment, timeout=120)

    with tempfile.TemporaryDirectory(prefix="xray-range-") as workspace:
        source = Path(workspace) / "range_members.xr"
        source.write_text(PROGRAM, encoding="utf-8", newline="\n")
        failures = []

        original = Path(arguments.root) / "tests/diff/cases/semantics/range_value_for_in.xr"
        answer = original.with_suffix(".xr.expected").read_bytes()
        for program, expected in ((source, EXPECTED_STDOUT.encode()), (original, answer)):
            executable = Path(workspace) / f"{program.stem}.exe"
            vm = run([arguments.binary, "run", str(program)])
            built = run([arguments.binary, "build", str(program), "-o", str(executable)])
            results = [("VM", vm)]
            if built.returncode or not executable.is_file():
                failures.append(f"{program.name} native build exit {built.returncode}: {built.stderr!r}")
            else:
                results.append(("native", run([str(executable)])))
            for backend, result in results:
                if result.returncode or result.stdout != expected or result.stderr:
                    failures.append(f"{program.name} {backend} exit {result.returncode}: "
                                    f"{result.stdout!r} {result.stderr!r}")

        for index, (text, message) in enumerate(REJECTIONS):
            invalid = Path(workspace) / f"reject_{index}.xr"
            invalid.write_text(text + "\n", encoding="utf-8", newline="\n")
            checked = run([arguments.binary, "check", str(invalid)])
            if checked.returncode != 1 or checked.stdout or message.encode() not in checked.stderr:
                failures.append(f"{invalid.name} exit {checked.returncode}: {checked.stdout!r} {checked.stderr!r}")

        if failures:
            for failure in failures:
                print(f"FAIL {failure}", file=sys.stderr)
            return 1
    print("range members: VM and native agree")
    return 0


if __name__ == "__main__":
    sys.exit(main())
