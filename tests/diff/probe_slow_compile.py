"""Reduces the random program that MSVC needs more than a minute for."""

from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import subprocess
import sys
import tempfile
import time

REPO = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(REPO / "scripts"), str(REPO / "tests" / "diff")]

from random_program_gen import Cut, generate  # noqa: E402
from xray_process import run_child  # noqa: E402

LIMIT, BUDGET, JOBS = 12.0, 22 * 60.0, 6
FLAGS = ["/nologo", "/std:c11", "/utf-8", "/W4", "/WX", "/fp:precise", "/experimental:c11atomics", "/c",
         f"/I{REPO / 'include'}", f"/I{REPO / 'build' / 'include'}"]
WAYS = (["/O2"], ["/O1"], ["/Od"], ["/O2", "/Ob0"], ["/O2", "/d2SSAOptimizer-"], ["/O2", "/Oy-", "/Oi-"])

xray, work = Path(sys.argv[1]).resolve(), Path(tempfile.mkdtemp(prefix="xray-slow-"))
serial = iter(range(10**9))
begun = time.monotonic()


def say(text: str) -> None:
    print(f"[{time.monotonic() - begun:7.1f}] {text}".encode("ascii", "backslashreplace").decode("ascii"), flush=True)


def execute(command: list, limit: float) -> tuple[int | None, float, str]:
    """The exit status, or None past the limit, with the time and the output."""
    log, start = work / f"{next(serial)}.log", time.monotonic()
    with log.open("wb") as sink:
        try:
            status = run_child([str(c) for c in command], timeout=limit, stdin=subprocess.DEVNULL, stdout=sink,
                               stderr=subprocess.STDOUT, cwd=work)
        except subprocess.TimeoutExpired:
            status = None
    return status, time.monotonic() - start, log.read_text(encoding="utf-8", errors="replace")


def c_file(text: str) -> Path | None:
    source = work / f"p{next(serial)}.xr"
    source.write_text(text, encoding="utf-8")
    output = source.with_suffix(".c")
    status, _, log = execute([xray, "build", "--c-only", source, "-o", output], 60)
    return output if status == 0 else None


def compile_c(source: Path, way: list[str], limit: float, *more: str) -> tuple[int | None, float, str]:
    return execute(["cl", *FLAGS, *way, *more, source, f"/Fo{source.with_suffix('')}-{next(serial)}.obj"], limit)


def slow(text: str) -> bool:
    source = c_file(text)
    return bool(source) and compile_c(source, ["/O2"], LIMIT)[0] is None


def ways(text: str, limit: float) -> None:
    source = c_file(text)
    say(f"C of {source.stat().st_size} bytes")
    with ThreadPoolExecutor(JOBS) as pool:
        for way, (status, spent, log) in zip(WAYS, pool.map(
                lambda way: compile_c(source, way, limit, "/Bt+", "/d2cgsummary"), WAYS)):
            say(f"{' '.join(way)}: exit {status} after {spent:.1f} s")
            for line in log.splitlines()[-12:]:
                say("    " + line[:200])


program, best = generate("1:230:0"), Cut()
ways(program.xray(best), 240)
if not slow(program.xray(best)):
    say("the whole program is not slow here")
    sys.exit(1)


def first(cuts: list[Cut]) -> Cut | None:
    for start in range(0, len(cuts), JOBS):
        if time.monotonic() - begun > BUDGET:
            return None
        part = cuts[start : start + JOBS]
        with ThreadPoolExecutor(JOBS) as pool:
            for cut, found in zip(part, pool.map(lambda cut: slow(program.xray(cut)), part)):
                if found:
                    return cut
    return None


statements = [id(s) for s in program.statements()]
size = max(len(statements) // 2, 1)
while time.monotonic() - begun < BUDGET:
    kept = [s for s in statements if s not in best.dropped]
    found = first([Cut(best.dropped | set(kept[i : i + size]), best.swaps) for i in range(0, len(kept), size)])
    if found:
        best = found
        say(f"{len(program.xray(best).splitlines())} lines left")
    elif size == 1:
        break
    else:
        size = max(size // 2, 1)
while time.monotonic() - begun < BUDGET:
    cuts = [Cut(best.dropped, {**best.swaps, number: replacement})
            for number, replacements in program.simpler(best).items() for replacement in replacements]
    found = first(cuts)
    if not found:
        break
    best = found
    say(f"{len(program.xray(best))} characters left")
say("the program:")
print(program.xray(best).encode("ascii", "backslashreplace").decode("ascii"), flush=True)
ways(program.xray(best), 200)
