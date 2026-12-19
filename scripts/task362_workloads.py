"""Task362 §6.6–7 inputs shared by both clean Release builds."""
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import tomllib

import perf_family_benchmark as families


def write(path: Path, text: str) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(text.encode("utf-8"))
    return path


def corpus(root: Path, inputs: Path):
    """Use a single physical input path, including imports and expanded templates."""
    for folder in ("demos", "bench"):
        for source in sorted((root / folder).rglob("*.xr")):
            key = source.relative_to(root)
            if not key.is_relative_to(families.FAMILIES):
                yield folder, key.as_posix(), source
    declared = families.load(root)["families"]
    # Task345 §3.1 adds this sixth family outside the five-family manifest.
    if "pipe" not in declared:
        directory = root / families.FAMILIES / "pipe"
        members = sorted(path.stem for path in directory.glob("*.xr"))
        if not members:
            raise ValueError("Missing the Task345 pipe family")
        declared["pipe"] = {"members": members, "scales": {"native": {"@N@": "200000"}}}
    for name, family in declared.items():
        for member in family["members"]:
            key = families.FAMILIES / name / (member + ".xr")
            text = families.expand((root / key).read_text(encoding="utf-8"), family["scales"]["native"])
            if families.PLACEHOLDER.search(text):
                raise ValueError(f"Unexpanded family input {key}")
            yield "families", key.as_posix(), write(inputs / key, text)
    contracts = tomllib.loads((root / "tests/benchmarks/stdlib/manifest.toml").read_text(encoding="utf-8"))
    for test in contracts["benchmark"]:
        yield "contract", test["id"], root / test["source"]
    boundary = tomllib.loads((root / "stdlib/stdlib_boundary.toml").read_text(encoding="utf-8"))
    for module in boundary["module"]:
        if module["public"]:
            name = module["name"]
            yield "import", name, write(inputs / "imports" / (name + ".xr"), f"import {name}\n")


DOUBLINGS = (1, 2, 4, 8, 16, 32)
# The next two doublings (64, 128) both exhaust XIR's namespace
# discovery budget in the original and the shared-cleanup compilers.
# Keep all original data and check three additional admitted depths.
DEPTHS = DOUBLINGS + (40, 48, 56)
POINTS = (1, 4, 16)


def grid(depth: int, points: int, throwing: bool) -> str:
    """Keep one more dynamic String live across each deeper set of divisions."""
    effect = " throws(Failure)" if throwing else ""
    lines = ["enum Failure { Zero }", f"fn divisor(n:i64){effect} -> i64 {{"]
    if throwing:
        lines.append("if (n == 0) { throw Failure.Zero }")
    lines += ["return n", "}", f"fn grid(n:i64){effect} -> i64 {{", "var acc = 0"]
    for level in range(depth):
        lines += [f"if(n > {level}) {{", f'const owner{level} = "layer{level}=$' + '{n}"']
        for point in range(points):
            lines.append(f"acc += 1000 / divisor(n - {level * points + point + 1})")
    for level in reversed(range(depth)):
        lines += [f"acc += len(owner{level})", "}"]
    lines += ["return acc", "}"]
    lines.append("print(try! grid(257))" if throwing else "print(grid(257))")
    return "\n".join(lines) + "\n"


@dataclass(frozen=True)
class Scale:
    source: str
    units: int
    output: bytes
    error: bytes = b""
    exit: int = 0


def fib(n: int, divide: bool) -> Scale:
    previous, value, calls, next_calls = 0, 1, 1, 1
    for i in range(2, n + 1):
        previous, value = value, previous + value + (100 // i if divide else 0)
        calls, next_calls = next_calls, 1 + calls + next_calls
    term = " + 100 / n" if divide else ""
    return Scale(f"""fn fib(n:i64)->i64 {{
    if (n < 2) {{ return n }}
    return fib(n - 1) + fib(n - 2){term}
}}
print(fib({n}))
""", next_calls, f"{value}\n".encode())


def touch(n: int) -> Scale:
    guards = "".join(f"    if(i == -{k}) {{ return a }}\n" for k in range(1, 10))
    return Scale(f"""fn touch(a:Array<i64>, i:i64)->Array<i64> {{
{guards}    var b = a
    b[0] = i
    return b
}}
fn run(n:i64)->i64 {{
    var a = Array<i64>(1, 0)
    var i = 0
    while(i < n) {{ a = touch(a, i)
        i += 1 }}
    return a[0]
}}
print(run({n}))
""", n, f"{n-1}\n".encode())


def ping(root: Path, n: int) -> Scale:
    template = (root / "bench/native/coro/ping_pong.xr").read_text(encoding="utf-8")
    marker = "print(pingPong(1000000))"
    if template.count(marker) != 1:
        raise ValueError("Review the ping-pong input before measuring a changed workload")
    return Scale(template.replace(marker, f"print(pingPong({n}))"), n, f"{n*(n+1)//2}\n".encode())


def throwing_fib(n: int) -> Scale:
    plain = fib(n, False)
    return Scale(f"""enum Failure {{ Negative }}
fn fib(n:i64) throws(Failure) -> i64 {{
    if (n < 0) {{ throw Failure.Negative }}
    if (n < 2) {{ return n }}
    return fib(n - 1) + fib(n - 2)
}}
print(try! fib({n}))
""", plain.units, plain.output)


def costs(root: Path) -> dict[str, tuple[Scale, ...]]:
    return {
        "fib": (fib(30, False), fib(36, False)),
        "fibd": (fib(30, True), fib(36, True)),
        "touch": (touch(2_000_000), touch(20_000_000)),
        "ping": (ping(root, 100_000), ping(root, 1_000_000)),
        "panic-process": (Scale("fn bad(n:i64)->i64 { return 100/n }\nprint(bad(0))\n",
                                1, b"", b"[Uncaught Panic] E0420: division by zero\n", 1),),
        "throws": (throwing_fib(30), throwing_fib(36)),
    }
