#!/usr/bin/env python3
"""Compare random values of random types, and check every answer against Python.

Each program declares some types with derived comparisons and lists a few values
of each. It prints what the operators, a generic function, `sort`, `contains`
and `indexOf` say about them. The expected output is worked out here from the
rules: the first pair of members that differs decides, and a value without a
floating-point part compares as the Python tuple of its members does.
"""
import argparse
import functools
import math
import os
import pathlib
import random
import subprocess
import sys
import tempfile

INTEGERS = {"i8": (-128, 127), "i16": (-32768, 32767), "i32": (-2**31, 2**31 - 1), "i64": (-2**63, 2**63 - 1),
            "u8": (0, 255), "u16": (0, 65535), "u32": (0, 2**32 - 1), "u64": (0, 2**64 - 1)}


class Scalar:
    """A number, a string, a bool or a rune."""
    def __init__(self, name):
        self.name = name
        self.floats = name in ("f32", "f64")
        self.field_order = True                      # a field of this type can decide an order
        self.operator = name not in ("bool", "rune")  # `<` takes two values of it

    def value(self, rng):
        if self.name in INTEGERS:
            low, high = INTEGERS[self.name]
            return rng.choice([low + 1, high, 0, 1, 2, 3])
        if self.floats:
            return rng.choice([math.nan, 0.0, -0.0, 1.5, -2.5, math.inf, -math.inf])
        if self.name == "string":
            return rng.choice(["", "a", "ab", "b", "B", "\u00e9", "\u4e2d", "a longer string than fits inside a value"])
        return rng.choice([False, True]) if self.name == "bool" else rng.choice("aZ\u00e9\u4e2d")

    def written(self, value):
        if self.name in INTEGERS:
            return str(value)
        if self.floats:
            constant = "NAN" if math.isnan(value) else "INF" if value > 0 else "LOW"
            return repr(value) if math.isfinite(value) else constant + self.name[1:]
        if self.name == "string":
            return f'"{value}"'
        return ("true" if value else "false") if self.name == "bool" else f"'{value}'"

    def equal(self, a, b):
        return a == b

    def less(self, a, b):
        return a.encode() < b.encode() if self.name == "string" else a < b

    def same(self, a, b):
        return a == b or (self.floats and math.isnan(a) and math.isnan(b))

    def before(self, a, b):
        return self.less(a, b) or (self.floats and not math.isnan(a) and math.isnan(b))

    def plain(self, value):
        return value.encode() if self.name == "string" else value


class Sequence:
    """An array. It has equality and no order."""
    field_order = operator = False

    def __init__(self, element):
        self.element, self.name, self.floats = element, f"Array<{element.name}>", element.floats

    def value(self, rng):
        return tuple(self.element.value(rng) for _ in range(rng.choice([0, 1, 2])))

    def written(self, value):
        return "[" + ", ".join(map(self.element.written, value)) + "]"

    def equal(self, a, b):
        return len(a) == len(b) and all(map(self.element.equal, a, b))

    def same(self, a, b):
        return len(a) == len(b) and all(map(self.element.same, a, b))

    def plain(self, value):
        return tuple(map(self.element.plain, value))


class Optional:
    """A value or null. It has equality and no order."""
    field_order = operator = False

    def __init__(self, element):
        self.element, self.name, self.floats = element, f"{element.name}?", element.floats

    def value(self, rng):
        return None if rng.random() < 0.4 else (self.element.value(rng),)

    def written(self, value):
        return "null" if value is None else self.element.written(value[0])

    def equal(self, a, b):
        return a is b if a is None or b is None else self.element.equal(a[0], b[0])

    def same(self, a, b):
        return a is b if a is None or b is None else self.element.same(a[0], b[0])

    def plain(self, value):
        return None if value is None else (self.element.plain(value[0]),)


class Members:
    """Values with members in order: a tuple, or a type that derives its comparisons."""
    def __init__(self, name, members, order, declaration=None, write=None):
        self.name, self.members, self.declaration, self.write = name, members, declaration, write
        self.floats = any(member.floats for member in members)
        self.field_order = self.operator = order

    def value(self, rng):
        return tuple(member.value(rng) for member in self.members)

    def written(self, value):
        parts = [member.written(part) for member, part in zip(self.members, value)]
        return self.write(parts) if self.write else "(" + ", ".join(parts) + ")"

    def first(self, a, b, equal):
        for member, x, y in zip(self.members, a, b):
            if not getattr(member, equal)(x, y):
                return member, x, y
        return None

    def equal(self, a, b):
        return self.first(a, b, "equal") is None

    def same(self, a, b):
        return self.first(a, b, "same") is None

    def less(self, a, b):
        found = self.first(a, b, "equal")
        return bool(found and found[0].less(*found[1:]))

    def before(self, a, b):
        found = self.first(a, b, "same")
        return bool(found and found[0].before(*found[1:]))

    def plain(self, value):
        return tuple(member.plain(part) for member, part in zip(self.members, value))


class Variants:
    """An enum. Variants compare by their position, then by their payload."""
    def __init__(self, name, variants, order, declaration):
        self.name, self.variants, self.declaration = name, variants, declaration
        self.floats = any(variant.floats for variant in variants)
        self.field_order = self.operator = order

    def value(self, rng):
        at = rng.randrange(len(self.variants))
        return at, self.variants[at].value(rng)

    def written(self, value):
        return self.variants[value[0]].written(value[1])

    def equal(self, a, b):
        return a[0] == b[0] and self.variants[a[0]].equal(a[1], b[1])

    def same(self, a, b):
        return a[0] == b[0] and self.variants[a[0]].same(a[1], b[1])

    def less(self, a, b):
        return a[0] < b[0] or (a[0] == b[0] and self.variants[a[0]].less(a[1], b[1]))

    def before(self, a, b):
        return a[0] < b[0] or (a[0] == b[0] and self.variants[a[0]].before(a[1], b[1]))

    def plain(self, value):
        return value[0], self.variants[value[0]].plain(value[1])


def record(rng, index, members, order):
    """A struct, a class, a generic struct or an enum with these members."""
    form = rng.choice(["struct", "class", "generic", "enum"])
    name, derive = f"T{index}", "@derive(Eq, Ord)\n" if order else "@derive(Eq)\n"
    names = [f"m{i}" for i in range(len(members))]
    if form == "enum":
        count = rng.randint(1, len(members))
        groups = [members[i::count] for i in range(count)] + [[]]
        rng.shuffle(groups)
        rows, variants = [], []
        for v, group in enumerate(groups):
            rows.append(f"    V{v}" + (" { " + ", ".join(f"p{i}: {m.name}" for i, m in enumerate(group)) + " }" if group else ""))
            def write(parts, v=v):
                payload = ", ".join(f"p{i}: {part}" for i, part in enumerate(parts))
                return f"{name}.V{v}" + ("{" + payload + "}" if parts else "")
            variants.append(Members(name, group, order, write=write))
        return Variants(name, variants, order, derive + f"enum {name} {{\n" + ",\n".join(rows) + "\n}\n")
    if form == "class":
        fields = "".join(f"    {'private ' if rng.random() < 0.5 else ''}{n}: {m.name}\n" for n, m in zip(names, members))
        text = derive + f"class {name} {{\n{fields}\n    init(" + \
            ", ".join(f"{n}: {m.name}" for n, m in zip(names, members)) + ") {\n" + \
            "".join(f"        this.{n} = copy {n}\n" for n in names) + "    }\n}\n"
        return Members(name, members, order, text, lambda parts: f"{name}(" + ", ".join(parts) + ")")
    applied, parameters = name, ""
    if form == "generic":
        parameters = "<" + ", ".join(f"P{i}" for i in range(len(members))) + ">"
        applied = f"{name}<" + ", ".join(m.name for m in members) + ">"
    fields = "".join(f"    {n}: {f'P{i}' if parameters else m.name}\n" for i, (n, m) in enumerate(zip(names, members)))
    return Members(applied, members, order, derive + f"struct {name}{parameters} {{\n{fields}}}\n",
                   lambda parts: f"{applied}{{" + ", ".join(f"{n}: {p}" for n, p in zip(names, parts)) + "}")


def random_type(rng, made, order):
    """A type for a member, or for the values of a program."""
    ready = [kind for kind in made if kind.field_order or not order]
    roll = rng.random()
    if ready and roll < 0.35:
        return rng.choice(ready)
    if not order and roll < 0.6:
        inner = random_type(rng, made, False)
        if roll < 0.5 or isinstance(inner, Optional):
            return Sequence(inner)
        return Optional(inner)
    return Scalar(rng.choice([*INTEGERS, "f32", "f64", "string", "string", "bool", "rune"]))


def random_program(rng):
    made, listed = [], []
    for index in range(4):
        order = rng.random() < 0.6
        members = [random_type(rng, made, order) for _ in range(rng.randint(1, 4))]
        if rng.random() < 0.3:
            # `<` compares the members of a tuple with `<`, which bool and rune do not have.
            if order:
                members = [m if m.operator else Scalar("i64") for m in members]
            members = (members * 2)[:max(2, len(members))]
            kind = Members("(" + ", ".join(m.name for m in members) + ")", members, order)
        else:
            kind = record(rng, index, members, order)
        made.append(kind)
        listed.append((kind, [kind.value(rng) for _ in range(5)]))
    text = ["".join(f"const {name}{bits}: f{bits} = {value} / 0.0\n" for bits in (32, 64)
                    for name, value in (("NAN", "0.0"), ("INF", "1.0"), ("LOW", "-1.0"))),
            "fn same<T: Equal>(a: T, b: T) -> string { return \"${a == b} ${a != b}\" }\n",
            "fn order<T: Comparable>(a: T, b: T) -> string { return \"${a < b} ${a <= b} ${a > b} ${a >= b}\" }\n"]
    text += [kind.declaration for kind, _ in listed if kind.declaration]
    expected = []

    def answer(*values):
        expected.append(" ".join("true" if v is True else "false" if v is False else str(v) for v in values))

    for at, (kind, values) in enumerate(listed):
        rows = ",\n    ".join(map(kind.written, values))
        text.append(f"const x{at}: Array<{kind.name}> = [\n    {rows}]\nvar w{at} = copy x{at}\n_ = w{at}.shift()\n"
                    f"for (a in x{at}) {{\n    for (b in x{at}) {{\n        print(a == b, a != b, same(a, b))\n")
        if kind.operator:
            text.append("        print(a < b, a <= b, a > b, a >= b, order(a, b))\n")
        text.append(f"    }}\n    print(x{at}.contains(a), x{at}.indexOf(a), w{at}.contains(a))\n}}\n")
        for a in values:
            for b in values:
                equal = kind.equal(a, b)
                if not kind.floats and equal != (kind.plain(a) == kind.plain(b)):
                    raise AssertionError("the model disagrees with Python tuples")
                answer(equal, not equal, equal, not equal)
                if kind.operator:
                    less, more = kind.less(a, b), kind.less(b, a)
                    if not kind.floats and less != (kind.plain(a) < kind.plain(b)):
                        raise AssertionError("the model disagrees with the order of Python tuples")
                    at_most, at_least = less or inclusive(kind, a, b), more or inclusive(kind, b, a)
                    answer(less, at_most, more, at_least, less, at_most, more, at_least)
            found = [i for i, one in enumerate(values) if kind.same(one, a)]
            answer(bool(found), found[0] if found else -1, any(kind.same(one, a) for one in values[1:]))
        if kind.operator:
            ordered = sorted(values, key=functools.cmp_to_key(
                lambda a, b: -1 if kind.before(a, b) else 1 if kind.before(b, a) else 0))
            rows = ",\n    ".join(map(kind.written, ordered))
            text.append(f"var y{at} = copy x{at}\ny{at}.sort()\nconst z{at}: Array<{kind.name}> = [\n    {rows}]\n"
                        f"for (i in 0..len(y{at})) {{ print([z{at}[i]].contains(y{at}[i])) }}\n")
            expected += ["true"] * len(values)
        text.append(f"expectEqual(x{at} == copy x{at}, {str(all(kind.equal(v, v) for v in values)).lower()})\n")
    return "\n".join(text), "\n".join(expected) + "\n"


def inclusive(kind, a, b):
    """Whether `<=` holds between two values that are not `<`: only when they are equal."""
    return kind.equal(a, b)


def run(command, **options):
    return subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=300, **options)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--xray", required=True)
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--count", type=int, default=10)
    parser.add_argument("--native", type=int, default=0, metavar="N", help="also build every N-th program")
    parser.add_argument("--keep", type=pathlib.Path, help="directory for the programs that disagree")
    options = parser.parse_args()
    xray, wrong = os.path.abspath(options.xray), 0
    with tempfile.TemporaryDirectory(prefix="xray-comparisons-") as directory:
        source = pathlib.Path(directory, "program.xr")
        product = pathlib.Path(directory, "program.exe")
        for seed in range(options.seed, options.seed + options.count):
            text, expected = random_program(random.Random(seed))
            source.write_text(text, encoding="utf-8")
            results = [("vm", run([xray, "run", str(source)]))]
            if options.native and (seed - options.seed) % options.native == 0:
                built = run([xray, "build", "--native", str(source), "-o", str(product)])
                results.append(("native", run([str(product)]) if built.returncode == 0 else built))
            for backend, done in results:
                actual = done.stdout.decode("utf-8", "replace").replace("\r\n", "\n")
                if done.returncode == 0 and actual == expected:
                    continue
                wrong += 1
                lines = zip(actual.split("\n"), expected.split("\n"))
                differs = next((i for i, (a, b) in enumerate(lines) if a != b), -1)
                print(f"seed {seed} {backend}: exit {done.returncode}, line {differs + 1}: "
                      f"{actual.split(chr(10))[differs][:300]!r}, expected {expected.split(chr(10))[differs][:80]!r}")
                if options.keep:
                    options.keep.mkdir(parents=True, exist_ok=True)
                    (options.keep / f"seed{seed}.xr").write_text(text, encoding="utf-8")
                    (options.keep / f"seed{seed}.expected").write_text(expected, encoding="utf-8")
    print(f"{options.count} programs, {wrong} wrong answers")
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main())
