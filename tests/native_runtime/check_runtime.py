"""Run clients of the native runtime archive: what they print and how they fail."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.artifacts import run_attempt

OFFSET_FAILURE = b'[Uncaught Panic] E0422: numeric conversion is out of range\n'


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--suite', required=True, choices=('clock', 'output', 'failures'))
    parser.add_argument('--client', required=True)
    parser.add_argument('--logs', type=Path, required=True)
    args = parser.parse_args()
    args.logs.mkdir(parents=True, exist_ok=True)

    # VALID, EMPTY and START name the source maps of client.c that the runtime accepts.
    VALID, EMPTY, START = range(3)

    def run(label, map=VALID, mode='write-error', location=1, pipe=False):
        command = [args.client, mode, str(location), str(map)]
        if pipe:
            read_fd, write_fd = os.pipe()
            os.close(read_fd)
            try:
                process = subprocess.run(command, stdout=write_fd, stderr=subprocess.PIPE, timeout=60)
            finally:
                os.close(write_fd)
            output = b''
        else:
            process = subprocess.run(command, capture_output=True, timeout=60)
            output = process.stdout
        (args.logs / (label + '.stdout')).write_bytes(output)
        (args.logs / (label + '.stderr')).write_bytes(process.stderr)
        (args.logs / (label + '.exit')).write_text(str(process.returncode), encoding="utf-8")
        assert b'AFTER_CALL' not in process.stderr and b'EXIT_CALLBACK' not in process.stderr, label
        return process.returncode, output, process.stderr

    if args.suite == 'clock':
        for mode in ('failed', 'range', 'unknown', 'bad-source',
                     'offset-range', 'offset-unknown', 'offset-bad-source'):
            command = [args.client, mode]
            process = subprocess.run(command, capture_output=True, timeout=60)
            (args.logs / (mode + '.stdout')).write_bytes(process.stdout)
            (args.logs / (mode + '.stderr')).write_bytes(process.stderr)
            (args.logs / (mode + '.exit')).write_text(str(process.returncode), encoding="utf-8")
            assert process.returncode != 0 and not process.stdout
            assert b'AFTER_CALL' not in process.stderr and b'EXIT_CALLBACK' not in process.stderr
            if mode not in ('bad-source', 'offset-bad-source'):
                offset = mode.startswith('offset-')
                reason = b'out of range' if mode == 'range' else b'read failed'
                source = b'unknown source' if mode in ('unknown', 'offset-unknown') else b'clock.xr:7:9-7:12'
                assert process.returncode == 1
                assert process.stderr == (OFFSET_FAILURE if offset else
                    b'xray: host clock monotonic ' + reason + b' at ' + source + b'\n'), process.stderr
    elif args.suite == 'output':
        code, output, error = run('raw-values', mode='values')
        assert (code, output, error) == (0, b'-9223372036854775808\n0\n9223372036854775807\n', b'')
        assert run('prefix-order', mode='prefix') == (0, b'prefix:12\n', b'')
        assert run('string-bytes', mode='string-values') == (0, b'A\0\xe4\xb8\xad\r\nZ\n\n', b'')
        assert run('string-prefix', mode='string-prefix') == (0, b'prefix:text\n', b'')
        pieces = [b'', b'a', b'', b'x' * 70000] + [str(n).encode() for n in range(36)]
        assert run('pieces', mode='pieces') == (0, b' '.join(pieces) + b'\n\n', b'')
    elif args.suite == 'failures':
        for mode, expected in [('panic-div', b'[Uncaught Panic] E0420: division by zero\n'),
                               ('panic-rem', b'[Uncaught Panic] E0421: modulo by zero\n'),
                               ('panic-nested', b'[Uncaught Panic] E0420: division by zero\n')]:
            for location in (0, 1):
                assert run(mode + '-' + str(location), mode=mode, location=location) == (1, b'', expected)
        assert run('panic-empty', EMPTY, mode='panic-div', location=0) == (
            1, b'', b'[Uncaught Panic] E0420: division by zero\n')
        assert run('panic-sink-error', mode='panic-sink-error', location=0) == (1, b'', b'')
        typed_guard = b'Typed panic requires an active execution, admitted code and source id'
        arithmetic_guard = b'arithmetic operations use their admitted panic codes'
        for label, mode, map, location, guard in [
                ('panic-bad-id', 'panic-div', VALID, 2, typed_guard),
                ('panic-empty-id', 'panic-div', EMPTY, 1, typed_guard),
                ('panic-bad-code', 'panic-bad-code', VALID, 0, arithmetic_guard),
                ('panic-unbound', 'unbound-panic', VALID, 0, typed_guard)]:
            code, output, error = run(label, map, mode=mode, location=location)
            assert code not in (0, 1, 74) and not output, (label, code, output, error)
            assert guard in error, (label, error)
            assert b'[Uncaught Panic]' not in error, (label, error)
        cases = [
            ('location', VALID, 1, b'source\\x0a.xrc:3:5-7:9'),
            ('unknown', VALID, 0, b'unknown source'),
            ('empty', EMPTY, 0, b'unknown source'),
            ('empty-id', EMPTY, 1, b'invalid source id 1'),
            ('range', VALID, 4294967295, b'invalid source id 4294967295'),
            ('start-only', START, 1, b'start.xrc:3:5 ['),
        ]
        for label, map, location, expected in cases:
            code, output, error = run(label, map, location=location)
            assert code == 74 and not output, (label, code, output, error)
            assert error.startswith(b'xray: output write failed at ') and expected in error, (label, error)
            assert error.count(b'\n') == 1 and b'!' not in error, (label, error)
            assert re.search(rb'\[(?:win32|errno)=[1-9][0-9]*\]\n$', error), (label, error)
        for map in range(3, 10):
            code, output, error = run('invalid-root-' + str(map), map, mode='values')
            assert code != 0 and not output, (map, code, output, error)
            assert b'valid prepared source map' in error, (map, error)
        code, output, error = run('real-flush', mode='flush-error')
        assert code == 74 and not output and b'output flush failed at ' in error, (code, output, error)
        assert re.search(rb'\[(?:win32|errno)=[1-9][0-9]*\]\n$', error), error
        code, output, error = run('stale-codes', mode='stale-flush-error')
        assert code == 74 and not output and b'output flush failed at ' in error, (code, output, error)
        assert re.search(rb'\[(?:win32|errno)=[1-9][0-9]*\]\n$', error), error
        code, output, error = run('real-broken-pipe', mode='pipe', pipe=True)
        assert (code, output, error) == (74, b'', b''), (code, output, error)
        code, output, error = run('real-buffered-broken-pipe', mode='pipe-flush', pipe=True)
        assert (code, output, error) == (74, b'', b''), (code, output, error)
        # Another thread leaves SIGPIPE unblocked, as a worker or sanitizer thread does.
        code, output, error = run('real-threaded-broken-pipe', mode='threaded-pipe', pipe=True)
        assert (code, output, error) == (74, b'', b''), (code, output, error)
        for mode in ('write-error', 'empty-error', 'flush-error'):
            code, output, error = run('string-' + mode, mode='string-' + mode)
            operation = b'flush' if mode == 'flush-error' else b'write'
            assert code == 74 and not output, (mode, code, output, error)
            assert error.startswith(b'xray: output ' + operation + b' failed at '), error
            assert b'source\\x0a.xrc:3:5-7:9' in error and error.count(b'\n') == 1, error
        for mode in ('pipe', 'pipe-flush', 'empty-pipe'):
            assert run('string-' + mode, mode='string-' + mode, pipe=True) == (74, b'', b'')
        code, output, error = run('string-bad-span', mode='string-bad-span')
        assert code not in (0, 1, 74) and not output, (code, output, error)
        assert b'a nonempty print piece has bytes' in error
    else:
        raise AssertionError(args.suite)
    print('PASS:', args.suite)


if __name__ == '__main__':
    raise SystemExit(run_attempt(main))
