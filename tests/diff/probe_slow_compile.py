"""Reduces the random program that MSVC needs more than a minute for."""

from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

REPO = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(REPO / "scripts"), str(REPO / "tests" / "diff")]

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


PROGRAM = """fn main() {
    var v75: i64? = 9223372036854775806
    var v120 = 0
    while (v120 < 4 && ((false))) {
        v120 += 1
        for (x125 in ([(268435456 as u32), (3 as u32), (2 as u32)])) {
            print((true ? true : (true)))
        }
    }
    print("v75", v75)
}
main()
"""
SHAPES = {
    "scalar kept": PROGRAM.replace("i64? =", "i64 ="),
    "nothing kept": PROGRAM.replace("    var v75: i64? = 9223372036854775806\n", "").replace('    print("v75", v75)\n', ""),
    "inner while": PROGRAM.replace("for (x125 in ([(268435456 as u32), (3 as u32), (2 as u32)])) {", "var k = 0\n        while (k < 3) {\n            k += 1"),
    "inner range": PROGRAM.replace("([(268435456 as u32), (3 as u32), (2 as u32)])", "0..3"),
    "no inner loop": PROGRAM.replace("        for (x125 in ([(268435456 as u32), (3 as u32), (2 as u32)])) {\n", "        if (v120 > 1) {\n"),
    "false first": PROGRAM.replace("v120 < 4 && ((false))", "false && v120 < 4"),
    "false only": PROGRAM.replace("v120 < 4 && ((false))", "false"),
    "or false": PROGRAM.replace("v120 < 4 && ((false))", "v120 < 4 && (v120 < 0 && false)"),
    "plain print": PROGRAM.replace("(true ? true : (true))", "true"),
    "print element": PROGRAM.replace("(true ? true : (true))", "x125"),
    "false by arithmetic": PROGRAM.replace("((false))", "1 > 2"),
}


def c_slow(lines: list[str]) -> bool:
    source = work / f"r{next(serial)}.c"
    source.write_text("\n".join(lines) + "\n", encoding="utf-8")
    quick = [flag for flag in FLAGS if flag not in ("/W4", "/WX")] + ["/w"]
    if execute(["cl", *quick, "/Od", source, f"/Fo{source.with_suffix('')}-d.obj"], LIMIT)[0] != 0:
        return False
    return execute(["cl", *quick, "/O2", source, f"/Fo{source.with_suffix('')}-o.obj"], LIMIT)[0] is None


def variants(text: str) -> dict[str, str]:
    def sub(pattern: str, to: str, base: str = text) -> str:
        return re.sub(pattern, to, base, flags=re.M)
    phi = sub(r"^    v5 = |^        v5 = ", "        v5 = 0 != ")
    return {
        "as generated": text,
        "no address taken": sub(r"^    \(void\)&v\d+;\n", ""),
        "wrap without mask": sub(r" & UINT64_C\(18446744073709551615\)", ""),
        "scalar for the pair": sub(r"XrlValue_7 v", "int64_t v").replace("v19 = (XrlValue_7){0};", "").replace("v19.payload = v18;", "v19 = v18;").replace("v19.tag = 1;", ""),
        "known test is a jump": text.replace("        v5 = v46;\n        goto bb4;\n    }\nbb4: ;", "        v5 = v46;\n        goto bb8a;\n    }\nbb8a: ; v13 = v4; goto bb8;\nbb4: ;"),
        "test read again": sub(r"^    v23 = 0;", "    { static volatile _Bool no; v23 = no; }"),
        "phi compared": phi,
        "no inner test copy": text.replace("    v37 = 1;\n    if (v37) {\n    {\n        goto bb11;\n    }\n    } else {\n    {\n        goto bb12;\n    }\n    }\n", "    goto bb11;\n"),
        "outer test at the top": text.replace("    v21 = (int64_t)UINT64_C(4);\n    v22 = v2 < v21;\n    if (v22) {\n    {\n        XrlValue_7 v45 = v1;\n        v3 = v45;\n        goto bb3;\n    }\n    } else {\n    {\n        XrlValue_7 v45 = v1;\n        _Bool v46 = v22;\n        v4 = v45;\n        v5 = v46;\n        goto bb4;\n    }\n    }\nbb8: ;", "    goto bb2;\nbb8: ;"),
        "inner test at the top": text.replace("        v7 = v45;\n        v8 = v46;\n    }\n    if (v8 < v33) {\n    {\n        goto bb9;\n    }\n    } else {\n    {\n        goto bb10;\n    }\n    }\nbb10: ;", "        v7 = v45;\n        v8 = v46;\n        goto bb6;\n    }\nbb10: ;"),
    }


def seconds(task: tuple[str, Path | None]) -> str:
    name, source = task
    if source is None:
        return f"{name}: no C"
    status, spent, _ = compile_c(source, ["/O2"], 30)
    return f"{name}: exit {status} after {spent:.1f} s"


def main() -> None:
    base = c_file(PROGRAM)
    text = base.read_text(encoding="utf-8")
    tasks = [(f"shape {name}", c_file(shape)) for name, shape in SHAPES.items()]
    for name, changed in variants(text).items():
        source = work / f"v{next(serial)}.c"
        source.write_text(changed, encoding="utf-8")
        tasks.append((f"C {name}{'' if changed != text else ' (the same text)'}", source))
    with ThreadPoolExecutor(JOBS) as pool:
        for line in pool.map(seconds, tasks):
            say(line)
        lines, size = text.splitlines(), 32
        while size and time.monotonic() - begun < BUDGET:
            at, before = 0, len(lines)
            while at < len(lines) and time.monotonic() - begun < BUDGET:
                starts = [at + k * size for k in range(JOBS) if at + k * size < len(lines)]
                tries = [lines[:s] + lines[s + size:] for s in starts]
                kept = next((k for k, ok in enumerate(pool.map(c_slow, tries)) if ok), None)
                if kept is None:
                    at += size * len(starts)
                else:
                    lines, at = tries[kept], starts[kept]
            say(f"{len(lines)} lines left at {size}")
            if size == 1 and len(lines) == before:
                break
            size = max(1, size // 2)
    say("the C:\n" + "\n".join(lines))


main()
