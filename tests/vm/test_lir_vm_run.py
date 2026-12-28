"""Run the real Source driver and its shared output leaf."""
import argparse
import datetime
import json
from pathlib import Path
import subprocess
import time
import tempfile
import hashlib



def check_offsets(output, runs):
    fields = output.splitlines()
    assert len(fields) == runs * 6
    def host_offset(milliseconds):
        seconds = milliseconds // 1000
        local = datetime.datetime(*time.localtime(seconds)[:6])
        utc = datetime.datetime(*time.gmtime(seconds)[:6])
        return int((local - utc).total_seconds()) * 1000
    for run in range(runs):
        fixed = [int(x) for x in fields[run * 6:run * 6 + 6]]
        assert fixed[:3] == [host_offset(t) for t in (0, 1700000000000, 1719792000000)]
        assert fixed[4] in (host_offset(fixed[3]), host_offset(fixed[5]))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--driver', required=True)
    parser.add_argument('--scratch', type=Path, required=True)
    args = parser.parse_args()
    args.scratch.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='source-', dir=args.scratch) as folder:
        root = Path(folder)

        def run(name, text, expected=0, diagnostic=b'', stdout=b'', diagnostic_path=None, located=True):
            path = root / (name + '.xr')
            path.write_text(text, encoding='utf-8')
            result = subprocess.run([args.driver, str(path)], capture_output=True, timeout=15)
            assert result.returncode == expected, (name, result.returncode, result.stderr)
            assert result.stdout == stdout, (name, result.stdout)
            if expected:
                assert diagnostic in result.stderr, (name, result.stderr)
                if located:
                    assert str(diagnostic_path or path).encode() in result.stderr, (name, result.stderr)
            else:
                assert result.stderr == b'', (name, result.stderr)

        # Cross the 64-slot register parameter window with both endpoint
        # directions and two independently retained copies of the same sender.
        formals = [f"v{i}: i64" for i in range(67)]
        actuals = [str(i) for i in range(67)]
        for ordinal, direction, actual in [(1, "Receiver", "rx"), (63, "Sender", "tx"),
                                           (64, "Sender", "tx"), (66, "Receiver", "rx")]:
            formals[ordinal] = f"v{ordinal}: {direction}<i64>"
            actuals[ordinal] = actual
        run("wide-channel-worker", f"fn worker({', '.join(formals)}) -> i64 {{\n"
            "    _ = v64.send(v65)\n    _ = v63.send(v0)\n"
            "    return v66.recvOr(-1) + v1.recvOr(-1)\n}\n"
            "fn example() {\n    const (tx, rx) = Channel<i64>(2)\n"
            f"    const job = go worker({', '.join(actuals)})\n"
            "    print(await job)\n}\nexample()\n", stdout=b"65\n")

        scalar_types = ('i8', 'i16', 'i32', 'i64', 'u8', 'u16', 'u32', 'u64')
        generic_growth = ''.join(f'fn genericFn{i}<T>()->i64{{return {i}}}\n' for i in range(16))
        generic_growth += ''.join(f'print(genericFn{i}<{kind}>())\n'
                                  for i in range(16) for kind in scalar_types)
        generic_output = b''.join(f'{i}\n'.encode() for i in range(16) for _ in scalar_types)
        run('generic-summary-growth', generic_growth, stdout=generic_output)

        stdlib = Path(__file__).resolve().parents[2] / 'stdlib'
        # In the embedded root SCCP makes one call under defer infallible.
        # Cloning the remaining cleanup graph must preserve later panic exits.
        fixtures = stdlib.parent / 'tests/fixtures/lir_cli/recovery_boundary'
        expected = json.loads((fixtures / 'cases.json').read_text(encoding='utf-8'))['json_rows']['stdout']
        for options in ([], ['--optimize']):
            result = subprocess.run([args.driver, str(fixtures / 'json_rows.xr'), '--stdlib', str(stdlib),
                                     '--twice', *options], capture_output=True, timeout=15)
            assert result.returncode == 0 and not result.stderr, (options, result)
            assert result.stdout == expected.encode() * 2, (options, result.stdout)

        # A roaming root resumes on a worker but owns its uncaught error.
        # Render the retained snapshot after the program and VM frames retire.
        path = root / 'resumed-root.xr'
        path.write_text("""import time
enum Failure { Bad { text: string, number: i64 } }
fn resume(prefix: string) throws(Failure) {
    const text = prefix + "-owner"
    defer { print("retire") }
    time.sleep(2)
    throw Failure.Bad { text: text, number: 42 }
}
resume("root")
""", encoding='utf-8')
        for options in ([], ['--optimize']):
            command = [args.driver, str(path), '--stdlib', str(stdlib), *options]
            result = subprocess.run([*command, '--root-roams', '1'], capture_output=True, timeout=15)
            assert (result.returncode, result.stdout, result.stderr) == (0, b'', b''), (options, result)
            result = subprocess.run([*command, '--hosted'], capture_output=True, timeout=15)
            assert (result.returncode, result.stdout, result.stderr.splitlines()) == (
                1, b'retire\n', [b'[Uncaught Error] Failure.Bad("root-owner", 42)']), (options, result)

        time_library = stdlib / 'time/time.xr'
        time_bytes = time_library.read_bytes()
        path = root / 'time.xr'
        path.write_bytes(b'import time\nprint(1)\n')
        for options in ([], ['--twice'], ['--optimize'], ['--twice', '--optimize']):
            result = subprocess.run([args.driver, str(path), '--stdlib', str(stdlib), *options],
                                    capture_output=True, timeout=15)
            assert result.returncode == 0 and not result.stderr, (options, result.stderr)
            assert result.stdout == b'1\n' * (2 if '--twice' in options else 1)
        assert path.read_bytes() == b'import time\nprint(1)\n'
        assert time_library.read_bytes() == time_bytes
        # The VM keeps a program's root on the entry thread exactly where the
        # C backend does: a reachable go(main) pins it, anything else roams.
        affinity = Path(__file__).resolve().parents[2] / 'tests/fixtures/lir_cli/main_affinity'
        for fixture, roams in (('ordinary_domain', 1), ('roaming_root', 1), ('roaming_root_panic', 1),
                               ('main_only_timer', 0), ('worker_wakeup', 0), ('scoped_root_state', 0)):
            result = subprocess.run([args.driver, str(affinity / (fixture + '.xr')), '--stdlib', str(stdlib),
                                     '--root-roams', str(roams)], capture_output=True, timeout=15)
            assert result.returncode == 0 and not result.stdout and not result.stderr, (fixture, result)
        # The second spawn can require the main thread even if the first
        # already put the same function in the bytecode directory.
        repeated = root / 'repeated-target.xr'
        for second, roams in (('go work()', 1), ('go(main) work()', 0), ('scope { go(main) work() }', 0)):
            repeated.write_text('fn work() { print(1) }\ngo work()\n' + second + '\n', encoding='utf-8')
            result = subprocess.run([args.driver, str(repeated), '--root-roams', str(roams)],
                                    capture_output=True, timeout=15)
            assert (result.returncode, result.stdout, result.stderr) == (0, b'', b''), (second, result)
        (root / 'base.xr').write_text('const value=10\n'
            'export fn read()->i64{return value}\n', encoding='utf-8')
        (root / 'left.xr').write_text('import "./base" as base\nconst own=1\n'
            'export fn read()->i64{return base.read()+own}\n', encoding='utf-8')
        (root / 'right.xr').write_text('import "./base" as base\nconst own=2\n'
            'export fn read()->i64{return base.read()+own}\n', encoding='utf-8')
        diamond = ('import "./left" as left\nimport "./right" as right\n'
                   'print(left.read()+right.read())\n')
        path = root / 'diamond.xr'
        path.write_text(diamond, encoding='utf-8')
        for options in ([], ['--twice'], ['--optimize'], ['--twice', '--optimize']):
            result = subprocess.run([args.driver, str(path), *options], capture_output=True, timeout=15)
            assert result.returncode == 0 and not result.stderr, (options, result.stderr)
            assert result.stdout == b'23\n' * (2 if '--twice' in options else 1)
        (root / 'effect.xr').write_text('const owned="unsupported"\n', encoding='utf-8')
        run('owned-initializer', 'import "./effect" as effect\nprint(1)\n', stdout=b'1\n')
        (root / 'invalid.xr').write_text('export fn unused()->i64{return "wrong"}\n', encoding='utf-8')
        run('unselected-check-error', 'import "./invalid" as invalid\nprint(1)\n', 1, b'source',
            diagnostic_path=root / 'invalid.xr')
        run('early-reader', 'print(read())\nconst n=7\nfn read()->i64{return n}\n',
            1, 'E0372: this uses `n` before it has a value (read → n); line 2 gives it one'.encode())
        closures = {
            'chain': ('fn leaf(n:i64)->i64{return n+1}\n'
                'fn middle(n:i64)->i64{return leaf(n)}\nfn top(n:i64)->i64{return middle(n)}\n'
                'print(top(40))\nvar state=7\nprint(state)\n', b'41\n7\n'),
            'string': ('fn leaf(s:string)->string{return s+"!"}\n'
                'fn middle(s:string)->string{return leaf(s)}\nfn top(s:string)->string{return middle(s)}\n'
                'print(top("value"))\nvar state=7\nprint(state)\n', b'value!\n7\n'),
            'self': ('fn down(n:i64)->i64{if(n==0){return 9}\nreturn down(n-1)}\n'
                'print(down(4))\nvar state=7\nprint(state)\n', b'9\n7\n'),
            'mutual': ('fn even(n:i64)->i64{if(n==0){return 1}\nreturn odd(n-1)}\n'
                'fn odd(n:i64)->i64{if(n==0){return 0}\nreturn even(n-1)}\n'
                'print(even(4))\nprint(odd(4))\nvar state=7\nprint(state)\n', b'1\n0\n7\n'),
            'effects': ('fn leaf(n:i64)->i64{print(n)\nreturn n+1}\n'
                'fn top(n:i64)->i64{return leaf(n)}\nfn unused()->i64{return state}\n'
                'print(top(6))\nvar state=7\nfn readstate()->i64{return state}\nprint(readstate())\n', b'6\n7\n7\n'),
        }
        for name, (text, expected) in closures.items():
            path = root / ('closure-' + name + '.xr')
            path.write_text(text, encoding='utf-8')
            for options in ([], ['--twice'], ['--optimize'], ['--twice', '--optimize']):
                result = subprocess.run([args.driver, str(path), *options], capture_output=True, timeout=15)
                assert result.returncode == 0 and not result.stderr, (name, options, result.stderr)
                assert result.stdout == expected * (2 if '--twice' in options else 1), (name, options, result.stdout)
        run('closure-transitive-storage', 'fn leaf()->i64{return state}\n'
            'fn middle()->i64{return leaf()}\nfn top()->i64{return middle()}\n'
            'print(top())\nvar state=7\n', 1, 'E0372: this uses `state` before it has a value '
            '(top → middle → leaf → state); line 5 gives it one'.encode())
        run('closure-unselected-storage', 'fn leaf(flag:bool)->i64{if(flag){return state}\nreturn 1}\n'
            'fn top()->i64{return leaf(false)}\nprint(top())\nvar state=7\n', 1,
            'E0372: this uses `state` before it has a value (top → leaf → state); line 5 gives it one'.encode())
        run('closure-storage-cycle', 'fn first(n:i64)->i64{if(n==0){return state}\nreturn second(n-1)}\n'
            'fn second(n:i64)->i64{return first(n)}\nprint(second(0))\nvar state=7\n',
            1, 'E0372: this uses `state` before it has a value (second → first → state); line 5 gives it one'.encode())
        run('closure-local-storage', 'fn leaf()->i64{var local=1\nreturn local}\n'
            'fn top()->i64{return leaf()}\nprint(top())\nvar state=7\n', stdout=b'1\n')
        original = Path(__file__).resolve().parents[2] / 'tests/diff/cases/semantics/string_owning_parameter.xr'
        original_bytes = original.read_bytes()
        assert len(original_bytes.replace(b'\r\n', b'\n')) == 1403 and original_bytes.count(b'while (i < 50)') == 1
        path = root / 'original-string-parameter.xr'
        path.write_bytes(original_bytes)
        expected = b'literal!\nnamed!\nnamed\nbuilt!!\nbuilt!\nsecond/\nchain!!\nloop!\n'
        assert len(expected) == 59
        for options in ([], ['--twice'], ['--optimize'], ['--twice', '--optimize']):
            result = subprocess.run([args.driver, str(path), *options], capture_output=True, timeout=15)
            assert (result.returncode, result.stdout, result.stderr) == (0,
                expected * (2 if '--twice' in options else 1), b''), (options, result)
        assert path.read_bytes() == original_bytes

        run('clock-properties', 'import time\nfn verifyClocks()->i64 {\n const a=time.nanos()\n const ms=time.monotonic()\n const b=time.nanos()\n const cpu1=time.cpuNanos()\n const cpu2=time.cpuNanos()\n const now=time.now()\n if(a>0 && b>=a && a/1000000<=ms && ms<=b/1000000 && cpu1>=0 && cpu2>=cpu1 && now>0){return 1}\n return 0\n}\nprint(verifyClocks())\n', stdout=b'1\n')
        offset = root / 'offset-values.xr'
        offset.write_text('import time\nfn offsets(){\nprint(time.localOffset(0))\nprint(time.localOffset(1700000000000))\nprint(time.localOffset(1719792000000))\nconst before=time.now()\nconst actual=time.localOffset(time.now())\nconst after=time.now()\nprint(before)\nprint(actual)\nprint(after)\n}\noffsets()\n', encoding='utf-8')
        for options in ([], ['--twice'], ['--optimize'], ['--twice', '--optimize']):
            result = subprocess.run([args.driver, str(offset), '--stdlib', str(stdlib), *options],
                                    capture_output=True, timeout=15)
            assert result.returncode == 0 and not result.stderr, (options, result.stderr)
            check_offsets(result.stdout, 2 if '--twice' in options else 1)
        run('empty', '')
        run('ordinary-main', 'fn main()->i64{print(99)\nreturn 7}\n')
        run('recursive-call', 'fn fib(n:i64)->i64{if(n<2){return n}\n'
            'return fib(n-1)+fib(n-2)}\nfib(10)\n')
        run('loop', 'fn sum(n:i64)->i64{var i=0\nvar total=0\n'
            'while(i<n){total=total+i\ni=i+1}\nreturn total}\nsum(1000)\n')
        run('output', 'print(7)\n', stdout=b'7\n')
        literal_input = (Path(__file__).resolve().parents[1] /
            'diff/cases/semantics/output/print_terminator_exact.xr').read_bytes()
        assert hashlib.sha256(literal_input.replace(b'\r\n', b'\n')).hexdigest() == \
            '32f13c28e415c770c81bd0eafbfb7d4008b8bdf192f7cb6cade5c01f2845a6a2'
        literal_path = root/'print_terminator_exact.xr'
        literal_path.write_bytes(literal_input)
        literal_oracle = bytes.fromhex('6c310a6c320a6c330a6d310a6d320a7a0a0a74200a300a310a320a656e640a')
        for options in ([], ['--twice'], ['--optimize'], ['--twice', '--optimize']):
            result = subprocess.run([args.driver, str(literal_path), *options], capture_output=True, timeout=15)
            assert result.returncode == 0 and not result.stderr, (options, result.returncode, result.stderr)
            assert result.stdout == literal_oracle * (2 if '--twice' in options else 1), (options, result.stdout)
            assert literal_path.read_bytes() == literal_input
        run('literal-nul-unicode-empty', 'print("A\\0é")\nprint(7)\nprint("")\n',
            stdout=b'A\x00\xc3\xa9\n7\n\n')
        original_cell = (Path(__file__).resolve().parents[1] /
                         'diff/cases/semantics/default_params/default_evaluated_per_call.xr').read_bytes()
        assert hashlib.sha256(original_cell.replace(b'\r\n', b'\n')).hexdigest() == \
            '8678fe40214cebbf01fc88a552610ec957b9092ffc92a6c49cf884fe0b3f6f47'
        path = root/'default_evaluated_per_call.xr'
        path.write_bytes(original_cell)
        for options in ([], ['--twice'], ['--optimize'], ['--twice', '--optimize']):
            result = subprocess.run([args.driver, str(path), *options], capture_output=True, timeout=15)
            assert result.returncode == 0 and not result.stderr, (options, result.returncode, result.stderr)
            assert result.stdout == b'1\n2\n99\n3\n3\n' * (2 if '--twice' in options else 1), \
                (options, result.stdout)
            assert path.read_bytes() == original_cell
        # A forwarded Slice argument and an object share a call. The callee can change an
        # array of the object, which matters only to a caller whose view comes from there.
        # A function value that the callee calls can change anything.
        reach_head = 'fn code(data: Slice<u8>, h: H) -> i64 {\nreturn q(data, h)\n}\n'
        run('view-reach-scalar-object', 'class H {\nn: i64\ninit() { this.n = 4 }\n}\n'
            'fn q(data: Slice<u8>, h: H) -> i64 {\nreturn len(data) + h.n\n}\n' + reach_head +
            'fn run() -> i64 {\nconst a: Array<u8> = [1, 2, 3, 4]\nreturn code(a[:], H())\n}\nprint(run())\n',
            stdout=b'8\n')
        unrelated = 'const a: Array<u8> = [1, 2, 3, 4]\nreturn code(a[:], H())\n'
        array_field = 'class H {\nbuf: Array<u8>\ninit() { this.buf = [] }\n}\n'
        callable_field = ('fn one() -> i64 { return 1 }\n'
            'class H {\nrun: fn() -> i64\ninit() { this.run = fn() -> i64 { return one() } }\n}\n')
        descendant = ('class H {\nn: i64\ninit() { this.n = 0 }\ntouch() { this.n = 1 }\n}\n'
            'class D extends H {\nbuf: Array<u8>\ninit() {\nsuper()\nthis.buf = []\n}\n'
            'override touch() { this.buf.push(1) }\n}\n')
        for name, declared, change, body, refused in (
                ('array-field', array_field, '', unrelated, False),
                ('array-field-changed', array_field, 'h.buf.push(1)\n', unrelated, False),
                ('array-field-same', array_field, '', 'const h = H()\nh.buf.push(1)\nreturn code(h.buf[:], h) + 3\n', False),
                ('array-field-same-changed', array_field, 'h.buf.push(1)\n', 'const h = H()\nreturn code(h.buf[:], h)\n', True),
                ('callable-field', callable_field, '', unrelated, False),
                ('callable-field-called', callable_field, 'h.run()\n', unrelated, True),
                ('descendant-field', descendant, 'h.touch()\n', unrelated.replace('H()', 'D()'), False),
                ('descendant-field-same', descendant, 'h.touch()\n', 'const h = D()\nreturn code(h.buf[:], h)\n', True)):
            run('view-reach-' + name, declared + 'fn q(data: Slice<u8>, h: H) -> i64 {\n' + change +
                'return len(data)\n}\n' + reach_head + 'fn run() -> i64 {\n' + body + '}\nprint(run())\n',
                *((1, b'E0382: ') if refused else ()), stdout=b'' if refused else b'4\n', located=False)
        for depth in (1, 12):
            aliases = 'type Level0 = i64\n' + ''.join(
                f'type Level{n} = (Array<Level{n - 1}>, Array<Level{n - 1}>)\n' for n in range(1, depth + 1))
            composed = (aliases + f'class H {{\ncells: Array<Level{depth}>\ninit() {{ this.cells = [] }}\n}}\n'
                'fn q(data: Slice<u8>, h: H) -> i64 {\nh.cells = []\nreturn len(data)\n}\n' + reach_head + 'print(8)\n')
            run(f'view-reach-composite-{depth}', composed, stdout=b'8\n')
        run('literal-zero', 'const n=0\nprint(n)\n', stdout=b'0\n')
        run('printing-closure', 'fn leaf(x:i64)->i64{print(x)\nreturn x}\n'
            'fn call(x:i64)->i64{return leaf(x)}\nprint(call(7))\n', stdout=b'7\n7\n')
        original = (Path(__file__).resolve().parents[2] / 'bench/native/integer_loop.xr').read_bytes()
        needle = b'const n = 100000000'
        assert original.count(needle) == 1
        for n, expected in ((0, b'0\n'), (1000, b'46995\n')):
            path = root / ('literal-loop-' + str(n) + '.xr')
            path.write_bytes(original.replace(needle, b'const n = ' + str(n).encode()))
            result = subprocess.run([args.driver, str(path)], capture_output=True, timeout=15)
            assert result.returncode == 0 and result.stdout == expected and not result.stderr
        run('i64-cast', 'fn identity(x:i64)->i64{return x as i64}\n'
            'print(identity(-9223372036854775807-1))\nprint(identity(-1))\n'
            'print(identity(0))\nprint(identity(9223372036854775807))\n',
            stdout=b'-9223372036854775808\n-1\n0\n9223372036854775807\n')
        run('whole-closure', 'print(1)\nfn value(x:f64)->f64{return x+1.0}\nvalue(3.0)\n', stdout=b'1\n')
        run('whole-dynamic-division',
            'print(1)\nfn value(n:i64,d:i64)->i64{return n/d}\nvalue(8,2)\n', stdout=b'1\n')
        run('whole-closure-f32',
            'print(1)\nfn value(x:f32)->f32{return x+1.0}\nvalue(3.0)\n', stdout=b'1\n')
        run('division-fixed', 'fn quotient(n:i64)->i64{return n/2}\nprint(quotient(8))\n', stdout=b'4\n')
        run('remainder-fixed', 'fn remainder(n:i64)->i64{return n%3}\nprint(remainder(-7))\n', stdout=b'-1\n')
        run('division-dynamic', 'fn quotient(n:i64,d:i64)->i64{return n/d}\nquotient(8,2)\n')
        run('remainder-dynamic', 'fn remainder(n:i64,d:i64)->i64{return n%d}\nremainder(8,2)\n')
        run('division-zero', 'fn quotient(n:i64)->i64{return n/0}\nquotient(8)\n', 1, b'E0420: division by zero', located=False)
        run('remainder-zero', 'fn remainder(n:i64)->i64{return n%0}\nremainder(8)\n', 1, b'E0421: modulo by zero', located=False)
        run('division-minus-one', 'fn q(n:i64)->i64{return n/(-1)}\n'
            'print(q(-9223372036854775807-1))\nprint(q(-7))\nprint(q(7))\n'
            'print(q(9223372036854775807))\nprint(q(0))\n',
            stdout=b'-9223372036854775808\n7\n-7\n-9223372036854775807\n0\n')
        run('remainder-minus-one', 'fn r(n:i64)->i64{return n%(-1)}\n'
            'print(r(-9223372036854775807-1))\nprint(r(-7))\nprint(r(7))\n'
            'print(r(9223372036854775807))\nprint(r(0))\n', stdout=b'0\n0\n0\n0\n0\n')
        # A dispatched method whose body instantiates a generic class is not itself generic.
        run('method-generic-call-site', 'class Box<T: Copyable> {\nvalue: T\ninit(value: move T) { this.value = move value }\n'
            'get() -> T { return copy this.value }\n}\nclass Holder {\nn: i64\ninit(n: i64) { this.n = n }\n'
            'total() -> i64 {\nconst b = Box<i64>(2)\nreturn this.n + b.get()\n}\n}\n'
            'const h = Holder(40)\nprint(h.total())\n', stdout=b'42\n')
        run('malformed', 'fn broken(\n', 1, b'source')
        missing = root / 'missing.xr'
        result = subprocess.run([args.driver, str(missing)], capture_output=True, timeout=15)
        assert result.returncode == 1 and not result.stdout and str(missing).encode() in result.stderr
        result = subprocess.run([args.driver], capture_output=True, timeout=15)
        assert result.returncode == 2 and not result.stdout and b'usage:' in result.stderr
    print('Source driver integration passed, including shared output')


if __name__ == '__main__':
    main()
