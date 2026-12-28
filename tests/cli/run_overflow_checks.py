#!/usr/bin/env python3
"""Check the runtime integer overflow checks against an independent model.

Every written operator is tried on every fixed-width integer type, once with
operands that fit and once with operands that do not. The expected report is
computed here with unbounded integers. The VM and the native program must both
produce it, and neither mode may change the program's own output.
"""

import argparse
import os
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.build_limits import PRODUCT_SECONDS

TYPES = {"i8": (8, True), "i16": (16, True), "i32": (32, True), "i64": (64, True),
         "u8": (8, False), "u16": (16, False), "u32": (32, False), "u64": (64, False)}


def low(name):
    bits, signed = TYPES[name]
    return -(1 << (bits - 1)) if signed else 0


def high(name):
    bits, signed = TYPES[name]
    return (1 << (bits - signed)) - 1


def wrap(name, value):
    bits, signed = TYPES[name]
    value &= (1 << bits) - 1
    return value - (1 << bits) if signed and value >> (bits - 1) else value


def spell(name, value):
    """An expression of this type that the compiler cannot fold."""
    if name == "i64":
        return "id(-9223372036854775807 - 1)" if value == low("i64") else f"id({value})"
    return f"id({value} as {name})"


class Program:
    def __init__(self):
        self.lines = ["fn id<T>(x: move T) -> T { return x }"]
        self.output = []
        self.reports = []

    def add(self, prefix, left, operator, right, result, report):
        """`operator` starts at the reported column."""
        text = f"print({prefix}{left}"
        self.lines.append(f"{text}{operator}{right})")
        self.output.append(str(result))
        if report:
            self.reports.append(f"{len(self.lines)}:{len(text) + 1}: integer overflow {report} -> {result}")


def arithmetic(program):
    for name in TYPES:
        small, large = low(name), high(name)
        signed = TYPES[name][1]
        pairs = {"+": [(large, 1), (large - 1, 1), (large, large)],
                 "-": [(small, 1), (small + 1, 1), (small, large)],
                 "*": [(large, 2), (large // 2, 2), (large, large), (large, 1)]}
        if signed:
            pairs["+"] += [(small, -1), (small, small)]
            pairs["*"] += [(small, -1), (-1, small), (small // 2, 2), (small, 1)]
            pairs["/"] = [(small, -1), (small, 1), (small + 1, -1)]
        for operator, operands in pairs.items():
            for a, b in operands:
                exact = {"+": a + b, "-": a - b, "*": a * b, "/": a * b if abs(b) == 1 else None}[operator]
                result = wrap(name, exact)
                program.add("", f"({spell(name, a)}) ", operator, f" ({spell(name, b)})", result,
                            f"({name}): {a} {operator} {b}" if result != exact else "")
        if signed:
            for a in (small, small + 1, large):
                result = wrap(name, -a)
                program.add("", "", "-", spell(name, a), result, f"({name}): -({a})" if result != -a else "")


def shifts(program):
    for name, (bits, _) in TYPES.items():
        for operator in ("<<", ">>"):
            for count in (0, bits - 1, bits, 64, -1):
                amount = count & 63
                exact = 1 << amount if operator == "<<" else 1 >> amount
                result = wrap(name, exact)
                program.add("", f"{spell(name, 1)} ", operator, f" {spell('i64', count)}", result,
                            f"({name}): 1 {operator} {count}" if not 0 <= count < bits else "")


# Each operation must be first in its own program so panic mode reaches it.
def shift_by_width(program):
    program.add("", "id(12345) ", "<<", " id(64)", 12345, "(i64): 12345 << 64")


def negate_minimum(program):
    minimum = low("i64")
    program.add("", "", "-", spell("i64", minimum), minimum, f"(i64): -({minimum})")


def conversions(program):
    for source, (width, _) in TYPES.items():
        for target, (bits, _) in TYPES.items():
            if source == target:
                continue
            for value in sorted({low(source), high(source), low(target), high(target), high(target) + 1, 1}):
                if not low(source) <= value <= high(source):
                    continue
                result = wrap(target, value)
                program.add("", f"{spell(source, value)} ", "as", f" {target}", result,
                            f"({target}): {value} as {target}" if bits < width and result != value else "")


def compounds(program):
    """Assignments, updates, defaults, fields and one position reached often."""
    program.lines += [
        "var total: u8 = id(250 as u8)",
        "total += 10 as u8",
        "print(total)",
        "total = id(255 as u8)",
        "total++",
        "print(total)",
        "class Counter { value: i64; init(value: i64) { this.value = value } }",
        "const counter = Counter(9223372036854775807)",
        "counter.value += 1",
        "print(counter.value)",
        "fn next(x: i64 = id(9223372036854775807) + 1) -> i64 { return x }",
        "print(next())",
        "for (i in 0..5) { print(id(9223372036854775807) + i) }",
        "const step: i32 = id(2147483647)",
        "print(step + (1 as i32) + (id(-1) as i32))",
        "print(step.wrappingAdd(1 as i32))",
        "print(id(9223372036854775807).wrappingMul(2))",
    ]
    base = len(program.lines) - 17
    top = str(high("i64"))
    program.output += ["4", "0", str(low("i64")), str(low("i64")), top] + \
        [str(low("i64") + i) for i in range(4)] + [str(high("i32")), str(low("i32")), "-2"]
    program.reports += [
        f"{base + 2}:1: integer overflow (u8): 250 + 10 -> 4",
        f"{base + 5}:1: integer overflow (u8): 255 + 1 -> 0",
        f"{base + 9}:1: integer overflow (i64): {top} + 1 -> {low('i64')}",
        f"{base + 11}:{program.lines[base + 10].index(' + 1') + 2}: integer overflow (i64): {top} + 1 -> {low('i64')}",
        f"{base + 13}:{program.lines[base + 12].index(' + i') + 2}: integer overflow (i64): {top} + 1 -> {low('i64')}",
        f"{base + 15}:12: integer overflow (i32): {high('i32')} + 1 -> {low('i32')}",
        f"{base + 15}:25: integer overflow (i32): {low('i32')} + -1 -> {high('i32')}",
    ]


class Runner:
    def __init__(self, binary, output):
        self.binary, self.output = binary, output
        output.mkdir(parents=True, exist_ok=True)

    def run(self, *command, cwd=None):
        return subprocess.run([os.fspath(part) for part in command], cwd=cwd or self.output,
                              capture_output=True, timeout=PRODUCT_SECONDS)

    def both(self, source, *options, cwd=None):
        """Run a source on both back ends."""
        vm = self.run(self.binary, "run", *options, source, cwd=cwd)
        program = self.output / (source.stem + (".exe" if os.name == "nt" else ""))
        built = self.run(self.binary, "build", *options, "-o", program, source, cwd=cwd)
        assert built.returncode == 0, built.stderr.decode("utf-8", "replace")
        return {"vm": vm, "native": self.run(program)}


def lines(data):
    return data.decode("utf-8").replace("\r\n", "\n").splitlines()


def expect(actual, wanted, label):
    if actual != wanted:
        missing = [line for line in wanted if line not in actual]
        extra = [line for line in actual if line not in wanted]
        raise AssertionError(f"{label}: missing {missing[:5]}, unexpected {extra[:5]}")


def check_reports(runner, name, fill):
    program = Program()
    fill(program)
    source = runner.output / (name + ".xr")
    source.write_text("\n".join(program.lines) + "\n", encoding="utf-8", newline="\n")
    reports = [f"{source}:{line}" for line in program.reports]
    for mode, wanted, status in (("off", [], 0), ("report", reports, 0), ("panic", None, 1)):
        for backend, result in runner.both(source, "--overflow-checks=" + mode).items():
            label = f"{name} {mode} {backend}"
            assert result.returncode == status, (label, result.returncode, result.stderr[:400])
            if mode == "panic":
                first = "[Uncaught Panic] E0422: " + reports[0]
                assert lines(result.stderr)[0] == first, (label, result.stderr[:400])
                continue
            expect(lines(result.stdout), program.output, label)
            expect(sorted(lines(result.stderr)), sorted(wanted), label)
    return len(program.output), len(reports)


def check_project(runner):
    """The project sets the default and the command line overrides it."""
    project = runner.output / "project"
    project.mkdir(exist_ok=True)
    source = project / "main.xr"
    source.write_text("fn id<T>(x: move T) -> T { return x }\nprint(id(9223372036854775807) + 1)\n",
                      encoding="utf-8", newline="\n")
    manifest = project / "xray.toml"
    head = '[project]\nname = "overflowing"\n'
    for setting, option, status, reported in ((None, None, 0, False), ("off", None, 0, False),
                                              ("report", None, 0, True), ("panic", None, 1, True),
                                              ("panic", "off", 0, False), ("off", "report", 0, True)):
        manifest.write_text((f'overflow-checks = "{setting}"\n' if setting else "") + head,
                            encoding="utf-8", newline="\n")
        options = ["--overflow-checks=" + option] if option else []
        for backend, result in runner.both(source, *options, cwd=project).items():
            label = (setting, option, backend)
            assert result.returncode == status, (label, result.stderr)
            assert (b"integer overflow (i64)" in result.stderr) == reported, (label, result.stderr)
    for wrong in ('"loud"', "true"):
        manifest.write_text(f"overflow-checks = {wrong}\n" + head, encoding="utf-8", newline="\n")
        refused = runner.run(runner.binary, "run", source, cwd=project)
        assert refused.returncode and b"overflow-checks must be" in refused.stderr, (wrong, refused.stderr)
    refused = runner.run(runner.binary, "run", "--overflow-checks=loud", source)
    assert refused.returncode and not refused.stdout and refused.stderr, refused


def check_tests(runner):
    """A test process keeps the setting of the command that started it."""
    source = runner.output / "overflow_test.xr"
    source.write_text("fn id<T>(x: move T) -> T { return x }\n@test\nfn wraps() {\n"
                      "    assert(id(9223372036854775807) + 1 < 0)\n}\n", encoding="utf-8", newline="\n")
    for mode, status, reported in (("off", 0, False), ("report", 0, True), ("panic", 1, True)):
        result = runner.run(runner.binary, "test", "--overflow-checks=" + mode, source)
        text = result.stdout + result.stderr
        assert (result.returncode != 0) == bool(status), (mode, text)
        assert (b"integer overflow (i64)" in text) == reported, (mode, text)


def constants(program):
    """A constant initializer wraps like any other expression. The checks
    report it once, where the module initializes."""
    small, large = low("i64"), high("i64")
    program.lines = []
    for index, (left, operator, right, result, report) in enumerate((
            ("9223372036854775807", " * ", "2", -2, f"(i64): {large} * 2"),
            ("1", " << ", "64", 1, "(i64): 1 << 64"),
            ("1", " << ", "63", small, ""),
            ("", "-", "(-9223372036854775807 - 1)", small, f"(i64): -({small})"),
            ("(-9223372036854775807 - 1)", " / ", "-1", small, f"(i64): {small} / -1"),
            ("(-9223372036854775807 - 1)", " - ", "0", small, ""))):
        text = f"const c{index} = {left}"
        program.lines.append(text + operator + right)
        program.output.append(str(result))
        if report:
            column = len(text) + len(operator) - len(operator.lstrip()) + 1
            program.reports.append(f"{len(program.lines)}:{column}: integer overflow {report} -> {result}")
    program.lines += [f"print(c{index})" for index in range(len(program.output))]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("output", type=Path)
    options = parser.parse_args()
    runner = Runner(options.binary.resolve(), options.output.resolve() / "overflow-checks")
    for name, fill in (("arithmetic", arithmetic), ("shifts", shifts),
                       ("shift_by_width", shift_by_width), ("negate_minimum", negate_minimum),
                       ("conversions", conversions), ("compounds", compounds),
                       ("constants", constants)):
        values, reports = check_reports(runner, name, fill)
        print(f"{name}: {values} values, {reports} reported positions")
    check_project(runner)
    check_tests(runner)


if __name__ == "__main__":
    main()
