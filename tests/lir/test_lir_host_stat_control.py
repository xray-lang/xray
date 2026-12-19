"""Compare hosted file operations through RBC and emitted C under fault injection."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from test_lir_pipeline_eval import compile_command
from xraytest import host_blocking as host
from xraytest.toolchain import add_native_sanitizers

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'cli'))
from run_host_blocking import run_case


def invoke(work, command, expected=0, *, env=None):
    process = subprocess.run(command, cwd=work, env=env, capture_output=True, timeout=30)
    assert process.returncode == expected, (command, process)
    return process.stdout, process.stderr


def compile_native(args, tests, work, source, stdlib):
    generated = work / 'generated.c'
    env = dict(os.environ, XRAY_STDLIB_PATH=str(stdlib), NO_COLOR='1')
    invoke(work, [args.binary, 'build', '--c-only', source, '-o', generated], env=env)
    native = work / ('host-native.exe' if os.name == 'nt' else 'host-native')
    command = compile_command(args, tests / 'lir_host_stat_control.c', native)
    # Match the runtime's UBSan settings, including UBSan-only builds.
    if args.kind == 'msvc':
        options = ['/DXR_TEST_NATIVE_STAT', '/D_CRT_SECURE_NO_WARNINGS', '/I' + str(work)]
        if args.ubsan:
            command.insert(command.index('/link'), '/clang:-fno-sanitize=function')
        if args.lld_no_tail_merge:
            command.append('/OPT:NOLLDTAILMERGE')
    else:
        options = ['-DXR_TEST_NATIVE_STAT', '-I' + str(work)]
        if args.ubsan:
            command.append('-fno-sanitize=function')
    command[1:1] = options
    invoke(work, command)

    return native


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('binary', 'driver', 'compiler', 'include', 'source-root', 'work'):
        parser.add_argument('--' + name, required=True, type=Path)
    parser.add_argument('--kind', required=True, choices=('msvc', 'gnu'))
    parser.add_argument('--library', required=True, nargs='+')
    parser.add_argument('--msvc-runtime', default='MultiThreadedDLL')
    add_native_sanitizers(parser)
    parser.add_argument('--lld-no-tail-merge', action='store_true')
    args = parser.parse_args()

    tests = Path(__file__).resolve().parent
    source = tests / 'programs' / 'host-stat-control.xr'
    stdlib = args.source_root.resolve() / 'stdlib'
    args.work.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='stat-', dir=args.work) as directory:
        work = Path(directory).resolve()
        (work / 'file.txt').write_bytes(b'measure')
        native = compile_native(args, tests, work, source, stdlib)

        for driver in (args.driver, native):
            ordinary = invoke(work, [driver, source, stdlib, 'run'])
            assert ordinary == (b'11\n7\n22\n', b''), (driver, ordinary)
            cancelled = invoke(work, [driver, source, stdlib, 'cancel'], expected=1)
            assert cancelled == (b'11\n', b'[Uncaught Cancellation] at unknown source\n'), (driver, cancelled)
        print('RBC and emitted C agree on file size and cancellation before class publication')

    # Revocation can cross a nosuspend function value and its direct caller.
    # A cancelled host primitive must skip the read result, then unwind each
    # caller in the same order as the successful control.
    callback = tests / 'programs' / 'host-stat-callback.xr'
    with tempfile.TemporaryDirectory(prefix='stat-callback-', dir=args.work) as directory:
        work = Path(directory).resolve()
        (work / 'file.txt').write_bytes(b'measure')
        native = compile_native(args, tests, work, callback, stdlib)
        for driver in (args.driver, native):
            ordinary = invoke(work, [driver, callback, stdlib, 'run'])
            assert ordinary == (b'11\n14\n15\n16\n7\n22\n', b''), (driver, ordinary)
            cancelled = invoke(work, [driver, callback, stdlib, 'cancel'], expected=1)
            assert cancelled == (b'11\n14\n15\n16\n', b'[Uncaught Cancellation] at unknown source\n'), (driver, cancelled)

    # Allocation failure terminates immediately. Successful runs still
    # require the captured values in LIFO order.
    array_cases = (
        ('managed-array-cleanup.xr', b'7\n0\n71\n22\n', b'7\n', b'6:9-6:34'),
        ('managed-inline-array-cleanup.xr', b'7\n69\n0\n23\n77\n22\n',
         b'7\n69\n', b'19:11-19:37'),
    )
    for name, expected_normal, expected_failure, location in array_cases:
        array_source = tests / 'programs' / name
        with tempfile.TemporaryDirectory(prefix='array-cleanup-', dir=args.work) as directory:
            work = Path(directory).resolve()
            (work / 'file.txt').write_bytes(b'measure')
            native = compile_native(args, tests, work, array_source, stdlib)
            failures = []
            for driver in (args.driver, native):
                ordinary = invoke(work, [driver, array_source, stdlib, 'run'])
                assert ordinary == (expected_normal, b''), (name, driver, ordinary)
                failures.append(invoke(work, [driver, array_source, stdlib, 'fail-allocation'], expected=1))
            assert failures[0] == failures[1], (name, failures)
            output, diagnostic = failures[0]
            assert output == expected_failure, (name, failures)
            assert diagnostic.startswith(b'XR_RUN_6002: value operation rejected (status 3) at '), (name, failures)
            assert diagnostic.endswith(name.encode() + b':' + location + b'\n'), (name, failures)
        print(f'RBC and emitted C agree on managed allocation cleanup for {name}')

    plan = host.case('windows_read', 1) if os.name == 'nt' else host.case('peer_latency')
    pipe_source = tests.parent / 'fixtures' / 'lir_cli' / 'host_blocking' / (plan.name + '.xr')
    with tempfile.TemporaryDirectory(prefix='peer-retry-', dir=args.work) as directory:
        work = Path(directory).resolve()
        native = compile_native(args, tests, work, pipe_source, stdlib)
        for backend, driver in (('vm', args.driver), ('native', native)):
            proof = run_case([driver, pipe_source, stdlib, 'retry-peer'], work / backend, plan)
            assert proof['events'] == list(plan.events), (backend, proof)
        print('RBC and emitted C run a queued peer after a failed pipe read handoff')


if __name__ == '__main__':
    main()
