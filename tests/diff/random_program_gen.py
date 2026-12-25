"""Seeded generator of type-correct Xray programs, each with a Python twin.

Every construct is produced as a pair: its Xray spelling and the same step in
Python on top of random_program_twin. Both spellings come from one decision, so
the twin needs no parser and no type checker, and it states the expected result
independently of the compiler.

The generator only writes forms the current compiler admits. The tables below
are that boundary by type; a form avoided because of a defect has its minimal
program in KNOWN_DEFECTS of fuzz_backend_diff, which reports when the form can
come back. A refused program therefore always means something: either the
language moved and a table is stale, or forms that work alone fail together.
"""

from __future__ import annotations

import ast
from dataclasses import dataclass, field
from fractions import Fraction
import random
import re

from random_program_twin import INT_BITS, exact_f32, int_range


INTS = tuple(INT_BITS)
FLOATS = ("f32", "f64")
NUMBERS = INTS + FLOATS
SCALARS = NUMBERS + ("bool", "string")

# Admission boundary of the current lowering, by position. Widen an entry when
# the compiler starts to accept more.
DIVIDES = tuple(t for t in INTS if t != "u64")
ELEMENTS = ("i64", "u8", "u32", "u64", "f64", "bool", "string")
FIELDS = ("i64", "f64", "bool", "string")
REFERENCED = ("i64", "string")
CAPTURED = ("i64", "u8", "u64", "f64", "bool")
CALLBACK = ("i64", "u8", "u64", "f64", "bool", "string")
TUPLED = ("i64", "u8", "f64", "bool", "string")
WIDER = {
    narrow: tuple(t for t in family[i + 1 :])
    for family in (INTS[:4], INTS[4:], FLOATS)
    for i, narrow in enumerate(family)
}
NARROWER = {ty: [t for t, wider in WIDER.items() if ty in wider] for ty in NUMBERS if ty not in ("i8", "u8", "f32")}

# Statements that cannot be mistaken for the value of the block they end.
UNVALUED = ("print", "var ", "const ", "if ", "for ", "while ", "return", "break", "continue")

# Binding strength of each Xray operator; the text omits parentheses that the
# precedence table makes redundant, so the parser is under test as well.
ATOM, PREFIX, MULTIPLY, ADD, SHIFT, RELATION, EQUALITY = 17, 16, 14, 13, 12, 10, 9
BIT_AND, BIT_XOR, BIT_OR, AND, OR, COALESCE, TERNARY = 8, 7, 6, 5, 4, 3, 2
ARITHMETIC = {
    "+": ("add", ADD), "-": ("sub", ADD), "*": ("mul", MULTIPLY), "/": ("div", MULTIPLY), "%": ("rem", MULTIPLY),
    "<<": ("shl", SHIFT), ">>": ("shr", SHIFT),
}
BITWISE = {"&": BIT_AND, "^": BIT_XOR, "|": BIT_OR}

FLOAT_LITERALS = (
    "0.0", "1.0", "0.1", "0.5", "1.5", "2.0", "3.25", "100.0", "0.3333", "7.0e-5", "0.0001", "1.0e15", "1.0e16",
    "123456.789", "16777217.0", "1.0e10", "2.5e-8",
)
WIDE_FLOAT_LITERALS = ("1.0e300", "1.0e-300", "5.0e-324", "9007199254740993.0", "1.7976931348623157e308", "1.0e100")
WORDS = ("", "a", "b", "ab", "abc", "ba", "héllo", "中文", "x y", "Zed", "0", "-1", "aXbXc", "é")

# Functions of a type parameter: the text, how each parameter takes its value,
# and what the twin gives back. The type of a use replaces `T`.
GENERIC = {
    "passedOn": (["fn passedOn<T>(value: move T) -> T { return value }"], ("move",), "value"),
    "chosen": (["fn chosen<T>(value: move T, other: move T, first: bool) -> T {",
                "    if (first) { return value }", "    return other", "}"],
               ("move", "move", "bool"), "value if first else other"),
    "again": (["fn again<T: Copyable>(value: T) -> T {", "    const kept = copy value", "    return kept", "}"],
              ("read",), "value"),
    "lastOf": (["fn lastOf<T>(items: Array<T>, value: T) -> T {", "    var all = copy items", "    all.push(copy value)",
                "    return copy all[len(all) - 1]", "}"], ("array", "read"), "value"),
    "exchanged": (["struct Held<T> {", "    value: T",
                   "    ref changed(next: move T) -> T { return exchange(ref this.value, move next) }", "}",
                   "fn exchanged<T>(value: move T, other: move T, last: bool) -> T {",
                   "    var held = Held<T>{value: move value}", "    const old = held.changed(move other)",
                   "    if (last) { return held.changed(move old) }",
                   "    return old", "}"],
                  ("move", "move", "bool"), "other if last else value"),
}


# Invisible brackets around every generated expression, the same number on both
# sides of the pair. They let the reducer swap one expression in both texts.
OPEN, SEAL, CLOSE = "\ue000", "\ue001", "\ue002"
MARKS = re.compile(f"{OPEN}\\d+{SEAL}|{CLOSE}")


def unmarked(text: str) -> str:
    return MARKS.sub("", text)


def ungroup(text: str) -> str:
    """Drop parentheses that enclose the whole text, marks left in place."""
    while True:
        plain, depth = unmarked(text), 0
        for index, letter in enumerate(plain):
            depth += (letter == "(") - (letter == ")")
            if depth == 0:
                break
        if not plain.startswith("(") or index != len(plain) - 1:
            return text
        first, last = text.index("("), text.rindex(")")
        text = text[:first] + text[first + 1 : last] + text[last + 1 :]


def plain_branch(text: str) -> bool:
    """Whether `text` may stand between `?` and `:` in today's parser.

    It must not end in a grouping `(...)`, which the parser then takes for a
    lambda head, and it must not be a conditional expression itself.
    """
    plain, opened = unmarked(text), []
    for index, letter in enumerate(plain):
        if letter in "([{":
            opened.append(index)
        elif letter in ")]}":
            start = opened.pop()
            if index == len(plain) - 1 and letter == ")" and not re.search(r"[\w\])]$", plain[:start]):
                return False
        elif letter == "?" and not opened and plain[index : index + 2] == "? ":
            return False
    return True


def after(text: str, at: int) -> int:
    """The position behind the mark that closes the expression open at `at`."""
    depth = 1
    while depth:
        match = MARKS.search(text, at)
        depth += -1 if match.group() == CLOSE else 1
        at = match.end()
    return at


def resolve(text: str, swaps: dict[int, str]) -> str:
    """Put each swapped expression in place of the marked original."""
    out, at = [], 0
    while match := MARKS.search(text, at):
        out.append(text[at : match.start()])
        at = match.end()
        if match.group() != CLOSE and int(match.group()[1:-1]) in swaps:
            at = after(text, at)
            out.append(resolve(swaps[int(match.group()[1:-1])], swaps))
    return "".join(out) + text[at:]


@dataclass(frozen=True)
class Expr:
    x: str
    p: str
    strength: int = ATOM
    bare: bool = False  # an untyped literal that needs its type from context


def only_read(value: Expr) -> Expr:
    """The same value where nothing keeps it: a place then needs no copy."""
    whole = re.fullmatch(r"copy [\w.]+", unmarked(value.x))
    return Expr(value.x.replace("copy ", "", 1), value.p, ATOM, value.bare) if whole else value


@dataclass(eq=False)
class Place:
    """A readable binding or field. Writable ones know how to store in Python."""

    x: str
    p: str
    ty: object
    writable: bool = False
    function: "Function | None" = None
    root: "Place | None" = None  # the variable a struct field lives in
    path: tuple[str, ...] = ()
    parameter: bool = False
    captured: bool = False  # a closure that is still callable holds it
    counter: bool = False  # a `var` that only its loop advances
    narrowed: bool = False  # nullable outside the branch, and inside a closure or cleanup
    repeated: bool = False  # bound once per round of a loop

    def store(self, value: str) -> str:
        if not self.root:
            return f"{self.p} = {value}"
        for depth in range(len(self.path) - 1, -1, -1):
            holder = ".".join((self.root.p,) + self.path[:depth])
            value = f"{holder}._replace({self.path[depth]}={value})"
        return f"{self.root.p} = {value}"


class Block:
    """Statements in one pair of braces. A function body also names its scope."""

    def __init__(self, function: "Function | None" = None):
        self.statements: list[Statement] = []
        self.function = function

    def xray(self, dropped: set[int], depth: int) -> list[str]:
        return [line for s in self.statements if id(s) not in dropped for line in s.render(s.x, dropped, depth, "xray")]

    def python(self, dropped: set[int], depth: int) -> list[str]:
        lines = []
        pad = "    " * depth
        if self.function:
            names = sorted(stored_outside(self, self.function, dropped))
            lines += [f"{pad}nonlocal {', '.join(names)}"] if names else []
            lines.append(f"{pad}tick()")
        kept = [s for s in self.statements if id(s) not in dropped]
        for index, statement in enumerate(kept):
            lines += statement.render(statement.p, dropped, depth, "python")
            if statement.cleanup:
                rest = Block()
                rest.statements = kept[index + 1 :]
                lines += [f"{pad}try:", *rest.python(dropped, depth + 1), f"{pad}finally:"]
                return lines + statement.cleanup.python(dropped, depth + 1)
        return lines or [f"{pad}pass"]


@dataclass(eq=False)
class Statement:
    x: list
    p: list
    stores: tuple[Place, ...] = ()
    cleanup: Block | None = None
    fixed: bool = False  # the program would be malformed without it

    def render(self, parts: list, dropped: set[int], depth: int, side: str) -> list[str]:
        lines = []
        for part in parts:
            if isinstance(part, Block):
                lines += getattr(part, side)(dropped, depth + 1)
            elif isinstance(part, tuple):  # a block indented further than its brace
                lines += getattr(part[1], side)(dropped, depth + part[0])
            else:
                lines.append("    " * depth + part)
        return lines

    def blocks(self) -> list[Block]:
        parts = self.p + ([self.cleanup] if self.cleanup else [])
        return [p[1] if isinstance(p, tuple) else p for p in parts if not isinstance(p, str)]


def stored_outside(block: Block, function: "Function", dropped: set[int]) -> set[str]:
    """Names this function assigns but an enclosing one owns."""
    names = set()
    for statement in block.statements:
        if id(statement) in dropped:
            continue
        for place in statement.stores:
            variable = place.root or place
            if variable.function is not function and variable.p.isidentifier():
                names.add(variable.p)
        for inner in statement.blocks():
            if not inner.function:
                names |= stored_outside(inner, function, dropped)
    return names


@dataclass(eq=False)
class Parameter:
    place: Place
    mode: str = "read"  # read, move, ref, fuel or callback
    default: Expr | None = None


@dataclass(eq=False)
class Function:
    x: str
    p: str
    returns: object = None
    parameters: list[Parameter] = field(default_factory=list)
    raises: str | None = None
    receiver: str | None = None

    def needs_statement(self) -> bool:
        return any(p.mode == "ref" for p in self.parameters)


@dataclass
class Nominal:
    """A declared struct, class or enum: field types, or payloads by variant."""

    name: str
    fields: dict[str, object] = field(default_factory=dict)
    variants: dict[str, dict[str, object]] = field(default_factory=dict)
    methods: list[Function] = field(default_factory=list)

    def plain(self) -> bool:
        return not any(self.variants.values())


@dataclass
class Program:
    heading: list[Statement]
    functions: list[Statement]
    globals: list[Statement]
    entry: list[Statement]
    printed: list[Statement]  # functions in source order
    types: dict[int, object]  # the type of each marked expression
    bare: set[int]  # those that lean on the type of their position

    def statements(self) -> list[Statement]:
        """Every droppable statement, outermost first."""
        found = []

        def visit(statement: Statement) -> None:
            if not statement.fixed:
                found.append(statement)
            for block in statement.blocks():
                for inner in block.statements:
                    visit(inner)

        for statement in self.heading + self.functions + self.globals + self.entry:
            visit(statement)
        return found

    def marked(self, side: str, cut: "Cut") -> str:
        """One of the two texts with the expression marks still in it."""
        block = Block()
        order = self.globals + self.printed if side == "xray" else self.functions + self.globals
        block.statements = self.heading + order + self.entry
        lines = getattr(block, side)(cut.dropped, 0 if side == "xray" else 1)
        if side == "python":
            lines = ["from random_program_twin import *", "", "", "def program():", *lines, "", "run(program)"]
        return "\n".join(lines) + "\n"

    def xray(self, cut: "Cut | None" = None) -> str:
        cut = cut or Cut()
        return resolve(self.marked("xray", cut), {k: v.x for k, v in cut.swaps.items()})

    def python(self, cut: "Cut | None" = None) -> str:
        cut = cut or Cut()
        return resolve(self.marked("python", cut), {k: v.p for k, v in cut.swaps.items()})

    def sound(self, cut: "Cut") -> bool:
        """Every generated name the twin still reads is still bound somewhere."""
        bound, read = set(), set()
        for node in ast.walk(ast.parse(self.python(cut))):
            if isinstance(node, ast.Name):
                (read if isinstance(node.ctx, ast.Load) else bound).add(node.id)
            elif isinstance(node, (ast.FunctionDef, ast.ClassDef)):
                bound.add(node.name)
            elif isinstance(node, ast.arg):
                bound.add(node.arg)
        return all(name in bound for name in read if re.fullmatch(r"[tSCmc]\d+", name))

    def simpler(self, cut: "Cut") -> dict[int, list[Expr]]:
        """Replacements to try for each expression left, outermost first."""
        x, p = self.spans(self.marked("xray", cut), cut, "x"), self.spans(self.marked("python", cut), cut, "p")
        found = {}
        for number, text in x.items():
            ty = self.types[number]
            literals = []
            if isinstance(ty, str) and number in p:
                word = {"bool": ("true", "True"), "string": ('"a"', "'a'")}.get(ty, ("1.5",) * 2 if ty in FLOATS else ("1",) * 2)
                literals = [Expr(word[0] if ty in ("i64", "f64", "bool", "string") else f"({word[0]} as {ty})", word[1])]
            inner = [int(m.group()[1:-1]) for m in MARKS.finditer(text) if m.group() != CLOSE]
            parts = [Expr(f"({OPEN}{i}{SEAL}{x[i]}{CLOSE})", f"{OPEN}{i}{SEAL}{p[i]}{CLOSE}")
                     for i in inner if self.types[i] == ty and i not in self.bare and i in x and i in p]
            found[number] = [e for e in literals + parts if len(unmarked(e.x)) < len(unmarked(text))]
        return found

    @staticmethod
    def spans(text: str, cut: "Cut", side: str) -> dict[int, str]:
        """The marked text of every expression that is still reachable."""
        found, opened, at = {}, [], 0
        while match := MARKS.search(text, at):
            at = match.end()
            if match.group() == CLOSE:
                number, start = opened.pop()
                found[number] = text[start : match.start()]
                continue
            number = int(match.group()[1:-1])
            if number in cut.swaps:
                swap = getattr(cut.swaps[number], side)
                text = text[:at] + swap + text[after(text, at) - 1 :]
            opened.append((number, at))
        return dict(sorted(found.items(), key=lambda item: -len(item[1])))


@dataclass(frozen=True)
class Cut:
    """What the reducer took out of a program."""

    dropped: frozenset[int] = frozenset()
    swaps: dict[int, Expr] = field(default_factory=dict)


class Generator:
    def __init__(self, seed: str):
        self.rng = random.Random(seed)
        self.risky = self.rng.random() < 0.15  # may end in a language panic
        self.places: list[Place] = []
        self.frame = 0  # index in places where the current block began
        self.functions: list[Function] = []
        self.structs: list[Nominal] = []
        self.classes: list[Nominal] = []
        self.enums: list[Nominal] = []
        self.serial = 0
        self.function: Function | None = None
        self.raising: str | None = None  # error type a call may raise here
        self.loops: list[str | None] = []
        self.barrier: int | None = None  # places below it need capture admission
        self.registered = False  # a cleanup of this function may be pending here
        self.in_cleanup = False
        self.handing = False  # the value being written goes to a `move` parameter
        self.types: dict[int, object] = {}
        self.bare: set[int] = set()
        self.generics: dict[str, tuple[str, Statement]] = {}  # the twin's name and the text of each that is used

    # --- names, types and places --------------------------------------------

    def unique(self, stem: str) -> str:
        self.serial += 1
        return f"{stem}{self.serial}"

    def chance(self, probability: float) -> bool:
        return self.rng.random() < probability

    def declare(self, ty, initial: str = "", writable: bool = False, parameter: bool = False) -> Place:
        """Bind a new name, sometimes shadowing one from an outer block."""
        taken = {p.x for p in self.places[self.frame :]}
        outer = [p.x for p in self.places[: self.frame] if p.x.isidentifier() and p.x not in taken and not p.captured]
        outer = [name for name in outer if name not in initial and name != "this"]
        shadow = bool(outer) and not parameter and self.chance(0.12)
        name = self.rng.choice(outer) if shadow else self.unique("v")
        place = Place(name, self.unique("t"), ty, writable, self.function, parameter=parameter,
                      repeated=bool(self.loops))
        self.places.append(place)
        return place

    def visible(self) -> list[Place]:
        """Every readable place here, fields included, shadowed names left out."""
        found, seen = [], set()
        for index in range(len(self.places) - 1, -1, -1):
            place = self.places[index]
            if place.x in seen:
                continue
            seen.add(place.x)
            if place.narrowed and index < max(self.barrier or 0, self.in_cleanup or 0):
                continue
            if self.barrier is not None and index < self.barrier:
                lent = place.parameter and place.writable  # the closure would need the place of the caller
                if place.function and (place.ty not in CAPTURED or lent or place.writable and place.ty != "i64"):
                    continue
            found.append(place)
            found += self.fields_of(place, place, ())
        return found

    def fields_of(self, place: Place, root: Place, path: tuple[str, ...]) -> list[Place]:
        if not isinstance(place.ty, tuple) or place.ty[0] not in ("struct", "class"):
            return []
        nominal = next(n for n in self.structs + self.classes if n.name == place.ty[1])
        found = []
        for name, ty in nominal.fields.items():
            inner = Place(f"{place.x}.{name}", f"{place.p}.{name}", ty, function=place.function)
            if place.ty[0] == "class":
                inner.writable = True
                found.append(inner)
            else:
                # A struct held by a module binding cannot be updated in place yet.
                inner.writable = root.writable and root.function is not None
                inner.root, inner.path = root, path + (name,)
                found += [inner, *self.fields_of(inner, root, inner.path)]
        return found

    def pick(self, ty, writable: bool = False) -> Place | None:
        found = [p for p in self.visible() if p.ty == ty and (p.writable or not writable)]
        return self.rng.choice(found) if found else None

    def spell(self, ty) -> str:
        if isinstance(ty, str):
            return ty
        if ty[0] == "array":
            return f"Array<{self.spell(ty[1])}>"
        if ty[0] == "opt":
            return f"{self.spell(ty[1])}?"
        if ty[0] == "map":
            return "Map<string, i64>"
        if ty[0] == "fn":
            return f"fn({', '.join(map(self.spell, ty[1]))}) -> {self.spell(ty[2])}"
        return ty[1]

    def scalar(self, allowed=SCALARS) -> str:
        return "i64" if self.chance(0.3) else self.rng.choice(allowed)

    def value_type(self):
        """A type a local, a parameter or a result can have."""
        roll = self.rng.random()
        if roll < 0.2:
            return ("array", self.rng.choice(ELEMENTS) if self.chance(0.6) else "i64")
        if roll < 0.28:
            return ("opt", self.scalar())
        nominal = [("struct", n.name) for n in self.structs] + [("enum", n.name) for n in self.enums]
        if roll < 0.42 and nominal:
            return self.rng.choice(nominal)
        return self.scalar()

    # --- literals -----------------------------------------------------------

    def integer(self, ty: str) -> int:
        low, high = int_range(ty)
        value = self.rng.choice((
            self.rng.randrange(4), self.rng.randrange(4), self.rng.randrange(100), low, high, high - 1, low + 1,
            -self.rng.randrange(1, 20), self.rng.randrange(low, high + 1), 1 << self.rng.randrange(INT_BITS[ty]),
        ))
        return min(max(value, low), high)

    def literal(self, ty, typed: bool) -> Expr:
        """A literal; `typed` says the position already supplies the type."""
        if ty in INT_BITS:
            value = self.integer(ty)
            plain = Expr(str(value), str(value), ATOM if value >= 0 else PREFIX, bare=ty != "i64")
        elif ty in FLOATS:
            word = self.rng.choice(FLOAT_LITERALS + (WIDE_FLOAT_LITERALS if ty == "f64" else ()))
            value = exact_f32(Fraction(word)) if ty == "f32" else float(word)
            minus = "-" if self.chance(0.2) else ""
            plain = Expr(minus + word, minus + repr(value), PREFIX if minus else ATOM, bare=ty == "f32")
        elif ty == "bool":
            value = self.chance(0.5)
            plain = Expr("true" if value else "false", str(value))
        else:
            word = self.rng.choice(WORDS)
            plain = Expr(f'"{word}"', repr(word))
        if plain.bare and not typed:
            return Expr(f"({plain.x} as {ty})", plain.p)
        return plain

    def has_container(self, ty) -> bool:
        if ty[0] == "struct":
            return any(map(self.has_container, next(n for n in self.structs if n.name == ty[1]).fields.values()))
        return ty[0] in ("array", "map")

    def leaf(self, ty, typed: bool) -> Expr:
        place = self.pick(ty) if self.chance(0.8) else None
        if place and ((place.root or place).parameter or self.handing) and self.has_container(ty):
            # A parameter lends its containers, and only a copy can be kept. So
            # it is with any name when the value is handed over.
            return Expr(f"copy {place.x}", place.p, PREFIX)
        if place:
            return Expr(place.x, place.p)
        if isinstance(ty, str):
            return self.literal(ty, typed)
        kind = ty[0]
        if kind == "array":
            items = [self.leaf(ty[1], typed) for _ in range(self.rng.randrange(0 if typed else 1, 5))]
            return Expr(f"[{', '.join(i.x for i in items)}]", f"({''.join(i.p + ', ' for i in items)})")
        if kind == "opt":
            if typed and self.chance(0.4):
                return Expr("null", "None")
            return self.leaf(ty[1], typed) if typed else self.ternary_opt(ty)
        if kind == "struct":
            return self.construct(ty, 0)
        if kind == "enum":
            return self.variant(ty, 0)
        if kind == "fn":
            return self.closure(ty, 1)
        raise AssertionError(f"no leaf for {ty}")

    def ternary_opt(self, ty) -> Expr:
        condition, value = self.leaf("bool", False), self.leaf(ty[1], False)
        return Expr(f"({condition.x} ? {value.x} : null)", f"({value.p} if {condition.p} else None)")

    # --- expressions --------------------------------------------------------

    def wrap(self, expression: Expr, strength: int) -> str:
        """Parenthesize where precedence needs it, and now and then anyway."""
        if expression.strength < strength or self.chance(0.05):
            return f"({expression.x})"
        return expression.x

    def expr(self, ty, depth: int, typed: bool = False, widen: bool = True) -> Expr:
        """An expression of type `ty`; a declared position also takes a narrower one."""
        narrower = NARROWER.get(ty) if typed and widen else None
        if narrower and self.chance(0.15):
            # The operation keeps its own width: only its result is widened.
            return self.expr(self.rng.choice(narrower), depth)
        made = self.compose(ty, depth, typed)
        number = len(self.types)
        self.types[number] = ty
        if made.bare:
            self.bare.add(number)
        return Expr(f"{OPEN}{number}{SEAL}{made.x}{CLOSE}", f"{OPEN}{number}{SEAL}{made.p}{CLOSE}", made.strength, made.bare)

    def compose(self, ty, depth: int, typed: bool) -> Expr:
        if typed and ty in NUMBERS and self.chance(0.12):
            return self.literals(ty, min(max(depth, 1), 3))
        if depth <= 0 or self.chance(0.15):
            return self.leaf(ty, typed)
        choices = [self.ternary, self.ternary, self.select, self.call, self.call, self.item, self.callback_call]
        if ty in INT_BITS:
            choices += [self.binary] * 6 + [self.unary, self.convert, self.convert, self.mixed]
            if ty == "i64":
                choices += [self.measure, self.measure, self.exact_i64, self.reduce]
        elif ty in FLOATS:
            choices += [self.binary] * 5 + [self.unary, self.convert, self.convert, self.mixed]
        elif ty == "bool":
            choices += [self.compare] * 5 + [self.logic] * 4 + [self.query] * 2
        elif ty == "string":
            choices += [self.concat] * 3 + [self.interpolate] * 3 + [self.to_text, self.to_text, self.string_member]
        elif ty[0] == "array":
            choices = [self.ternary, self.call, self.array_value, self.array_value, self.array_value]
        elif ty[0] == "struct":
            choices = [self.ternary, self.call, self.construct, self.construct]
        elif ty[0] == "enum":
            choices = [self.ternary, self.call, self.variant, self.variant]
        elif ty[0] == "opt":
            choices = [self.call, self.call]
        else:
            return self.leaf(ty, typed)
        if ty in SCALARS:
            choices.append(self.default)
        choices.append(self.generic)
        for _ in range(4):
            made = self.rng.choice(choices)(ty, depth - 1)
            if made:
                return made
        return self.leaf(ty, typed)

    def literals(self, ty: str, depth: int) -> Expr:
        """An expression of literals only, computed in the type of its position.

        Its conditions and shift counts are ordinary expressions with their own
        type. They run where they are written, before an operand to the right."""
        if depth <= 0 or self.chance(0.15):
            made = self.literal(ty, True)
            return Expr(made.x, made.p, made.strength, bare=True)
        steps = ["neg", "ternary", "ternary", "binary", "binary", "binary"]
        if ty in INT_BITS:
            steps += ["inv", "shift"] + ["divide"] * (ty in DIVIDES)
        step = self.rng.choice(steps)
        if step == "ternary":
            condition = self.expr("bool", depth - 1)
            yes, no = self.literals(ty, depth - 1), self.literals(ty, depth - 1)
            if not plain_branch(ungroup(yes.x)):
                yes = self.literals(ty, 0)
            text = f"{self.wrap(condition, OR)} ? {ungroup(yes.x)} : {self.wrap(no, TERNARY)}"
            return Expr(text, f"({yes.p} if {condition.p} else {no.p})", TERNARY, bare=True)
        left = self.literals(ty, depth - 1)
        if step == "neg" and ty[0] == "u" and unmarked(left.x).strip("()").isdigit():
            step = "inv"  # `-3` is one literal, which an unsigned type cannot hold
        if step in ("neg", "inv"):
            inner = self.wrap(left, PREFIX)
            inner = f"({inner})" if unmarked(inner).startswith("-") else inner
            return Expr(("-" if step == "neg" else "~") + inner, f'{step}("{ty}", {left.p})', PREFIX, bare=True)
        if step == "shift":
            count = self.expr(self.rng.choice(INTS), depth - 1)
            name, strength = ARITHMETIC["<<"]
            return Expr(f"{self.wrap(left, strength)} << {self.wrap(count, strength + 1)}",
                        f'{name}("{ty}", {left.p}, {count.p})', strength, bare=True)
        if step == "divide":
            operator, right = self.rng.choice("/%"), self.number(self.integer(ty) or 1)
        else:
            operator = self.rng.choice("+-*/" if ty in FLOATS else "+-*&|^")
            right = self.literals(ty, depth - 1)
        strength = BITWISE.get(operator) or ARITHMETIC[operator][1]
        text = f"{self.wrap(left, strength)} {operator} {self.wrap(right, strength + 1)}"
        if operator in BITWISE:
            return Expr(text, f"({left.p} {operator} {right.p})", strength, bare=True)
        return Expr(text, f'{ARITHMETIC[operator][0]}("{ty}", {left.p}, {right.p})', strength, bare=True)

    def number(self, value: int) -> Expr:
        """A literal operand, which takes the type of the other one."""
        return Expr(str(value), str(value), ATOM if value >= 0 else PREFIX)

    def pair(self, ty, depth: int) -> tuple[Expr, Expr]:
        """Two operands of one type, in either order of generation."""
        first = self.expr(ty, depth)
        second = self.expr(ty, depth, True, widen=False)
        return (second, first) if self.chance(0.3) else (first, second)

    def binary(self, ty, depth: int) -> Expr | None:
        if ty in FLOATS:
            operator = self.rng.choice("+-*/")
            left, right = self.pair(ty, depth)
        else:
            operator = self.rng.choice(("+", "-", "*", "+", "-", "*", "&", "|", "^", "<<", ">>", "/", "%"))
            if operator in "/%" and ty not in DIVIDES:
                return None
            if operator in ("<<", ">>"):
                left = self.expr(ty, depth)
                if self.chance(0.7):
                    right = self.number(self.rng.randrange(-2 if ty[0] == "i" else 0, 70))
                else:
                    right = self.expr(ty, depth)  # a count takes no type from the left
            elif operator in "/%" and not self.risky:
                left = self.expr(ty, depth)
                right = self.number(self.integer(ty) or 1)
            elif operator in "/%" and ty == "i64":
                # Literals that always divide by zero may be refused when compiled.
                left, right = self.expr(ty, depth), self.expr(ty, depth)
                right = Expr(f"({self.wrap(right, PREFIX)} as i64)", right.p)
            else:
                left, right = self.pair(ty, depth)
        strength = BITWISE.get(operator) or ARITHMETIC[operator][1]
        text = f"{self.wrap(left, strength)} {operator} {self.wrap(right, strength + 1)}"
        if operator in BITWISE:
            return Expr(text, f"({left.p} {operator} {right.p})", strength)
        return Expr(text, f'{ARITHMETIC[operator][0]}("{ty}", {left.p}, {right.p})', strength)

    def mixed(self, ty, depth: int) -> Expr | None:
        """One operand of a narrower type, widened by the operation itself."""
        if ty not in NARROWER:
            return None
        operator = self.rng.choice("+-*")
        name, strength = ARITHMETIC[operator]
        # An operand made of literals would take the other's type, so the wide
        # side is a binding or a cast. A cast of f64 to itself is not lowered.
        place, right = self.pick(ty), self.expr(self.rng.choice(NARROWER[ty]), depth)
        if place and self.chance(0.6):
            left = Expr(place.x, place.p)
        elif ty in INT_BITS:
            wide = self.expr(ty, depth)
            left = Expr(f"({self.wrap(wide, PREFIX)} as {ty})", wide.p)
        else:
            return None
        if self.chance(0.5):
            left, right = right, left
        text = f"{self.wrap(left, strength)} {operator} {self.wrap(right, strength + 1)}"
        return Expr(text, f'{name}("{ty}", {left.p}, {right.p})', strength)

    def unary(self, ty, depth: int) -> Expr:
        operand = self.expr(ty, depth)
        operator = "-" if ty in FLOATS else self.rng.choice("-~")
        inner = self.wrap(operand, PREFIX)
        inner = f"({inner})" if unmarked(inner).startswith("-") else inner
        return Expr(operator + inner, f'{"neg" if operator == "-" else "inv"}("{ty}", {operand.p})', PREFIX)

    def convert(self, ty, depth: int) -> Expr | None:
        source = self.rng.choice([t for t in NUMBERS if t != ty])
        if source in FLOATS and ty in INT_BITS:
            if ty != "i64":
                return None
            operand = self.expr(source, depth)
            if not self.risky:
                place = self.pick(source)
                if not place:
                    return None
                spare = "0.5" if source == "f64" else "(0.5 as f32)"
                operand = Expr(f"{place.x} > -9.0e6 && {place.x} < 9.0e6 ? {place.x} : {spare}",
                               f"({place.p} if -9.0e6 < {place.p} < 9.0e6 else 0.5)", TERNARY)
        else:
            operand = self.expr(source, depth)
        return Expr(f"({self.wrap(operand, PREFIX)} as {ty})", f'conv("{source}", "{ty}", {operand.p})')

    def compare(self, ty, depth: int) -> Expr | None:
        kind = self.scalar()
        operators = ("==", "!=") if kind == "bool" else ("==", "!=", "<", "<=", ">", ">=")
        plain = [("enum", n.name) for n in self.enums if n.plain()]
        if plain and self.chance(0.15):
            kind, operators = self.rng.choice(plain), ("==", "!=")
        operator = self.rng.choice(operators)
        left, right = self.pair(kind, depth)
        if kind in INT_BITS and unmarked(left.x).strip("()") == unmarked(right.x).strip("()"):
            return None  # the C compiler refuses an integer compared with itself
        strength = EQUALITY if operator in ("==", "!=") else RELATION
        text = f"{self.wrap(left, strength + 1)} {operator} {self.wrap(right, strength + 1)}"
        return Expr(text, f"({left.p} {operator} {right.p})", strength)

    def logic(self, ty, depth: int) -> Expr:
        operator = self.rng.choice(("&&", "||", "!"))
        left = self.expr("bool", depth)
        if operator == "!":
            return Expr(f"!{self.wrap(left, PREFIX)}", f"(not {left.p})", PREFIX)
        right = self.expr("bool", depth)
        strength, word = (AND, "and") if operator == "&&" else (OR, "or")
        text = f"{self.wrap(left, strength)} {operator} {self.wrap(right, strength + 1)}"
        return Expr(text, f"({left.p} {word} {right.p})", strength)

    def query(self, ty, depth: int) -> Expr | None:
        kind = self.rng.choice(("contains", "startsWith", "endsWith", "array", "null", "every", "some"))
        if kind == "null":
            place = self.optional_place()
            # An assignment narrows a `var`, and then there is no null to test.
            if not place or place.writable:
                return None
            operator = self.rng.choice(("==", "!="))
            word = "is" if operator == "==" else "is not"
            # Compared once more, so that the test does not narrow the binding.
            return Expr(f"({place.x} {operator} null) == true", f"({place.p} {word} None)", EQUALITY)
        if kind in ("array", "every", "some"):
            element = self.rng.choice(("i64", "string") if kind == "array" else ("i64",))
            place = self.pick(("array", element))
            if not place:
                return None
            if kind == "array":
                value = self.expr(element, depth)
                return Expr(f"{place.x}.contains({value.x})", f"contains({place.p}, {value.p})")
            argument, body = self.arrow(("i64",), "bool", depth)
            word = "all" if kind == "every" else "any"
            return Expr(f"{place.x}.{kind}({argument[0].x} => {body.x})",
                        f"{word}({body.p} for {argument[0].p} in {place.p})")
        receiver, part = self.leaf("string", False), self.expr("string", depth)
        python = {"contains": f"contains({receiver.p}, {part.p})", "startsWith": f"{receiver.p}.startswith({part.p})",
                  "endsWith": f"{receiver.p}.endswith({part.p})"}[kind]
        return Expr(f"{receiver.x}.{kind}({part.x})", python)

    def optional_place(self, inner=None) -> Place | None:
        found = [p for p in self.visible() if p.ty[0] == "opt" and (inner is None or p.ty[1] == inner)]
        return self.rng.choice(found) if found else None

    def default(self, ty, depth: int) -> Expr | None:
        """`??` over a nullable place, or a checked unwrap in a risky program."""
        place = self.optional_place(ty)
        if not place:
            return None
        if self.risky and self.chance(0.3):
            return Expr(f"{place.x}!", f"unwrap({place.p})")
        other = self.expr(ty, depth, True)
        return Expr(f"({place.x} ?? {self.wrap(other, OR)})", f"({place.p} if {place.p} is not None else {other.p})")

    def ternary(self, ty, depth: int) -> Expr | None:
        condition, yes, no = self.expr("bool", depth), self.expr(ty, depth), self.expr(ty, depth)
        if not plain_branch(ungroup(yes.x)):
            yes = self.leaf(ty, False)
            if not plain_branch(ungroup(yes.x)):
                return None
        text = f"{self.wrap(condition, OR)} ? {ungroup(yes.x)} : {self.wrap(no, TERNARY)}"
        return Expr(text, f"({yes.p} if {condition.p} else {no.p})", TERNARY)

    def arms(self, kind, result, bodies) -> tuple[list[str], list[tuple[str, object]], str]:
        """Arms of a match over `kind`: Xray patterns, Python tests, the subject.

        `bodies` builds one arm after its pattern variables are in scope.
        """
        subject = self.unique("m")
        patterns, made = [], []

        def arm(pattern: str, test: str, bound: list[Place], guard: bool = False) -> None:
            before, frame = len(self.places), self.frame
            self.frame = before
            self.places += bound
            if guard:
                extra = self.expr("bool", 1)
                pattern, test = f"{pattern} if ({extra.x})", f"({test}) and {extra.p}"
            patterns.append(pattern)
            made.append((test, bodies(result)))
            del self.places[before:]
            self.frame = frame

        def bind(ty, python: str) -> Place:
            return Place(self.unique("n"), python, ty, function=self.function)

        if isinstance(kind, tuple):
            nominal = next(n for n in self.enums if n.name == kind[1])
            names = list(nominal.variants)
            self.rng.shuffle(names)
            open_end = len(names) > 1 and self.chance(0.3)
            for name in names[:-1] if open_end else names:
                payload = nominal.variants[name]
                test = f'{subject}[0] == "{name}"'
                for guard in (True, False) if self.chance(0.2) else (False,):
                    # A payload pattern binds each field under its declared name.
                    bound = [Place(f, f"{subject}[{i + 1}]", t, function=self.function)
                             for i, (f, t) in enumerate(payload.items())]
                    arm(f"{kind[1]}.{name}" + (f"{{{', '.join(payload)}}}" if payload else ""), test, bound, guard)
            if open_end:
                arm("_", "True", [])
            return patterns, made, subject
        if kind == "bool":
            arm("true", subject, [])
            arm("false", "True", [])
            return patterns, made, subject
        if kind == "string":
            for word in self.rng.sample(WORDS, self.rng.randrange(1, 4)):
                arm(f'"{word}"', f"{subject} == {word!r}", [])
        else:
            points = self.rng.sample(range(0, 5), 3)
            arm(str(points[0]), f"{subject} == {points[0]}", [])
            if self.chance(0.5):
                arm(f"{points[1]}, {points[2]}", f"{subject} in ({points[1]}, {points[2]})", [])
            if self.chance(0.5):
                low, high, closed = 5 + self.rng.randrange(5), 12 + self.rng.randrange(80), self.chance(0.5)
                arm(f"{low}..{'=' if closed else ''}{high}", f"{low} <= {subject} <{'=' if closed else ''} {high}", [])
            if self.chance(0.5):
                name = bind(kind, subject)
                arm(name.x, "True", [name], guard=True)
        arm("_", "True", [])
        return patterns, made, subject

    def match_kind(self):
        enums = [("enum", n.name) for n in self.enums]
        return self.rng.choice(enums) if enums and self.chance(0.5) else self.rng.choice(INTS + ("bool", "string"))

    def select(self, ty, depth: int) -> Expr | None:
        kind = self.match_kind()
        scrutinee = self.expr(kind, depth)
        patterns, made, subject = self.arms(kind, ty, lambda result: self.expr(result, min(depth, 1)))
        text = ", ".join(f"{pattern} => {body.x}" for pattern, (_, body) in zip(patterns, made))
        chain = "".join(f"{body.p} if {test} else " for test, body in made[:-1]) + made[-1][1].p
        return Expr(f"match ({scrutinee.x}) {{ {text} }}", f"(lambda {subject}: {chain})({scrutinee.p})", TERNARY)

    def arrow(self, inputs, result, depth: int) -> tuple[list[Place], Expr]:
        """Parameters and expression body of an arrow lambda."""
        saved = self.places, self.barrier, self.raising
        arguments = [Place(self.unique("w"), self.unique("t"), ty, function=self.function) for ty in inputs]
        # A nested closure cannot capture through its parent, only reach globals.
        local = {p.x for p in self.places if p.function}
        around = self.places if self.barrier is None else [p for p in self.places if p.x not in local]
        self.places, self.barrier, self.raising = around + arguments, len(around), None
        body = self.expr(result, min(depth, 2))
        self.places, self.barrier, self.raising = saved
        return arguments, body

    def closure(self, ty, depth: int) -> Expr:
        arguments, body = self.arrow(ty[1], ty[2], depth)
        names = ", ".join(a.p for a in arguments)
        spelled = ", ".join(f"{a.x}: {self.spell(a.ty)}" for a in arguments)
        head = arguments[0].x if len(arguments) == 1 and self.chance(0.3) else f"({spelled})"
        return Expr(f"{head} => {body.x}", f"(lambda {names}: {body.p})", TERNARY)

    def callback_call(self, ty, depth: int) -> Expr | None:
        if self.barrier is not None:
            return None
        found = [p for p in self.visible() if p.ty[0] == "fn" and p.ty[2] == ty]
        if not found:
            return None
        place = self.rng.choice(found)
        arguments = [self.expr(t, depth) for t in place.ty[1]]
        return Expr(f"{place.x}({', '.join(a.x for a in arguments)})", f"{place.p}({', '.join(a.p for a in arguments)})")

    def callable_here(self, function: Function) -> bool:
        return not function.needs_statement() and (not function.raises or function.raises == self.raising)

    def call(self, ty, depth: int) -> Expr | None:
        found: list[tuple[Function, Expr | None]] = [
            (f, None) for f in self.functions if f.returns == ty and self.callable_here(f)
        ]
        for place in self.visible():
            # A closure cannot call a method yet.
            if place.ty[0] == "class" and self.barrier is None:
                nominal = next(n for n in self.classes if n.name == place.ty[1])
                receiver = Expr(place.x, place.p)
                found += [(m, receiver) for m in nominal.methods if m.returns == ty and self.callable_here(m)]
        if not found:
            return None
        function, receiver = self.rng.choice(found)
        return self.invoke(function, receiver, depth)

    def handed(self, ty, depth: int) -> Expr:
        """A value that its receiver takes over, so nobody else may still have it."""
        outer, self.handing = self.handing, True
        value = self.expr(ty, depth, True)
        self.handing = outer
        return value

    def invoke(self, function: Function, receiver: Expr | None, depth: int, refs: dict | None = None,
               moved: dict = {}) -> Expr:
        values = []
        for parameter in function.parameters:
            place = parameter.place
            if parameter.mode == "ref":
                values.append(Expr(f"ref {refs[parameter][0].x}", refs[parameter][1]))
            elif parameter.mode == "fuel":
                count = str(self.rng.randrange(6))
                values.append(Expr(count, count))
            elif parameter.default and self.chance(0.4):
                values.append(None)
            elif parameter.mode == "move":
                values.append(moved[parameter] if parameter in moved else self.handed(place.ty, depth))
            else:
                values.append(only_read(self.expr(place.ty, depth, True)))
        named = False
        x, p = [], []
        order = list(zip(function.parameters, values))
        for parameter, value in order:
            named = named or value is None or (not function.receiver and self.chance(0.08))
            if value is None:
                continue
            x.append(f"{parameter.place.x}: {value.x}" if named else value.x)
            p.append(f"{parameter.place.p}={value.p}" if named else value.p)
        head_x = f"{receiver.x}.{function.x}" if receiver else function.x
        head_p = f"{receiver.p}.{function.p}" if receiver else function.p
        return Expr(f"{head_x}({', '.join(x)})", f"{head_p}({', '.join(p)})")

    def generic(self, ty, depth: int) -> Expr:
        """A value of `ty` through a function that knows it as a type parameter."""
        name = self.rng.choice([n for n, (_, modes, _) in GENERIC.items() if "array" not in modes or ty in ELEMENTS])
        text, modes, answer = GENERIC[name]
        if name not in self.generics:
            twin = self.unique("t")
            names = re.search(rf"fn {name}<[^(]*\((.*?)\) ->", "\n".join(text)).group(1)
            names = ", ".join(part.split(":")[0] for part in names.split(", "))
            self.generics[name] = twin, Statement(text, [f"def {twin}({names}):", f"    return {answer}"])
        values = []
        for mode in modes:
            if mode == "bool":
                values.append(self.expr("bool", min(depth, 1), True))
            elif mode == "move":
                values.append(self.handed(ty, depth))
            else:
                values.append(only_read(self.expr(("array", ty) if mode == "array" else ty, depth, True)))
        return Expr(f"{name}<{self.spell(ty)}>({', '.join(v.x for v in values)})",
                    f"{self.generics[name][0]}({', '.join(v.p for v in values)})")

    def item(self, ty, depth: int) -> Expr | None:
        """One array element, behind a length test unless the program is risky."""
        place = self.pick(("array", ty)) if ty in ELEMENTS else None
        if not place:
            return None
        if self.risky and self.chance(0.3):
            index = self.expr("i64", min(depth, 1))
            return Expr(f"{place.x}[{index.x}]", f"at({place.p}, {index.p})")
        index, other = self.rng.randrange(3), self.expr(ty, depth)
        return Expr(f"(len({place.x}) > {index} ? {place.x}[{index}] : {self.wrap(other, TERNARY)})",
                    f"({place.p}[{index}] if len({place.p}) > {index} else {other.p})")

    def measure(self, ty, depth: int) -> Expr | None:
        kind = self.rng.choice(("length", "length", "find", "find_item"))
        if kind == "length":
            container = self.rng.choice(("string", ("array", self.rng.choice(ELEMENTS)), ("map",)))
            value = self.pick(container)
            return Expr(f"len({value.x})", f"len({value.p})") if value else None
        if kind == "find_item":
            place = self.pick(("array", "i64"))
            value = self.expr("i64", depth)
            return Expr(f"{place.x}.indexOf({value.x})", f"position({place.p}, {value.p})") if place else None
        receiver, part = self.leaf("string", False), self.leaf("string", False)
        name, python = self.rng.choice((("indexOf", "find"), ("lastIndexOf", "rfind")))
        return Expr(f"{receiver.x}.{name}({part.x})", f"{receiver.p}.{python}({part.p})")

    def exact_i64(self, ty, depth: int) -> Expr | None:
        kind = self.rng.choice(("wrapping", "saturating", "checked", "parse"))
        if kind == "parse":
            value = self.expr("i64", depth)
            return Expr(f"(i64.tryParse(string({value.x})) ?? 0)", value.p)
        receiver = self.pick("i64")
        if not receiver:
            return None
        name, operator = self.rng.choice((("Add", "+"), ("Sub", "-"), ("Mul", "*")))
        other = self.expr("i64", depth)
        text, python = f"{receiver.x}.{kind}{name}({other.x})", f"{receiver.p} {operator} {other.p}"
        if kind == "wrapping":
            return Expr(text, f'wrap("i64", {python})')
        if kind == "saturating":
            return Expr(text, f"saturate({python})")
        spare = self.expr("i64", depth)
        return Expr(f"({text} ?? {self.wrap(spare, OR)})",
                    f"(lambda value, spare: spare() if value is None else value)(checked({python}), lambda: {spare.p})")

    def reduce(self, ty, depth: int) -> Expr | None:
        place = self.pick(("array", "i64"))
        if not place:
            return None
        arguments, body = self.arrow(("i64", "i64"), "i64", depth)
        initial = self.leaf("i64", False)  # a match is refused here for want of a type
        names = [a.x for a in arguments], [a.p for a in arguments]
        return Expr(f"{place.x}.reduce(({', '.join(names[0])}) => {body.x}, {initial.x})",
                    f"fold({place.p}, lambda {', '.join(names[1])}: {body.p}, {initial.p})")

    def concat(self, ty, depth: int) -> Expr:
        left, right = self.expr("string", depth), self.expr("string", depth)
        return Expr(f"{self.wrap(left, ADD)} + {self.wrap(right, ADD + 1)}", f"bounded({left.p} + {right.p})", ADD)

    def to_text(self, ty, depth: int) -> Expr:
        kind = self.scalar()
        value = self.expr(kind, depth)
        return Expr(f"string({value.x})", f'text("{kind}", {value.p})')

    def interpolate(self, ty, depth: int) -> Expr:
        x, p = "", []
        for _ in range(self.rng.randrange(1, 4)):
            word, kind = self.rng.choice(WORDS), self.scalar()
            value = self.expr(kind, depth)
            x += f"{word}${{{value.x}}}"
            p += [repr(word), f'text("{kind}", {value.p})']
        return Expr(f'"{x}"', f"bounded({' + '.join(p)})")

    def string_member(self, ty, depth: int) -> Expr | None:
        kind = self.rng.choice(("repeat", "replace", "replaceAll", "slice", "join"))
        if kind == "join":
            place = self.pick(("array", "string"))
            separator = self.leaf("string", False)
            return Expr(f"{place.x}.join({separator.x})", f"bounded({separator.p}.join({place.p}))") if place else None
        value = self.leaf("string", False)
        if kind == "repeat":
            count = self.rng.randrange(4)
            return Expr(f"{value.x}.repeat({count})", f"bounded({value.p} * {count})")
        if kind == "slice":
            place = self.pick("string")
            if not place:
                return None
            end = self.rng.randrange(1, 4)
            start = self.rng.randrange(end + 1)
            if self.risky and self.chance(0.3):
                return Expr(f"{place.x}.slice({start}, {end})", f"cut({place.p}, {start}, {end})")
            return Expr(f"(len({place.x}) >= {end} ? {place.x}.slice({start}, {end}) : {place.x})",
                        f"(cut({place.p}, {start}, {end}) if len({place.p}) >= {end} else {place.p})")
        old, new = self.rng.choice([w for w in WORDS if w]), self.leaf("string", False)
        limit = ", 1" if kind == "replace" else ""
        # The pattern is never empty, so the call cannot throw.
        return Expr(f'(try! {value.x}.{kind}("{old}", {new.x}))', f"bounded({value.p}.replace({old!r}, {new.p}{limit}))")

    def array_value(self, ty, depth: int) -> Expr | None:
        element = ty[1]
        kind = self.rng.choice(("literal", "literal", "concat", "map", "filter"))
        if kind == "literal":
            items = [self.expr(element, depth) for _ in range(self.rng.randrange(1, 5))]
            return Expr(f"[{', '.join(i.x for i in items)}]", f"({''.join(i.p + ', ' for i in items)})")
        if kind == "concat":
            place, other = self.pick(ty), only_read(self.leaf(ty, False))
            return Expr(f"{place.x}.concat({other.x})", f"bounded({place.p} + {other.p})") if place else None
        source = self.pick(("array", "i64"))
        if not source or (kind == "map" and element not in CALLBACK) or (kind == "filter" and element != "i64"):
            return None
        arguments, body = self.arrow(("i64",), element if kind == "map" else "bool", depth)
        x, p = arguments[0].x, arguments[0].p
        python = f"{body.p} for {p} in {source.p}" if kind == "map" else f"{p} for {p} in {source.p} if {body.p}"
        return Expr(f"{source.x}.{kind}({x} => {body.x})", f"tuple({python})")

    def construct(self, ty, depth: int) -> Expr:
        nominal = next(n for n in self.structs if n.name == ty[1])
        fields = [(name, self.expr(t, depth, True)) for name, t in nominal.fields.items()]
        self.rng.shuffle(fields)
        return Expr(f"{ty[1]}{{{', '.join(f'{n}: {v.x}' for n, v in fields)}}}",
                    f"{ty[1]}({', '.join(f'{n}={v.p}' for n, v in fields)})")

    def variant(self, ty, depth: int) -> Expr:
        nominal = next(n for n in self.enums if n.name == ty[1])
        name, payload = self.rng.choice(list(nominal.variants.items()))
        values = [(f, self.expr(t, depth, True)) for f, t in payload.items()]
        spelled = f"{{{', '.join(f'{f}: {v.x}' for f, v in values)}}}" if values else ""
        return Expr(f"{ty[1]}.{name}{spelled}", f'("{name}", {"".join(v.p + ", " for _, v in values)})')

    # --- statements ---------------------------------------------------------

    def block(self, size: int, depth: int, bound: list[Place] = (), opening: list[Statement] = (),
              shared: bool = False, closing=None) -> Block:
        """Random statements in a new scope, or in one the caller has opened.

        `closing` makes the last ones and sees every name bound before them.
        """
        before, frame = len(self.places), self.frame
        self.frame = frame if shared else before
        self.places += bound
        block = Block()
        block.statements += opening
        for _ in range(size):
            made = self.statement(depth)
            block.statements += made
            if made and made[-1].x[0].startswith(("break", "continue", "return", "throw")):
                break
        block.statements += closing() if closing else []
        del self.places[before:]
        self.frame = frame
        return block

    def statement(self, depth: int) -> list[Statement]:
        choices = [self.bind] * 6 + [self.assign] * 3 + [self.compound] * 4 + [self.emit] * 4
        choices += [self.mutate] * 3 + [self.call_with_ref, self.call_with_move, self.call_with_move, self.rebind_pair, self.unpack, self.assign_item]
        if self.function and self.function.x == "main" and not self.loops:
            choices += [self.bind_closure, self.counting_closure]
        if depth > 0:
            choices += [self.branch] * 4 + [self.count_loop, self.each_loop, self.while_loop] * 2
            choices += [self.match_statement] * 2 + [self.attempt] * 2 + [self.when_present, self.cleanup]
        if self.registered and not self.in_cleanup and self.barrier is None:
            choices += [self.leave_function] * 3
        if self.loops:
            choices += [self.leave_loop] * 2
        for _ in range(6):
            made = self.rng.choice(choices)(depth)
            if made:
                return made
        return self.emit(depth)

    def bind(self, depth: int) -> list[Statement]:
        ty = self.value_type()
        if self.classes and self.chance(0.15):
            kind = ("class", self.rng.choice(self.classes).name)
            other = self.pick(kind) if self.chance(0.5) else None  # a second name for one object
            value = Expr(other.x, other.p) if other else Expr(f"{kind[1]}()", f"{kind[1]}()")
            place = self.declare(kind, value.x)
            return [Statement([f"const {place.x} = {value.x}"], [f"{place.p} = {value.p}"])]
        if self.chance(0.06):
            words = self.rng.sample([w for w in WORDS if w], 2)
            values = [self.expr("i64", 1) for _ in words]
            place = self.declare(("map",), "".join(v.x for v in values), writable=True)
            pairs = [f'"{w}": {v.x}' for w, v in zip(words, values)], [f"{w!r}: {v.p}" for w, v in zip(words, values)]
            return [Statement([f"var {place.x}: Map<string, i64> = {{{', '.join(pairs[0])}}}"],
                              [f"{place.p} = {{{', '.join(pairs[1])}}}"])]
        annotated = self.chance(0.5) or ty[0] == "opt"
        value = self.expr(ty, 3, annotated)
        writable = self.chance(0.65)
        place = self.declare(ty, value.x, writable)
        note = f": {self.spell(ty)}" if annotated else ""
        return [Statement([f"{'var' if writable else 'const'} {place.x}{note} = {value.x}"], [f"{place.p} = {value.p}"])]

    def writable_place(self, kinds=None) -> Place | None:
        found = [p for p in self.visible() if p.writable and (kinds is None or p.ty in kinds)]
        return self.rng.choice(found) if found else None

    def assign(self, depth: int) -> list[Statement]:
        place = self.writable_place()
        if not place or place.ty == ("map",):
            return []
        value = self.expr(place.ty, 2, True)
        if unmarked(value.x) in (place.x, f"copy {place.x}"):
            return []
        return [Statement([f"{place.x} = {value.x}"], [f"_value = {value.p}", place.store("_value")], (place,))]

    def compound(self, depth: int) -> list[Statement]:
        place = self.writable_place(NUMBERS + ("string",))
        if not place:
            return []
        ty = place.ty
        if ty == "string":
            operator, value, python = "+=", self.expr(ty, 1), "bounded(_old + _value)"
        else:
            if ty in FLOATS:
                operator = self.rng.choice("+-*/")
            else:
                operator = self.rng.choice(("+", "-", "*", "+", "-", "&", "|", "^", "<<", ">>", "/", "%"))
                if place.x.isidentifier() and self.chance(0.1):
                    sign = self.rng.choice("+-")
                    step = f'{"add" if sign == "+" else "sub"}("{ty}", {place.p}, 1)'
                    return [Statement([f"{place.x}{sign * 2}"], [place.store(step)], (place,))]
            if operator in "/%" and ty in INT_BITS:
                if ty not in DIVIDES:
                    return []
                divisor = str(self.integer(ty) or 1)
                value = self.expr(ty, 1, True) if self.risky else Expr(divisor, divisor)
            elif operator in ("<<", ">>"):
                count = str(self.rng.randrange(0, 66))
                value = Expr(count, count)
            else:
                value = self.expr(ty, 2, True)
            python = (f"_old {operator} _value" if operator in BITWISE
                      else f'{ARITHMETIC[operator][0]}("{ty}", _old, _value)')
            operator += "="
        return [Statement([f"{place.x} {operator} {value.x}"],
                          [f"_old = {place.p}", f"_value = {value.p}", place.store(python)], (place,))]

    def printable(self, places: list[Place]) -> list[Place]:
        return [p for p in places if p.ty in SCALARS or p.ty == ("map",)
                or (p.ty[0] == "array" and p.ty[1] in ELEMENTS) or p.ty[0] == "opt"]

    @staticmethod
    def shown(place: Place) -> str:
        return f"text({place.ty!r}, {place.p})"

    def emit(self, depth: int) -> list[Statement]:
        x, p = [], []
        for _ in range(self.rng.choice((1, 1, 1, 2, 3))):
            places = self.printable(self.visible())
            if places and self.chance(0.4):
                place = self.rng.choice(places)
                x.append(place.x)
                p.append(self.shown(place))
            else:
                kind = self.scalar()
                value = self.expr(kind, 3)
                x.append(value.x)
                p.append(f'text("{kind}", {value.p})')
        return [Statement([f"print({', '.join(x)})"], [f"show({', '.join(p)})"])]

    def dump(self, places: list[Place]) -> list[Statement]:
        """Print what is in scope, so a wrong value cannot stay unobserved."""
        return [Statement([f'print("{p.x}", {p.x})'], [f'show("{p.x}", {self.shown(p)})'])
                for p in self.printable(places)]

    def mutate(self, depth: int) -> list[Statement]:
        found = [p for p in self.visible() if p.writable and p.ty[0] in ("array", "map")]
        if not found:
            return []
        place = self.rng.choice(found)
        if place.ty[0] == "map":
            key, value = self.rng.choice([w for w in WORDS if w]), self.expr("i64", 2)
            return [Statement([f'{place.x}["{key}"] = {value.x}'],
                              [f"_value = {value.p}", place.store(f"{{**{place.p}, {key!r}: _value}}")], (place,))]
        element = place.ty[1]
        kind = self.rng.choice(("push", "push", "pop", "reverse", "clear", "sort"))
        if kind == "push":
            value = self.expr(element, 2, True)
            return [Statement([f"{place.x}.push({value.x})"],
                              [f"_value = {value.p}", place.store(f"bounded({place.p} + (_value,))")], (place,))]
        if kind == "pop":
            taken = self.declare(("opt", element), place.x)
            return [Statement([f"const {taken.x} = {place.x}.pop()"],
                              [f"{taken.p}, _rest = pop({place.p})", place.store("_rest")], (place,))]
        if kind == "sort" and element not in ("i64", "string"):
            return []
        change = {"reverse": f"{place.p}[::-1]", "clear": "()", "sort": f"tuple(sorted({place.p}))"}[kind]
        return [Statement([f"{place.x}.{kind}()"], [place.store(change)], (place,))]

    def assign_item(self, depth: int) -> list[Statement]:
        found = [p for p in self.visible() if p.writable and p.ty[0] == "array" and not p.root]
        if not found:
            return []
        place = self.rng.choice(found)
        # A branching value cannot be stored into an array a class field holds.
        value = self.leaf(place.ty[1], True) if "." in place.p else self.expr(place.ty[1], 2, True)
        if self.risky and self.chance(0.3):
            index = self.leaf("i64", True) if "." in place.p else self.expr("i64", 1)
            return [Statement([f"{place.x}[{index.x}] = {value.x}"],
                              [f"_index = {index.p}", f"_value = {value.p}",
                               place.store(f"put({place.p}, _index, _value)")], (place,))]
        index = self.rng.randrange(3)
        inner = Block()
        inner.statements = [Statement([f"{place.x}[{index}] = {value.x}"],
                                      [f"_value = {value.p}", place.store(f"put({place.p}, {index}, _value)")], (place,))]
        return [Statement([f"if (len({place.x}) > {index + 1}) {{", inner, "}"],
                          [f"if len({place.p}) > {index + 1}:", inner])]

    def rebind_pair(self, depth: int) -> list[Statement]:
        by_type: dict = {}
        for place in self.visible():
            if place.writable and place.ty in TUPLED and place.x.isidentifier():
                by_type.setdefault(place.ty, []).append(place)
        pairs = [group for group in by_type.values() if len(group) > 1]
        if not pairs:
            return []
        left, right = self.rng.sample(self.rng.choice(pairs), 2)
        value = self.expr(left.ty, 1)
        # After some statements a line that opens with `(` reads as a call.
        return [Statement(['print("pair");', f"({left.x}, {right.x}) = ({right.x}, {value.x})"],
                          ['show("pair")', f"{left.p}, {right.p} = {right.p}, {value.p}"], (left, right))]

    def unpack(self, depth: int) -> list[Statement]:
        found = [f for f in self.functions if isinstance(f.returns, tuple) and f.returns[0] == "tuple"
                 and self.callable_here(f)]
        if not found:
            return []
        function = self.rng.choice(found)
        value = self.invoke(function, None, 1)
        places = [self.declare(ty, value.x) for ty in function.returns[1:]]
        return [Statement([f"const ({', '.join(p.x for p in places)}) = {value.x}"],
                          [f"{', '.join(p.p for p in places)} = {value.p}"])]

    def call_with_ref(self, depth: int) -> list[Statement]:
        found = [f for f in self.functions if f.needs_statement() and (not f.raises or f.raises == self.raising)]
        if not found or self.barrier is not None:
            return []
        function = self.rng.choice(found)
        refs, before, after, places = {}, [], [], []
        for parameter in function.parameters:
            if parameter.mode == "ref":
                choices = [p for p in self.places[self.frame_start() :] if p.ty == parameter.place.ty and p.writable
                           and not p.captured and p not in places and self.is_latest(p)]
                if not choices:
                    return []
                place, cell = self.rng.choice(choices), self.unique("c")
                places.append(place)
                refs[parameter] = (place, cell)
                before.append(f"{cell} = Cell({place.p})")
                after.append(f"    {place.store(f'{cell}.value')}")
        call = self.invoke(function, None, 0, refs)
        # The call may not also receive a closure over what it borrows.
        if "=>" in call.x and any(re.search(rf"(?<!ref )\b{p.x}\b", call.x) for p in places):
            return []
        if function.returns in SCALARS:
            result = self.declare(function.returns, call.x)
            x, p = f"const {result.x} = {call.x}", f"{result.p} = {call.p}"
        else:
            x, p = call.x, call.p
        return [Statement([x], [*before, "try:", f"    {p}", "finally:", *after], tuple(places))]

    def call_with_move(self, depth: int) -> list[Statement]:
        """Give locals away for good: no later statement knows their names."""
        found = [f for f in self.functions if self.callable_here(f) and f.returns and f.returns[0] != "tuple"
                 and any(p.mode == "move" and self.has_container(p.place.ty) for p in f.parameters)]
        if not found or self.barrier is not None:
            return []
        function = self.rng.choice(found)
        made, moved = [], {}
        for parameter in function.parameters:
            ty = parameter.place.ty
            if parameter.mode == "move" and self.has_container(ty):
                value, x, p = self.expr(ty, 1, True), self.unique("v"), self.unique("t")
                made.append(Statement([f"const {x}: {self.spell(ty)} = {value.x}"], [f"{p} = {value.p}"]))
                moved[parameter] = Expr(f"move {x}", p, PREFIX)
        call = self.invoke(function, None, 0, moved=moved)
        result = self.declare(function.returns, call.x)
        return [*made, Statement([f"const {result.x} = {call.x}"], [f"{result.p} = {call.p}"])]

    def frame_start(self) -> int:
        return next((i for i, p in enumerate(self.places) if p.function is self.function), len(self.places))

    def is_latest(self, place: Place) -> bool:
        return next(p for p in reversed(self.places) if p.x == place.x) is place

    def bind_closure(self, depth: int) -> list[Statement]:
        ty = ("fn", tuple(self.rng.choice(CALLBACK) for _ in range(self.rng.randrange(1, 3))), self.rng.choice(CALLBACK))
        arguments, body = self.arrow(ty[1], ty[2], 2)
        spelled = ", ".join(f"{a.x}: {a.ty}" for a in arguments)
        place = self.declare(ty, body.x)
        python = f"{place.p} = lambda {', '.join(a.p for a in arguments)}: {body.p}"
        used = set(re.findall(r"\w+", body.x))
        for held in self.places:
            held.captured = held.captured or (held.writable and held.x in used)
        if self.chance(0.5):
            return [Statement([f"const {place.x} = ({spelled}) => {body.x}"], [python])]
        return [Statement([f"const {place.x} = fn({spelled}) -> {ty[2]} {{ return {body.x} }}"], [python])]

    def counting_closure(self, depth: int) -> list[Statement]:
        """A closure that updates a captured local and returns its new value."""
        visible = {id(p) for p in self.visible()}
        counter = self.rng.choice([p for p in self.places if p.ty == "i64" and p.writable and not p.parameter
                                   and p.function is self.function and id(p) in visible] or [None])
        if not counter:
            return []
        counter.captured = True
        step = Place(self.unique("w"), self.unique("t"), "i64")
        place = self.declare(("fn", ("i64",), "i64"), counter.x)
        inner = Function(place.x, place.p)
        body = Block(inner)
        operator = self.rng.choice("+-*")
        name = ARITHMETIC[operator][0]
        body.statements = [
            Statement([f"{counter.x} {operator}= {step.x}"],
                      [counter.store(f'{name}("i64", {counter.p}, {step.p})')], (counter,)),
            Statement([f"return {counter.x}"], [f"return {counter.p}"]),
        ]
        return [Statement([f"const {place.x} = fn({step.x}: i64) -> i64 {{", body, "}"],
                          [f"def {place.p}({step.p}):", body])]

    def branch(self, depth: int) -> list[Statement]:
        condition = self.expr("bool", 2)
        then = self.block(self.rng.randrange(1, 4), depth - 1)
        x, p = [f"if ({condition.x}) {{", then], [f"if {condition.p}:", then]
        while self.chance(0.25):
            condition, other = self.expr("bool", 2), self.block(self.rng.randrange(1, 3), depth - 1)
            x += [f"}} else if ({condition.x}) {{", other]
            p += [f"elif {condition.p}:", other]
        if self.chance(0.5):
            other = self.block(self.rng.randrange(1, 4), depth - 1)
            x += ["} else {", other]
            p += ["else:", other]
        return [Statement(x + ["}"], p)]

    def loop(self, head_x: str, head_p: str, depth: int, bound: list[Place], lead: tuple[str, str] | None = None,
             ) -> Statement:
        """A loop around a random body. `lead` is a fixed first line of it."""
        label = self.unique("loop") if self.chance(0.25) else None
        self.loops.append(label)
        body = self.block(self.rng.randrange(1, 5), depth - 1, bound)
        self.loops.pop()
        x = [f"{label}: {head_x} {{" if label else f"{head_x} {{", *([f"    {lead[0]}"] if lead else []), body, "}"]
        first = ["    tick()"] + ([f"    {lead[1]}"] if lead else [])
        if not label:
            return Statement(x, [f"{head_p}:", *first, body])
        catch = ["except Leave as leave:", f'    if leave.args[0] != "{{}}{label}":', "        raise"]
        return Statement(x, [
            "try:", f"    {head_p}:", *("    " + line for line in first), "        try:", (3, body),
            *("        " + line.replace("{}", "continue ") for line in catch), *(line.replace("{}", "break ") for line in catch),
        ])

    def count_loop(self, depth: int) -> list[Statement]:
        step_form = self.chance(0.35)
        variable = Place(self.unique("ix"), self.unique("t"), "i64", function=self.function)
        if step_form:
            variable.counter, variable.repeated = True, bool(self.loops)
            start, count, step = self.rng.randrange(-3, 4), self.rng.randrange(0, 7), self.rng.choice((1, 1, 2, -1))
            end = start + count * (1 if step > 0 else -1)
            advance = {1: "++", -1: "--", 2: " += 2"}[step]
            head = f"for (var {variable.x} = {start}; {variable.x} {'<' if step > 0 else '>'} {end}; {variable.x}{advance})"
            return [self.loop(head, f"for {variable.p} in range({start}, {end}, {step})", depth, [variable])]
        closed = self.chance(0.4)
        if self.chance(0.1):
            end = self.rng.choice((2**63 - 1, -(2**63) + 2))
            low, high = Expr(str(end - 2), str(end - 2), PREFIX), Expr(str(end), str(end), PREFIX)
        else:
            low = self.literal_int(self.rng.randrange(-2, 4))
            high = self.literal_int(self.rng.randrange(0, 7))
            if self.chance(0.4):
                value = self.expr("i64", 1)
                high = Expr(f"{self.wrap(value, MULTIPLY)} % 6", f'rem("i64", {value.p}, 6)', MULTIPLY)
        head = f"for ({variable.x} in {self.wrap(low, SHIFT)}..{'=' if closed else ''}{self.wrap(high, SHIFT)})"
        return [self.loop(head, f"for {variable.p} in range({low.p}, {high.p}{' + 1' if closed else ''})", depth, [variable])]

    @staticmethod
    def literal_int(value: int) -> Expr:
        return Expr(str(value), str(value), ATOM if value >= 0 else PREFIX)

    def each_loop(self, depth: int) -> list[Statement]:
        ty = ("array", self.rng.choice(ELEMENTS) if self.chance(0.5) else "i64")
        source = only_read(self.expr(ty, 1))
        item = Place(self.unique("x"), self.unique("t"), ty[1], function=self.function)
        if self.chance(0.4):
            index = Place(self.unique("ix"), self.unique("t"), "i64", function=self.function)
            return [self.loop(f"for ({index.x}, {item.x} in {source.x})",
                              f"for {index.p}, {item.p} in enumerate({source.p})", depth, [index, item])]
        return [self.loop(f"for ({item.x} in {source.x})", f"for {item.p} in {source.p}", depth, [item])]

    def while_loop(self, depth: int) -> list[Statement]:
        counter = self.declare("i64")
        counter.counter = True
        limit = self.rng.randrange(1, 7)
        self.loops.append(None)  # the condition runs once per round
        extra = self.expr("bool", 1) if self.chance(0.4) else None
        self.loops.pop()
        x = f"while ({counter.x} < {limit}{f' && {self.wrap(extra, AND + 1)}' if extra else ''})"
        p = f"while {counter.p} < {limit}{f' and {extra.p}' if extra else ''}"
        start = Statement([f"var {counter.x} = 0"], [f"{counter.p} = 0"])
        return [start, self.loop(x, p, depth, [], (f"{counter.x} += 1", f"{counter.p} += 1"))]

    def leave_loop(self, depth: int) -> list[Statement]:
        word = self.rng.choice(("break", "continue"))
        labels = [label for label in self.loops if label]
        condition = self.expr("bool", 1)
        inner = Block()
        if labels and self.chance(0.7):
            label = self.rng.choice(labels)
            inner.statements = [Statement([f"{word} {label}"], [f'raise Leave("{word} {label}")'])]
        else:
            inner.statements = [Statement([word], [word])]
        return [Statement([f"if ({condition.x}) {{", inner, "}"], [f"if {condition.p}:", inner])]

    def match_statement(self, depth: int) -> list[Statement]:
        kind = self.match_kind()
        scrutinee = self.expr(kind, 2)

        def body(_) -> Block:
            # All arms must end in a statement without a value, even here.
            block = self.block(self.rng.randrange(1, 3), depth - 1, shared=True)
            if not block.statements or not block.statements[-1].x[0].startswith(UNVALUED):
                block.statements += [Statement(['print("arm")'], ['show("arm")'], fixed=True)]
            return block

        patterns, made, subject = self.arms(kind, None, body)
        x, p = [f"match ({scrutinee.x}) {{"], [f"{subject} = {scrutinee.p}"]
        for index, (pattern, (test, body)) in enumerate(zip(patterns, made)):
            last = index == len(made) - 1
            x += [f"    {pattern} => {{", (2, body), "    }" if last else "    },"]
            p += [f"{'if' if index == 0 else 'elif'} {'True' if last else test}:", body]
        return [Statement(x + ["}"], p)]

    def attempt(self, depth: int) -> list[Statement]:
        found = [f for f in self.functions if f.raises and not f.needs_statement() and f.returns in SCALARS]
        if not found or self.barrier is not None:
            return []
        function = self.rng.choice(found)
        outer, self.raising = self.raising, function.raises

        def shown() -> list[Statement]:
            value = self.invoke(function, None, 1)
            return [Statement([f"print({value.x})"], [f"show(text({function.returns!r}, {value.p}))"])]

        if self.chance(0.5):
            body = self.block(self.rng.randrange(0, 3), depth - 1, opening=shown())
        else:
            body = self.block(self.rng.randrange(0, 3), depth - 1, closing=shown)
        self.raising = outer
        error = Place(self.unique("e"), self.unique("t"), ("enum", function.raises), function=self.function)
        handler = self.block(self.rng.randrange(1, 3), depth - 1, [error])
        return [Statement([
            "try {", body, f"}} catch ({error.x}) {{", handler, "}",
        ], ["try:", body, "except Thrown as thrown:", f"    {error.p} = thrown.args[0]", handler])]

    def when_present(self, depth: int) -> list[Statement]:
        """A branch that narrows an immutable nullable binding."""
        found = [p for p in self.visible() if p.ty[0] == "opt" and not p.writable and p.x.isidentifier()]
        if not found:
            return []
        place = self.rng.choice(found)
        narrowed = Place(place.x, place.p, place.ty[1], function=place.function, narrowed=True)
        absent = self.block(1, depth - 1) if self.chance(0.4) else None
        present = self.block(self.rng.randrange(1, 4), depth - 1, [narrowed])
        x, p = [f"if ({place.x} != null) {{", present], [f"if {place.p} is not None:", present]
        if absent:
            x += ["} else {", absent]
            p += ["else:", absent]
        return [Statement(x + ["}"], p)]

    def cleanup(self, depth: int) -> list[Statement]:
        """Register a cleanup that runs when control leaves this block."""
        outer = self.loops, self.raising, self.in_cleanup, self.registered
        # Control cannot leave a cleanup, by a loop, an error or a return.
        self.loops, self.raising, self.in_cleanup = [], None, len(self.places)
        body = self.block(self.rng.randrange(1, 4), depth - 1)
        self.loops, self.raising, self.in_cleanup, _ = outer
        self.registered = True
        return [Statement(["defer {", body, "}"], [], cleanup=body)]

    def leave_function(self, depth: int) -> list[Statement]:
        """A return or a throw past the cleanups registered so far."""
        function = self.function
        if function.raises and (not function.returns or self.chance(0.5)):
            condition, inner = self.expr("bool", 1), Block()
            error = self.variant(("enum", function.raises), 1)
            inner.statements = [Statement([f"throw {error.x}"], [f"raise Thrown({error.p})"])]
            return [Statement([f"if ({condition.x}) {{", inner, "}"], [f"if {condition.p}:", inner])]
        return self.early_exit(function) if function.returns else []

    # --- declarations -------------------------------------------------------

    def declare_types(self) -> list[Statement]:
        made = []
        for _ in range(self.rng.randrange(0, 3)):
            nominal = Nominal(self.unique("E"))
            plain = self.chance(0.4)
            for _ in range(self.rng.randrange(1, 5)):
                names = [] if plain else [self.unique("q") for _ in range(self.rng.randrange(0, 3))]
                nominal.variants[self.unique("K")] = {n: self.scalar() for n in names}
            spelled = [name + (f" {{ {', '.join(f'{n}: {t}' for n, t in payload.items())} }}" if payload else "")
                       for name, payload in nominal.variants.items()]
            made.append(Statement([f"enum {nominal.name} {{ {', '.join(spelled)} }}"], []))
            self.enums.append(nominal)
        for _ in range(self.rng.randrange(0, 3)):
            nominal = Nominal(self.unique("S"))
            for _ in range(self.rng.randrange(1, 5)):
                ty = self.rng.choice(FIELDS) if self.chance(0.8) else ("array", "i64")
                if self.structs and self.chance(0.15):
                    ty = ("struct", self.rng.choice(self.structs).name)
                nominal.fields[self.unique("fd")] = ty
            x = [f"struct {nominal.name} {{", *(f"    {n}: {self.spell(t)}" for n, t in nominal.fields.items()), "}"]
            made.append(Statement(x, [f'{nominal.name} = record("{nominal.name}", "{" ".join(nominal.fields)}")']))
            self.structs.append(nominal)
        return made

    def declare_class(self) -> Statement:
        nominal = Nominal(self.unique("C"))
        x, p = [f"class {nominal.name} {{"], [f"class {nominal.name}:", "    def __init__(self):"]
        for _ in range(self.rng.randrange(1, 4)):
            ty = self.rng.choice(FIELDS) if self.chance(0.8) else ("array", "i64")
            name, value = self.unique("fd"), self.leaf(ty, True)
            nominal.fields[name] = ty
            x.append(f"    {name}: {self.spell(ty)} = {value.x}")
            p.append(f"        self.{name} = {value.p}")
        self.classes.append(nominal)
        for _ in range(self.rng.randrange(1, 3)):
            method = Function(self.unique("m"), self.unique("t"), self.rng.choice(FIELDS), receiver=nominal.name)
            before, frame, self.function = len(self.places), self.frame, method
            parameter = Parameter(self.declare("i64", parameter=True))
            method.parameters.append(parameter)
            self.places.append(Place("this", "self", ("class", nominal.name), function=method))
            self.frame = before
            body = self.body(method, self.rng.randrange(1, 3), 1)
            del self.places[before:]
            self.frame, self.function = frame, None
            x += [f"    {method.x}({parameter.place.x}: i64) -> {method.returns} {{", (2, body), "    }"]
            p += [f"    def {method.p}(self, {parameter.place.p}):", (2, body)]
            nominal.methods.append(method)
        return Statement(x + ["}"], p)

    def body(self, function: Function, size: int, depth: int, opening: list[Statement] = ()) -> Block:
        before, frame, raising = len(self.places), self.frame, self.raising
        self.raising, self.registered = function.raises, False
        block = Block(function)
        block.statements += opening
        for _ in range(size):
            block.statements += self.statement(depth)
            if function.returns and self.chance(0.12):
                block.statements += self.early_exit(function)
        if self.chance(0.3):
            block.statements += self.dump(self.places[before:])
        if function.returns:
            block.statements.append(self.give_back(function))
        del self.places[before:]
        self.frame, self.raising = frame, raising
        return block

    def give_back(self, function: Function) -> Statement:
        ty = function.returns
        if ty[0] == "tuple":
            values = [self.expr(t, 2, True) for t in ty[1:]]
            return Statement([f"return ({', '.join(v.x for v in values)})"],
                             [f"return ({', '.join(v.p for v in values)})"], fixed=True)
        value = self.expr(ty, 3, True)
        return Statement([f"return {value.x}"], [f"return {value.p}"], fixed=True)

    def early_exit(self, function: Function) -> list[Statement]:
        condition, inner = self.expr("bool", 1), Block()
        inner.statements = [self.give_back(function)]
        return [Statement([f"if ({condition.x}) {{", inner, "}"], [f"if {condition.p}:", inner])]

    def declare_function(self) -> Statement:
        """A function that may call every earlier one, or itself on less fuel."""
        function = Function(self.unique("fn"), self.unique("t"), self.value_type())
        if self.chance(0.12):
            function.returns = ("tuple", self.rng.choice(TUPLED), self.rng.choice(TUPLED))
        self.function = function
        before, frame = len(self.places), self.frame
        self.frame = before
        recursive = self.chance(0.2)
        if recursive:
            function.parameters.append(Parameter(self.declare("i64", parameter=True), "fuel"))
        for _ in range(self.rng.randrange(0, 4)):
            if self.chance(0.12):
                ty = ("fn", (self.rng.choice(CALLBACK),), self.rng.choice(CALLBACK))
                function.parameters.append(Parameter(self.declare(ty, parameter=True), "callback"))
            elif not recursive and self.chance(0.15):
                ty = self.rng.choice(REFERENCED) if self.chance(0.4) else ("array", self.rng.choice(ELEMENTS))
                function.parameters.append(Parameter(self.declare(ty, writable=True, parameter=True), "ref"))
            elif self.chance(0.3):
                # One common type, so that callers often have a value of it already.
                ty = ("array", "i64") if self.chance(0.6) else self.value_type()
                function.parameters.append(Parameter(self.declare(ty, writable=True), "move"))
            else:
                function.parameters.append(Parameter(self.declare(self.value_type(), parameter=True)))
        if function.needs_statement() and function.returns not in SCALARS:
            function.returns = None
        last = function.parameters[-1] if function.parameters else None
        if last and last.mode == "read" and last.place.ty in SCALARS and self.chance(0.25):
            places, self.places = self.places, []
            last.default = self.literal(last.place.ty, True)
            self.places = places
        # A call that may fail cannot hand over or return these values yet.
        texts = [("enum", n.name) for n in self.enums if any("string" in v.values() for v in n.variants.values())]
        single = function.returns is None or function.returns[0] not in ("tuple", "enum")
        if self.enums and single and self.chance(0.25) and not any(
                p.place.ty[0] in ("fn", "opt") or p.place.ty in texts for p in function.parameters):
            function.raises = self.rng.choice(self.enums).name
        opening = []
        if recursive:
            self.raising, fuel = None, function.parameters[0].place
            inner = Block()
            inner.statements = [self.give_back(function)] if function.returns else []
            opening.append(Statement([f"if ({fuel.x} <= 0) {{", inner, "}"], [f"if {fuel.p} <= 0:", inner]))
        if function.raises:
            self.raising = None
            condition, inner = self.expr("bool", 2), Block()
            error = self.variant(("enum", function.raises), 1)
            inner.statements = [Statement([f"throw {error.x}"], [f"raise Thrown({error.p})"])]
            opening.append(Statement([f"if ({condition.x}) {{", inner, "}"], [f"if {condition.p}:", inner]))
        if recursive:
            opening += self.recurse(function)
        # Parameters and body share one scope for the purpose of redeclaration.
        body = self.body(function, self.rng.randrange(1, 6), 2, opening)
        references = [p for p in function.parameters if p.mode == "ref"]
        del self.places[before:]
        self.frame, self.function, self.raising = frame, None, None
        self.functions.append(function)
        spelled, received = [], []
        for parameter in function.parameters:
            place = parameter.place
            note = f"{parameter.mode + ' ' if parameter.mode in ('ref', 'move') else ''}{self.spell(place.ty)}"
            default = parameter.default
            spelled.append(f"{place.x}: {note}" + (f" = {default.x}" if default else ""))
            received.append(place.p + (f"={default.p}" if default else ""))
        ending = f" throws({function.raises})" if function.raises else ""
        if function.returns:
            shape = function.returns
            ending += f" -> {'(' + ', '.join(shape[1:]) + ')' if shape[0] == 'tuple' else self.spell(shape)}"
        x = [f"fn {function.x}({', '.join(spelled)}){ending} {{", body, "}"]
        if not references:
            return Statement(x, [f"def {function.p}({', '.join(received)}):", body])
        # Exclusive access makes copy-in, copy-out indistinguishable from a loan.
        lines = [f"def {function.p}({', '.join(received)}):"]
        for parameter in references:
            lines += [f"    {parameter.place.p}_cell = {parameter.place.p}",
                      f"    {parameter.place.p} = {parameter.place.p}_cell.value"]
        back = [f"        {p.place.p}_cell.value = {p.place.p}" for p in references]
        return Statement(x, [*lines, "    try:", (2, body), "    finally:", *back])

    def recurse(self, function: Function) -> list[Statement]:
        """Bind the result of one smaller call so that the rest can use it."""
        if function.returns not in SCALARS:
            return []
        self.raising = function.raises
        values = [self.handed(p.place.ty, 1) if p.mode == "move" else self.expr(p.place.ty, 1, True)
                  for p in function.parameters[1:]]
        fuel = function.parameters[0].place
        x = ", ".join([f"{fuel.x} - 1", *(v.x for v in values)])
        p = ", ".join([f"{fuel.p} - 1", *(v.p for v in values)])
        place = self.declare(function.returns, x)
        return [Statement([f"const {place.x} = {function.x}({x})"], [f"{place.p} = {function.p}({p})"])]

    def program(self) -> Program:
        heading = self.declare_types()
        values = []
        for _ in range(self.rng.randrange(1, 5)):
            ty = self.scalar() if self.chance(0.75) else ("array", self.rng.choice(ELEMENTS))
            value, writable = self.expr(ty, 1, True), self.chance(0.7)
            place = self.declare(ty, value.x, writable)
            values.append(Statement([f"{'var' if writable else 'const'} {place.x}: {self.spell(ty)} = {value.x}"],
                                    [f"{place.p} = {value.p}"]))
        functions = []
        if self.chance(0.4):
            functions.append(self.declare_class())
            if self.chance(0.5):
                name = self.classes[0].name
                place = self.declare(("class", name))
                values.append(Statement([f"const {place.x} = {name}()"], [f"{place.p} = {name}()"]))
        for _ in range(self.rng.randrange(1, 6)):
            functions.append(self.declare_function())
        main = Function("main", "main")
        self.function = main
        module = list(self.places)
        before = len(self.places)
        self.frame = before
        statements = []
        for _ in range(self.rng.randrange(4, 14)):
            statements += self.statement(3)
        statements += self.dump(self.places[before:])
        body = Block(main)
        body.statements = statements
        functions.append(Statement(["fn main() {", body, "}"], ["def main():", body]))
        self.places, self.function = module, None
        entry = [Statement(["main()"], ["main()"]), *self.dump(module)]
        printed = list(functions)
        self.rng.shuffle(printed)
        heading += [statement for _, statement in self.generics.values()]
        return Program(heading, functions, values, entry, printed, self.types, self.bare)


def generate(seed: str) -> Program:
    """The program of one seed. Equal seeds give equal programs."""
    return Generator(seed).program()
