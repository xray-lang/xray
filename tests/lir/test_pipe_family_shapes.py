"""Hold the managed-value shapes of the String pipe family's generated C.

Every member sends one shared 4096-byte String through a channel and sums
the received byte lengths. Its generated C must handle the managed values the
way hand-written C would:

* no generic value drop, copy or values-frame entry;
* every edge helper is a plain parallel move that reads no runtime state;
* the consuming function retains nothing and replaces no slot per message,
  outside the paths that suspend and resume the receive.

The VM and the native executable must then print the same exact total.
"""
from pathlib import Path
import argparse
import json
import os
import re
import subprocess
import sys

FORBIDDEN_ANYWHERE = ('xrt_native_value_drop', 'xrt_native_value_copy', 'xrt_native_frame_enter_values')
FORBIDDEN_IN_EDGES = ('busy', 'pending', 'locations', 'xrt_place_edge_transfer')
FORBIDDEN_PER_MESSAGE = ('xrt_managed_retain', 'xrt_managed_slot_replace', 'xrt_place_copy_replace')
RECEIVE = 'xrt_native_channel_string_recv_begin'
TEXT_BYTES = 4096


def run(argv, timeout=120):
    print('$ ' + json.dumps([str(item) for item in argv]), flush=True)
    result = subprocess.run([str(item) for item in argv], capture_output=True, timeout=timeout)
    if result.stderr:
        print(result.stderr.decode('utf-8', errors='replace'), end='', flush=True)
    if result.returncode:
        raise RuntimeError(f'command exited {result.returncode}')
    return result.stdout.decode('utf-8', errors='replace').replace('\r\n', '\n')


def functions(emitted):
    """Map each top-level function definition's name to its body. A step
    body inlined behind its resume and fresh entries is spelled
    XRL_STEP_BODY instead of static."""
    found = {}
    for match in re.finditer(r'^(?:static|XRL_STEP_BODY)\s[^;{}]*?\b(\w+)\s*\([^;{}]*\)\s*\{\n(.*?)^\}\n', emitted,
                             re.DOTALL | re.MULTILINE):
        found[match.group(1)] = match.group(2)
    return found


def per_message(body):
    """The consumer's body without the paths that only run when a receive
    suspends: parking the frame until the step returns, and the resumption
    that leads back to the ready label."""
    body = re.sub(r'if \(pending\.ready\) \{.*?return \(XrtTaskStep\)[^\n]*\n', '', body, flags=re.DOTALL)
    return re.sub(r'xrl_resume(\d+): ;.*?xrl_channel_ready\1: ;', '', body, flags=re.DOTALL)


def check_shapes(name, emitted):
    problems = [f'{name}: calls {call}' for call in FORBIDDEN_ANYWHERE if call in emitted]
    bodies = functions(emitted)
    for helper, body in bodies.items():
        if not helper.startswith('xrl_edge_'):
            continue
        problems += [f'{name}: {helper} reads {word}' for word in FORBIDDEN_IN_EDGES if re.search(rf'\b{word}\b', body)]
    consumers = [helper for helper, body in bodies.items() if RECEIVE in body]
    if not consumers:
        problems.append(f'{name}: no function receives from the channel')
    for helper in consumers:
        hot = per_message(bodies[helper])
        if RECEIVE not in hot:
            problems.append(f'{name}: {helper} lost its receive when its suspend paths were removed')
        problems += [f'{name}: {helper} calls {call} per message' for call in FORBIDDEN_PER_MESSAGE if call in hot]
    return problems


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--xray', required=True, type=Path)
    parser.add_argument('--family', required=True, type=Path)
    parser.add_argument('--work', required=True, type=Path)
    parser.add_argument('--cc')
    parser.add_argument('--count', type=int, default=2000)
    options = parser.parse_args()
    options.work.mkdir(parents=True, exist_ok=True)
    members = sorted(options.family.glob('*.xr'))
    if not members:
        raise RuntimeError(f'no family members in {options.family}')
    expected = f'{options.count * TEXT_BYTES}\n'
    problems = []
    for member in members:
        source = options.work / member.name
        text = member.read_text(encoding='utf-8')
        if '@N@' not in text:
            raise RuntimeError(f'{member.name} has no @N@ count')
        source.write_text(text.replace('@N@', str(options.count)), encoding='utf-8')
        generated = source.with_suffix('.c')
        run([options.xray, 'build', '--c-only', '-o', generated, source])
        problems += check_shapes(member.stem, generated.read_text(encoding='utf-8'))
        binary = source.with_suffix('.exe' if os.name == 'nt' else '.bin')
        compiler = ['--cc', options.cc] if options.cc else []
        run([options.xray, 'build', *compiler, '-o', binary, source])
        vm, native = run([options.xray, 'run', source]), run([binary])
        if vm != expected or native != expected:
            problems.append(f'{member.stem}: VM printed {vm!r}, native printed {native!r}, expected {expected!r}')
    for problem in problems:
        print(problem, file=sys.stderr)
    print(f'{len(members)} pipe family members checked')
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())
