"""Hold the shapes of generated C that make two kinds of program fast.

The String pipe family sends one shared text of 4096 bytes through a channel and
sums the lengths that arrive. Its generated C handles the values as C written by
hand would:

* no generic value drop, copy or values-frame entry;
* every edge helper is a plain parallel move that reads no runtime state;
* the consuming function retains nothing and replaces no slot per message,
  outside the paths that suspend and resume the receive.

A function that may wait reports through its entry whether it is ready. A ready
value never comes with a pending failure, so the loop that calls such a function
does not read the execution status again: not for a call through a stored function
value, and not for a function that calls itself. A stored function that never waits
by itself, but whose body may still leave a cancellation pending, looks at the
status in its entry instead.

Bytecode and one executable with the C of all programs print the stated results.
"""

from __future__ import annotations

import argparse
import re
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.artifacts import run_attempt
from xraytest.generated_c import Image, add_arguments, execute, own_main, shown, work_folder

FORBIDDEN_ANYWHERE = ('xrt_native_value_drop', 'xrt_native_value_copy', 'xrt_native_frame_enter_values')
FORBIDDEN_IN_EDGES = ('busy', 'pending', 'locations', 'xrt_place_edge_transfer')
FORBIDDEN_PER_MESSAGE = ('xrt_managed_retain', 'xrt_place_copy_replace')
RECEIVE = 'xrt_native_channel_owner_recv_begin_status'
TEXT_BYTES = 4096
MESSAGES = 2000

STORED = """
import time

fn upTo(n: i64) -> Iterator<i64> {
    for (i in 0..n) { yield i }
}
fn waits(bias: i64, trip: i64) -> suspend fn(i64) -> i64 {
    return fn(x: i64) -> i64 {
        if (x == trip) { time.sleep(1) }
        return x + bias
    }
}
fn pulls(bias: i64) -> suspend fn(i64) -> i64 {
    return fn(x: i64) -> i64 {
        var total = bias
        for (i in upTo(x)) { total += i }
        return total
    }
}
fn plain(bias: i64) -> fn(i64) -> i64 {
    return fn(x: i64) -> i64 { return x * bias }
}
fn sum(callback: fn(i64) -> i64, n: i64) -> i64 {
    var total: i64 = 0
    for (i in 0..n) { total += callback(i) }
    return total
}
print(sum(waits(1, 2), 5), sum(pulls(1), 5), sum(plain(3), 5))
"""

RECURSIVE = """
import time

fn walk(n: i64, seed: i64, trip: i64) -> i64 {
    if (n < 2) {
        if (seed == trip) { time.sleep(1) }
        return n + seed
    }
    return walk(n - 1, seed + 2, trip) + walk(n - 2, seed + 1, trip)
}
print(walk(9, 0, 9))
"""

STATUS = re.compile(r'->status\b|\bxrt_exec_current\b')
READY = re.compile(r'\bgoto (xrl_\w*(?:ready_success|done)\d+);')
LABEL = re.compile(r'^\s*(\w+): ;')
JUMP = re.compile(r'^\s*goto (\w+);')


def bodies(emitted):
    """Map each function definition's name to the lines of its body. A step body
    inlined behind its resume and fresh entries is spelled XRL_STEP_BODY instead of static."""
    found = {}
    for match in re.finditer(r'^(?:static|XRL_STEP_BODY)\s[^;{}]*?\b(\w+)\s*\([^;{}]*\)\s*\{\n(.*?)^\}\n',
                             emitted, re.DOTALL | re.MULTILINE):
        found[match.group(1)] = match.group(2).splitlines()
    return found


def per_message(body):
    """The consumer's body without the paths that only run when a receive
    suspends: parking the frame until the step returns, and the resumption
    that leads back to the ready label."""
    body = re.sub(r'if \(pending\.ready\) \{.*?return \(XrtTaskStep\)[^\n]*\n', '', body, flags=re.DOTALL)
    return re.sub(r'xrl_resume(\d+): ;.*?xrl_channel_ready\1: ;', '', body, flags=re.DOTALL)


def check_pipe(name, emitted):
    problems = [f'{name}: calls {call}' for call in FORBIDDEN_ANYWHERE if call in emitted]
    functions = {name: "\n".join(lines) for name, lines in bodies(emitted).items()}
    for helper, body in functions.items():
        if not helper.startswith('xrl_edge_'):
            continue
        problems += [f'{name}: {helper} reads {word}' for word in FORBIDDEN_IN_EDGES if re.search(rf'\b{word}\b', body)]
    consumers = [helper for helper, body in functions.items() if RECEIVE in body]
    if not consumers:
        problems.append(f'{name}: no function receives from the channel')
    for helper in consumers:
        hot = per_message(functions[helper])
        if RECEIVE not in hot:
            problems.append(f'{name}: {helper} lost its receive when its suspend paths were removed')
        problems += [f'{name}: {helper} calls {call} per message' for call in FORBIDDEN_PER_MESSAGE if call in hot]
    return problems


def closing(lines, start):
    """The line that closes the block that line START opens."""
    depth = 1
    for index in range(start + 1, len(lines)):
        text = lines[index]
        if text.lstrip().startswith('}') and depth == 1:
            return index
        depth += text.count('{') - text.count('}')
    raise RuntimeError(f'no end for {lines[start]!r}')


def after_ready(lines, call):
    """Every line that runs between the ready value of the call at line CALL
    and the next call or the return."""
    labels = {match.group(1): index for index, text in enumerate(lines)
              if (match := LABEL.match(text))}
    calls = {index for index, text in enumerate(lines) if READY.search(text)}
    pending = [labels[READY.search(lines[call]).group(1)]]
    seen = set()
    while pending:
        index = pending.pop()
        while index < len(lines) and index not in seen and index not in calls:
            seen.add(index)
            text = lines[index]
            if match := JUMP.match(text):
                index = labels[match.group(1)]
            elif text.lstrip().startswith('return '):
                break
            elif text.lstrip().startswith('if (') and text.endswith('{'):
                pending.append(closing(lines, index) + 1)
                index += 1
            elif text.strip() == '} else {':
                index = closing(lines, index) + 1
            else:
                index += 1
    return [lines[index] for index in sorted(seen)]


def check_calls(name, functions, spelling, expected):
    """Functions that make the call SPELLING hold EXPECTED ready paths, none
    of which reads the status."""
    problems, count = [], 0
    for function, lines in functions.items():
        for index, text in enumerate(lines):
            if not READY.search(text):
                continue
            if not any(re.search(spelling, line) for line in lines[max(0, index - 2):index]):
                continue
            count += 1
            problems += [f'{name}: {function} reads the status after a ready call: {line.strip()}'
                         for line in after_ready(lines, index) if STATUS.search(line)]
    if count != expected:
        problems.append(f'{name}: found {count} calls with a ready path, expected {expected}')
    return problems


def check_entries(functions):
    """The entry of a function that never waits looks at the status exactly
    when its body may leave a failure pending."""
    wrapped = [lines for function, lines in functions.items()
               if function.startswith('xrl_step_thunk_') and any('xrl_thunk_' in line for line in lines)]
    checked = sum(any(STATUS.search(line) for line in lines) for lines in wrapped)
    if (len(wrapped), checked) != (2, 1):
        return [f'stored: {checked} of {len(wrapped)} synchronous entries look at the status, '
                'expected 1 of 2']
    return []


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--xray", type=Path, required=True)
    add_arguments(parser)
    args = parser.parse_args()
    work = work_folder(args)
    programs = {"stored": (STORED, "15 15 30\n"), "recursive": (RECURSIVE, "566\n")}
    for member in sorted((args.source_root / "bench/perf-families/pipe").glob("*.xr")):
        text = member.read_text(encoding="utf-8")
        assert "@N@" in text, member
        programs[member.stem] = text.replace("@N@", str(MESSAGES)), f"{MESSAGES * TEXT_BYTES}\n"
    assert len(programs) > 2, "the pipe family has no program"

    def compile_program(name: str) -> str:
        source, output = work / f"{name}.xr", work / f"{name}.c"
        source.write_text(programs[name][0], encoding="utf-8")
        built = shown(execute([args.xray, "build", "--c-only", "-o", output, source], work))
        assert built[0] == 0, (name, built)
        printed = shown(execute([args.xray, "run", source], work))
        assert printed == (0, programs[name][1].encode(), b""), (name, printed)
        return output.read_text(encoding="utf-8")

    with ThreadPoolExecutor(2) as pool:
        emitted = dict(zip(programs, pool.map(compile_program, programs)))
    stored, recursive = bodies(emitted["stored"]), bodies(emitted["recursive"])
    problems = check_calls("stored", stored, r"->k\d+\(", 1) + check_entries(stored)
    problems += check_calls("recursive", recursive, r"\bxrl_(?:fresh|compact)\d+\(", 2)
    for name, text in emitted.items():
        if name not in ("stored", "recursive"):
            problems += check_pipe(name, text)
    assert not problems, "\n".join(problems)

    image = Image(args, work, "shapes")
    for name, text in emitted.items():
        image.add(name, own_main(text), "")
    image.build()
    for name, (_, output) in programs.items():
        native = shown(image.run(name))
        assert native == (0, output.encode(), b""), (name, native)
    print(f"{len(programs)} programs keep the shape of their generated C")


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
