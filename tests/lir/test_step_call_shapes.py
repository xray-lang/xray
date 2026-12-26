"""Hold the shape of the calls that return at once in the generated C.

A function that may wait reports through its entry whether it is ready. A
ready value never comes with a pending failure, so the loop that calls such a
function must not read the execution status again: not for a call through a
stored function value, and not for a function that calls itself.

A stored function that never waits by itself, but whose body may still leave
a cancellation pending, has to look at the status in its entry instead.
"""
from pathlib import Path
import argparse
import json
import re
import subprocess
import sys

STORED = """
import time

fn upTo(n: i64) -> Iterator<i64> {
    for (i in 0..n) { yield i }
}
fn waits(bias: i64, trip: i64) -> fn(i64) -> i64 {
    return fn(x: i64) -> i64 {
        if (x == trip) { time.sleep(1) }
        return x + bias
    }
}
fn pulls(bias: i64) -> fn(i64) -> i64 {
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


def run(argv, timeout=120):
    print('$ ' + json.dumps([str(item) for item in argv]), flush=True)
    result = subprocess.run([str(item) for item in argv], capture_output=True, timeout=timeout)
    if result.stderr:
        print(result.stderr.decode('utf-8', errors='replace'), end='', flush=True)
    if result.returncode:
        raise RuntimeError(f'command exited {result.returncode}')
    return result.stdout.decode('utf-8', errors='replace').replace('\r\n', '\n')


def bodies(emitted):
    """Map each function definition's name to the lines of its body."""
    found = {}
    for match in re.finditer(r'^(?:static|XRL_STEP_BODY)\s[^;{}]*?\b(\w+)\s*\([^;{}]*\)\s*\{\n(.*?)^\}\n',
                             emitted, re.DOTALL | re.MULTILINE):
        found[match.group(1)] = match.group(2).splitlines()
    return found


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


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--xray', required=True, type=Path)
    parser.add_argument('--work', required=True, type=Path)
    options = parser.parse_args()
    options.work.mkdir(parents=True, exist_ok=True)
    problems = []
    cases = (('stored', STORED, r'->k\d+\(', 1, '15 15 30\n'),
             ('recursive', RECURSIVE, r'\bxrl_(?:fresh|compact)\d+\(', 2, '566\n'))
    for name, text, spelling, expected, output in cases:
        source = options.work / f'{name}.xr'
        source.write_text(text, encoding='utf-8')
        generated = source.with_suffix('.c')
        run([options.xray, 'build', '--c-only', '-o', generated, source])
        functions = bodies(generated.read_text(encoding='utf-8'))
        problems += check_calls(name, functions, spelling, expected)
        if name == 'stored':
            problems += check_entries(functions)
        if (printed := run([options.xray, 'run', source])) != output:
            problems.append(f'{name}: printed {printed!r}, expected {output!r}')
    for problem in problems:
        print(problem, file=sys.stderr)
    print(f'{len(cases)} programs checked')
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())
