"""Check three-state task observations and process-fatal worker faults."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
FIXTURES = HERE / 'fixtures'
sys.path.insert(0, str(ROOT / 'scripts'))
from xray_process import run_child


PRIMARY = '[Uncaught Panic] E0446: try! failed: B.Bad("panic é\0界")\n'
PROGRAMS = {
    'observe': (0, b'0\n42\n1\nerror\n2\ncancelled\n', b''),
    'worker_replaced': (1, b'waiting\n',
                        (PRIMARY + '[Replaced Error] A.Bad("replaced é\0界")\n').encode()),
    'local_replaced': (1, b'',
                       (PRIMARY + '[Replaced Error] UnsafeError.Bad(LocalPayload(value: 7))\n').encode()),
    'cancel_cleanup': (70, b'fatal-started\nfatal-cleanup\n',
                       b'[Fatal Cleanup] E0420: division by zero\n[Prior Cancellation]\n'),
}

REJECTIONS = {
    'never-error': ('enum A{Bad}\nconst r=TaskResult<i64,Never>.Error{error:A.Bad}',
                    b':2:31: error: a TaskResult whose error type is Never has no Error'),
    'wrong-error-bound': ('enum A{Bad}\nenum B{Bad}\nconst r=TaskResult<i64,A>.Error{error:B.Bad}',
                          b':3:7: error: this TaskResult does not list the error that it is given'),
    'old-arity': ('const r:TaskResult<i64>=TaskResult<i64,Never>.Cancelled',
                  b':1:9: error: E0357: this type takes another number of type arguments'),
    'poll-argument': ('fn value()->i64{return 7}\nvar task=go value()\ntask.poll(1)',
                      b':3:6: error: this member of Task takes no arguments'),
    'result-readonly': ('fn value()->i64{return 7}\nconst task=go value()\ntask.awaitResult()',
                        b':3:1: error: E0353: only a `var`, or a field or element of one, can be changed here'),
    'ordinary-null-type': ('enum Ordinary{Value{value:null}}\nconst r=Ordinary.Value{value:()}',
                           b':1:6: error: this type syntax is not yet supported by the compiler'),
    'ctfe': ('fn value()->i64{return 7}\nfn answer()->i64{var t=go value();const r=t.poll();return 0}\n'
             'const r=comptime answer()',
             b':3:9: error: `comptime` cannot run this: it only computes from values known while compiling'),
    'recursive-error': ('enum Loop { Again { value: TaskResult<i64,Loop> } }\n'
                        'fn work()->Loop { return Loop.Again { value: TaskResult<i64,Loop>.Success { value: 42 } } }\n'
                        'export fn answer()->i64 { var task = go work(); return 42 }\n',
                        b':3:41: error: E0358: a Task result must be Sendable: in field `value` of `Loop`, '
                        b'`prelude.TaskResult<i64, Loop>` is not Sendable'),
    'recursive-union': ('enum Other { Bad }\nenum Loop { Again { value: TaskResult<i64,Loop|Other> } }\n'
                        'fn work()->Loop { return Loop.Again { value: TaskResult<i64,Loop|Other>.Success { value: 42 } } }\n'
                        'export fn answer()->i64 { var task=go work();return 42 }\n',
                        b':4:39: error: E0358: a Task result must be Sendable: in field `value` of `Loop`, '
                        b'`prelude.TaskResult<i64, Other | Loop>` is not Sendable'),
    'retired-variant': ('fn old(r:TaskResult<i64,Never>) { match (r) { TaskResult.Panic { info: _ } => {}, _ => {}, } }',
                        b':1:47: error: E0380: this pattern names no variant, or gives another payload than its variant has'),
    'retired-type': ('fn old(info: PanicInfo) {}',
                     b':1:14: error: E0351: there is no type with this name here: `PanicInfo`'),
}

NESTED = {
    'readonly-class': ('class Box implements Sendable {\n items: Array<Box>\n init(items:Array<Box>){this.items=items}\n}\n'
                       'enum E{Bad{value:Box}}\n'
                       'fn work()->TaskResult<i64,E>{return TaskResult<i64,E>.Success{value:42}}\n'),
    'union-result': ('enum A{Bad}\nenum B{Bad}\n'
                     'fn work()->TaskResult<i64,A|B>{return TaskResult<i64,A|B>.Error{error:B.Bad}}\n'),
}
ANSWER = 'export fn answer()->i64{var task=go work();const result=task.awaitResult();return 42}\nprint(answer())\n'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', type=Path, required=True)
    parser.add_argument('--case', choices=['checked', *PROGRAMS, 'full', 'recursive'])
    args = parser.parse_args()
    binary = args.binary.resolve()
    environment = dict(os.environ, NO_COLOR='1', XRAY_BACKTRACE='0', XRAY_STDLIB_PATH=str(ROOT / 'stdlib'))
    with tempfile.TemporaryDirectory(prefix='xray-task-result-') as temporary:
        directory = Path(temporary).resolve()

        def run(*command):
            with tempfile.TemporaryFile() as stdout, tempfile.TemporaryFile() as stderr:
                code = run_child(list(map(str, command)), env=environment, cwd=directory,
                                 stdout=stdout, stderr=stderr, timeout=30)
                stdout.seek(0)
                stderr.seek(0)
                return code, stdout.read(), stderr.read()

        def verify(expected, *command):
            actual = run(*command)
            assert actual == expected, (command, actual, expected)

        def write(name, source):
            path = directory / (name + '.xr')
            path.write_bytes(source)
            return path

        def execute(name, source, expected):
            path = write(name, source)
            verify((0, b'', b''), binary, 'check', path)
            verify(expected, binary, 'run', path)
            if name in ('observe', 'full'):
                generated = directory / (name + '.c')
                verify((0, f'Generated: {generated}\n'.encode(), b''), binary, 'build', '-c', path, '-o', generated)
                code = generated.read_bytes()
                assert b'xrt_native_task_probe(' in code and b'xrt_native_task_poll_into_status(' in code, name
            native = directory / (name + ('.exe' if os.name == 'nt' else '.out'))
            verify((0, f'Built: {native}\n'.encode(), b''), binary, 'build', '--native', path, '-o', native)
            path.unlink()
            verify(expected, native)
            print(name, 'VM and native with source retired', expected[0], flush=True)

        if args.case in (None, 'checked', 'full'):
            source = (FIXTURES / 'task_result.xr').read_bytes()
            oracle = json.loads((FIXTURES / 'task_result.expected.json').read_text(encoding='utf-8'))
            assert len(source) == oracle['sourceBytes']
            assert hashlib.sha256(source).hexdigest() == oracle['sourceSHA256']
            expected = bytes.fromhex(oracle['stdoutHex'])
            assert len(expected) == oracle['stdoutBytes']
            crlf = source.replace(b'\n', b'\r\n')
            assert crlf.replace(b'\r\n', b'\n') == source and crlf != source

        if args.case in (None, 'checked'):
            accepted = {
                'task-result': source,
                'task-result-crlf': crlf,
                'value-union': b'enum A{Bad}\nenum B{Bad}\nfn ordinary(v:A|B){}',
                'recursive-type': b'enum Loop { Again { value: TaskResult<i64,Loop> } }\nexport fn answer()->i64{return 42}\n',
            }
            for name, program in accepted.items():
                verify((0, b'', b''), binary, 'check', write(name, program))
            for name, prefix in NESTED.items():
                verify((0, b'', b''), binary, 'check', write(name, (prefix + ANSWER).encode()))
            for name, (program, reason) in REJECTIONS.items():
                path = write(name, program.encode())
                code, output, errors = run(binary, 'check', path)
                first = errors.split(b'\n', 1)[0]
                if reason.startswith(b':'):
                    reason = str(path).encode() + reason
                assert code == 1 and not output and first == reason, (name, code, output, errors)
            print('TaskResult checked inputs and rejection controls passed', flush=True)

        for name, result in PROGRAMS.items():
            if args.case in (None, name):
                execute(name, (FIXTURES / (name + '.xr')).read_bytes(), result)
        if args.case in (None, 'full'):
            execute('unit-array', b"""fn returnedResult() -> TaskResult<null,Never> {
    return TaskResult<null,Never>.Success { value: () }
}
fn rows() -> Array<TaskResult<null,Never>> {
    return [returnedResult(), TaskResult<null,Never>.Cancelled]
}
const values = rows()
print(len(values))
print(values[0].ordinal)
print(values[1].ordinal)
""", (0, b'2\n0\n2\n', b''))
            execute('full', source, (0, expected, b''))
            verify((0, expected, b''), binary, 'run', write('full-crlf', crlf))
        if args.case in (None, 'recursive'):
            for name, prefix in NESTED.items():
                execute(name, (prefix + ANSWER).encode(), (0, b'42\n', b''))
            execute('nested_text', (FIXTURES / 'nested_text.xr').read_bytes(),
                    (0, ('nested é\0界\n' * 3).encode(), b''))
            execute('error_snapshot', (FIXTURES / 'error_snapshot.xr').read_bytes(),
                    (0, ('worker é\0界\n' * 2 + 'local é\0界\n' * 2 + 'nested é\0界\n' * 2).encode(), b''))


if __name__ == '__main__':
    main()
