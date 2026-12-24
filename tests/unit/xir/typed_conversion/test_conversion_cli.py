"""Contextual conversions of numbers, nullables, tuples and callables, and their refusals."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from cli_programs import ROOT, programs  # noqa: E402

CONTEXTUAL = r'''fn apply(callback:fn(i64)->i64)->i64{return callback(41)}
fn answer()->i64{
 const narrow:i8=7;const wide:i64=narrow;const lifted:i64?=wide
 const pair:(i64,i64?)=(narrow,lifted);const branch:i64=true?narrow:wide
 const callback:fn(i64)->i64=fn(value:i64)->i64{return value+1}
 return pair[0]+branch+callback(27)+(lifted!-7)
}
const inferred=fn(value:i64){return value+1}
print(answer(),apply(inferred),apply(fn(value:i64)->i64{return value+1}))
print("cv\0中")
'''


def main():
    with programs() as case:
        # Windows sources often end their lines with CRLF.
        case.accept('contextual', CONTEXTUAL.replace('\n', '\r\n'), '42 42 42\ncv\0中\n'.encode())
        case.refuse('implicit-conversion',
                    ROOT/'tests/compile_errors/type/133_implicit_numeric_conversion_rejected.xr',
                    'usize type is not yet supported by the compiler')
        case.refuse('error-proof', 'const value:Error=42\n', 'Error conversion requires an enum proof')
        case.refuse('narrowing', 'fn narrow(value:i64)->i8{return value}\n',
                    'E0352: this value has another type than this place needs')
        case.refuse('nullable', 'fn unwrap(value:i64?)->i64{return value}\n',
                    'E0352: this value may be null, and this place does not take null')


if __name__ == '__main__':
    main()
