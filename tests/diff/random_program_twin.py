"""Reference semantics for the Python twin of a generated Xray program.

Every generated program is written twice: once in Xray and once in Python on
top of this module. The module restates the language rules for integers,
floats, value containers and printing from the language specification, never
from what the compiler or a runtime happens to do. The VM and the native
backend share one front end, so this is the only party in the comparison that
does not inherit a front-end mistake.

Value types are immutable here (tuple, frozen record, dict that is copied on
write). Logical copies, loop snapshots and receiver snapshots therefore need no
bookkeeping: rebinding a name can never change another holder.
"""

from __future__ import annotations

from collections import namedtuple as record
from fractions import Fraction
import math
import struct as _struct
import sys


INT_BITS = {"i8": 8, "i16": 16, "i32": 32, "i64": 64, "u8": 8, "u16": 16, "u32": 32, "u64": 64}
F32_MAX = (2 - 2**-23) * 2.0**127

EXIT_OK = 0
EXIT_PANIC = 3
EXIT_TOO_BIG = 4
EXIT_ERROR = 5  # a mistake of the twin itself

# The specification is silent here: this is the limit both runtimes print.
MAX_SHOWN = 32  # elements an array displays before it counts the rest

MAX_STEPS = 60_000
MAX_LINES = 3_000
MAX_LENGTH = 2_000


class Panic(Exception):
    """A language panic, identified by its public error code.

    It ends the program where it happens: no cleanup or handler runs after it.
    """

    def __init__(self, code: str):
        super().__init__(code)
        finish(EXIT_PANIC, code)


class TooBig(Exception):
    """The program outgrew its budget; the generator draws another one.

    It ends the program where it happens, too: a panic in a cleanup would hide it.
    """

    def __init__(self, reason: str):
        super().__init__(reason)
        finish(EXIT_TOO_BIG, reason)


class Thrown(Exception):
    """A business error in flight; args[0] is the error value."""


class Leave(Exception):
    """A labelled break or continue; args[0] names the target loop."""


_lines: list[str] = []
_steps = 0
_ended: tuple[int, str, bytes] | None = None


def tick() -> None:
    global _steps
    _steps += 1
    if _steps > MAX_STEPS or _ended:
        raise TooBig("steps")


# --- integers ---------------------------------------------------------------


def int_range(ty: str) -> tuple[int, int]:
    bits = INT_BITS[ty]
    return (-(1 << (bits - 1)), (1 << (bits - 1)) - 1) if ty[0] == "i" else (0, (1 << bits) - 1)


def wrap(ty: str, value: int) -> int:
    bits = INT_BITS[ty]
    value &= (1 << bits) - 1
    return value - (1 << bits) if ty[0] == "i" and value >> (bits - 1) else value


# --- floats -----------------------------------------------------------------


def f32(value: float) -> float:
    """Round a binary64 value to binary32, nearest with ties to even."""
    try:
        return _struct.unpack("<f", _struct.pack("<f", value))[0]
    except OverflowError:
        return math.copysign(math.inf, value)


def exact_f32(value: Fraction) -> float:
    """Round an exact rational to binary32 once, without a binary64 detour."""
    if value == 0:
        return 0.0
    sign, size = (-1.0, -value) if value < 0 else (1.0, value)
    exponent = size.numerator.bit_length() - size.denominator.bit_length()
    if Fraction(2) ** exponent > size:
        exponent -= 1
    unit = Fraction(2) ** max(exponent - 23, -149)
    rounded = round(size / unit) * unit  # round() on Fraction is half-even
    return sign * (math.inf if rounded > Fraction(F32_MAX) else float(rounded))


def add(ty: str, a, b):
    return a + b if ty == "f64" else f32(a + b) if ty == "f32" else wrap(ty, a + b)


def sub(ty: str, a, b):
    return a - b if ty == "f64" else f32(a - b) if ty == "f32" else wrap(ty, a - b)


def mul(ty: str, a, b):
    return a * b if ty == "f64" else f32(a * b) if ty == "f32" else wrap(ty, a * b)


def div(ty: str, a, b):
    if ty in INT_BITS:
        if b == 0:
            raise Panic("E0420")
        size = abs(a) // abs(b)
        return wrap(ty, size if (a < 0) == (b < 0) else -size)
    if b != 0 or b != b:
        result = a / b
    elif a == 0 or a != a:
        result = math.nan
    else:
        result = math.copysign(math.inf, a) * math.copysign(1.0, b)
    return result if ty == "f64" else f32(result)


def rem(ty: str, a: int, b: int) -> int:
    if b == 0:
        raise Panic("E0421")
    size = abs(a) % abs(b)
    return -size if a < 0 else size


def shl(ty: str, a: int, count: int) -> int:
    return wrap(ty, a << (count & 63))


def shr(ty: str, a: int, count: int) -> int:
    return a >> (count & 63)


def neg(ty: str, a):
    return -a if ty in ("f32", "f64") else wrap(ty, -a)


def inv(ty: str, a: int) -> int:
    return wrap(ty, ~a)


def conv(source: str, target: str, value):
    if source in INT_BITS:
        if target in INT_BITS:
            return wrap(target, value)
        return float(value) if target == "f64" else exact_f32(Fraction(value))
    if target == "f64":
        return value
    if target == "f32":
        return f32(value)
    if value != value or math.isinf(value):
        raise Panic("E0422")
    whole = math.trunc(value)
    low, high = int_range(target)
    if not low <= whole <= high:
        raise Panic("E0422")
    return whole


def checked(value: int) -> int | None:
    low, high = int_range("i64")
    return value if low <= value <= high else None


def saturate(value: int) -> int:
    low, high = int_range("i64")
    return min(max(value, low), high)


# --- text -------------------------------------------------------------------


def _shortest_f32(value: float) -> tuple[str, int]:
    """Shortest decimal that reads back as `value`, nearest, ties to even."""
    exact = Fraction(value)
    exponent = math.floor(math.log10(value))
    while Fraction(10) ** (exponent + 1) <= exact:
        exponent += 1
    while Fraction(10) ** exponent > exact:
        exponent -= 1
    for count in range(1, 10):
        unit = Fraction(10) ** (exponent - count + 1)
        below = exact // unit
        fits = [n for n in (below, below + 1) if n > 0 and exact_f32(n * unit) == value]
        if fits:
            best = min(fits, key=lambda n: (abs(n * unit - exact), n % 2))
            digits = str(best)
            return digits.rstrip("0") or "0", exponent + len(digits) - count
    raise AssertionError(f"no binary32 spelling for {value!r}")


def _shortest_f64(value: float) -> tuple[str, int]:
    mantissa, _, power = repr(value).partition("e")
    whole, _, fraction = mantissa.partition(".")
    digits = (whole + fraction).lstrip("0")
    exponent = int(power or 0) + len(whole) - 1
    if whole == "0":
        exponent = int(power or 0) - 1 - (len(fraction) - len(fraction.lstrip("0")))
    return digits.rstrip("0") or "0", exponent


def float_text(value: float, narrow: bool) -> str:
    if value != value:
        return "nan"
    sign = "-" if math.copysign(1.0, value) < 0 else ""
    value = abs(value)
    if value == math.inf:
        return sign + "inf"
    if value == 0:
        return sign + "0.0"
    digits, exponent = _shortest_f32(value) if narrow else _shortest_f64(value)
    if not -4 <= exponent < 16:
        point = "." + digits[1:] if len(digits) > 1 else ""
        return f"{sign}{digits[0]}{point}e{'+' if exponent >= 0 else '-'}{abs(exponent)}"
    if exponent < 0:
        return sign + "0." + "0" * (-exponent - 1) + digits
    whole = digits[: exponent + 1].ljust(exponent + 1, "0")
    return f"{sign}{whole}.{digits[exponent + 1:] or '0'}"


def text(ty, value) -> str:
    """Text of a value of static type `ty`, as print and string() give it."""
    if isinstance(ty, tuple):
        if ty[0] == "opt":
            return "null" if value is None else text(ty[1], value)
        if ty[0] == "map":
            return "{" + ", ".join(f'"{k}": {v}' for k, v in value.items()) + "}"
        shown = [f'"{v}"' if ty[1] == "string" else text(ty[1], v) for v in value[:MAX_SHOWN]]
        rest = [f"...({len(value) - MAX_SHOWN} more)"] if len(value) > MAX_SHOWN else []
        return "[" + ", ".join(shown + rest) + "]"
    if ty == "bool":
        return "true" if value else "false"
    if ty in ("f32", "f64"):
        return float_text(value, ty == "f32")
    return str(value)


def bounded(value):
    """Reject runaway strings and arrays before they cost real memory."""
    if len(value) > MAX_LENGTH:
        raise TooBig("length")
    return value


def show(*parts: str) -> None:
    _lines.append(" ".join(parts))
    if len(_lines) > MAX_LINES:
        raise TooBig("lines")


# --- containers and nullable values -----------------------------------------


def at(values: tuple, index: int):
    if not 0 <= index < len(values):
        raise Panic("E0430")
    return values[index]


def put(values: tuple, index: int, value) -> tuple:
    if not 0 <= index < len(values):
        raise Panic("E0430")
    return values[:index] + (value,) + values[index + 1 :]


def pop(values: tuple):
    return (values[-1], values[:-1]) if values else (None, values)


def cut(value: str, start: int, end: int) -> str:
    if not 0 <= start <= end <= len(value):
        raise Panic("E0433")
    return value[start:end]


def fold(values: tuple, step, initial):
    for value in values:
        initial = step(initial, value)
    return initial


def contains(values, value) -> bool:
    return value in values


def position(values: tuple, value) -> int:
    return values.index(value) if value in values else -1


def unwrap(value):
    if value is None:
        raise Panic("E0413")
    return value


class Cell:
    """The place behind a `ref` argument: copied in, written back on exit."""

    def __init__(self, value):
        self.value = value


def run(program) -> None:
    program()
    finish(EXIT_OK)


def finish(status: int, reason: str = "") -> None:
    """Keep how the program ended. What a cleanup does after that no longer counts."""
    global _ended
    if _ended is None:
        _ended = status, reason, "".join(line + "\n" for line in _lines).encode("utf-8")


def evaluate(source: str) -> tuple[int, str, bytes]:
    """Run a twin and return its status, the reason of a panic and its output."""
    global _ended, _steps
    _ended, _steps = None, 0
    _lines.clear()
    limit = sys.getrecursionlimit()
    sys.setrecursionlimit(20_000)
    try:
        exec(compile(source, "twin", "exec"), {"__name__": "twin"})
    except (Panic, TooBig):
        pass
    except Exception as error:
        if _ended is None:
            return EXIT_ERROR, f"{type(error).__name__}: {error}", b""
    finally:
        sys.setrecursionlimit(limit)
    return _ended
