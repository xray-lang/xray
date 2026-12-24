"""A function value in a module binding: calls through it, and the calls refused."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from cli_programs import programs  # noqa: E402

ACCEPTED = (
    ('inferred', 'fn apply(callback:fn(i64)->i64)->i64{return callback(41)}\n'
     'const inferred=fn(value:i64){return value+1}\nprint(apply(inferred))\n'),
    ('module-state', 'var state:i64=1\nfn apply(callback:fn(i64)->i64)->i64{return callback(41)}\n'
     'const callback=fn(value:i64){return value+state}\nprint(apply(callback))\n'),
    ('returned-module-state', 'var state:i64=1\nfn step(value:i64)->i64{return value+state}\n'
     'fn pick()->fn(i64)->i64{return step}\nprint(pick()(41))\n'),
    ('inline', 'fn apply(callback:fn(i64)->i64)->i64{return callback(41)}\n'
     'print(apply(fn(value:i64)->i64{return value+1}))\n'),
    ('inline-module-state', 'var state:i64=1\nfn apply(callback:fn(i64)->i64)->i64{return callback(41)}\n'
     'print(apply(fn(value:i64)->i64{return value+state}))\n'),
    ('named', 'fn hold(callback:fn(i64)->i64)->i64{return 42}\n'
     'fn value(x:i64)->i64{return x+1}\nprint(hold(value))\n'))

REFUSED = (
    ('root-required', 'var state:i64=1\nfn rooted()->i64{return state}\nconst task=go rooted()\nprint(await task)\n',
     '`go` cannot start a function that uses module variables only the main program may use'),
    ('nosuspend-reference', 'fn use(callback:nosuspend fn(i64)->i64)->i64{return callback(41)}\n'
     'fn value(x:i64)->i64{return x+1}\nprint(use(value))\n', 'this function does not declare the promise its use here needs'),
    ('nosuspend-lambda', 'import time as Clock\nfn use(callback:nosuspend fn()->i64)->i64{return callback()}\n'
     'print(use(fn()->i64{Clock.sleep(1);return 42}))\n',
     'a nosuspend function must not suspend: the closure at line 3 -> `sleep`'),
    ('declared-errors', 'enum E{Bad}\nfn use(callback:fn()->i64)->i64{return callback()}\n'
     'print(use(fn() throws(E)->i64{throw E.Bad}))\n',
     'the function may throw an error that this place does not accept'))


def main():
    with programs() as case:
        for name, text in ACCEPTED:
            case.accept(name, text, b'42\n')
        for name, text, reason in REFUSED:
            case.refuse(name, text, reason)


if __name__ == '__main__':
    main()
