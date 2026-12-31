"""An independent model of the integer overflow checks.

Every written operator is tried on every integer type of a fixed width, once with
operands that fit and once with operands that do not. The expected output and the
expected reports are computed here with unbounded integers.
"""

from __future__ import annotations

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


def constants(program):
    """A constant initializer wraps like any other expression. The checks
    report it once, where the module initializes."""
    small, large = low("i64"), high("i64")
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


def programs() -> dict[str, Program]:
    """The operators at run time, and the same in the constants of a module."""
    operators = Program()
    for fill in (arithmetic, shifts, conversions, compounds):
        fill(operators)
    module = Program()
    constants(module)
    return {"operators": operators, "constants": module}
