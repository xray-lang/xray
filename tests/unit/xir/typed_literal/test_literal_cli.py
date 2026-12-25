"""Numeric literals: exact contextual types, compile-time tuples and their refusals."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from cli_programs import ROOT, programs  # noqa: E402

CONSTANTS = r'''import math
fn trunc(value:f64)->i64{return math.trunc(value) as i64}
fn down(value:f64)->i64{return math.floor(value) as i64}
fn up(value:f64)->i64{return math.ceil(value) as i64}
fn round(value:f64)->i64{return math.round(value) as i64}
fn constants()->(i16,i16,i16,i16){return (2,3,5,7)}
fn nested()->((i8,i16),string){var value:((i8,i16),string)=((1,2),"x");value=((7,300),"é😀\0");return value}
fn label()->string{return "A\0é"}
fn echo<T>(value:move T)->(T,string){return (move value,label())}
print(comptime trunc(-2.5),comptime down(-2.5),comptime up(-2.5),comptime round(-2.5))
fn widths(){
    const (a,b,c,d)=comptime constants()
    print(a,b,c,d,(a as i64)+(b as i64)*10+(c as i64)*100+(d as i64)*1000)
}
widths()
const tuple=comptime nested();print(tuple[0][0],tuple[0][1],tuple[1])
const pair=comptime echo<i8>(7);print(pair[0],pair[1])
'''
CONSTANTS_OUTPUT = '-2 -3 -2 -3\n2 3 5 7 7532\n7 300 é😀\0\n7 A\0é\n'

INEXACT = 'integer literal is not exactly representable in its floating context'
OUTSIDE = 'E0352: this number does not fit the type it must have here'


def main():
    with programs() as case:
        case.accept('constants', CONSTANTS, CONSTANTS_OUTPUT.encode())
        case.refuse('f64-inexact', 'const value: f64 = 9007199254740993\nprint(value)\n', INEXACT)
        case.refuse('f32-inexact', 'const value: f32 = 16777217\nprint(value)\n', INEXACT)
        case.refuse('nullable-f32-inexact', 'const value: f32? = 16777217\nprint(value)\n', INEXACT)
        case.refuse('pattern-f32-inexact',
                    'enum E{A{x:f32}}\nfn f(v:E)->i64{return match(v){E.A{x:16777217}=>1,E.A{}=>2,}}\n', INEXACT)
        case.refuse('pattern-u8-overflow',
                    'enum E{A{x:u8}}\nfn f(v:E)->i64{return match(v){E.A{x:0..256}=>1,E.A{}=>2,}}\n', OUTSIDE)
        for name, statement in (('i8', 'const value: i8 = 128'), ('i8-negative', 'const value: i8 = -129'),
                                ('u8', 'const value: u8 = 256'), ('u8-negative', 'const value: u8 = -1'),
                                ('u32', 'const value: u32 = 4294967296'),
                                ('array', 'const value: Array<u8> = [0, 256]'),
                                ('tuple', 'const value: (u8, u16) = (1, 65536)')):
            case.refuse('outside-'+name, statement+'\n', OUTSIDE)
        case.refuse('exceeds-u64', ROOT/'tests/compile_errors/type/integer_literal_exceeds_uint64.xr',
                    'integer literal exceeds u64 range')


if __name__ == '__main__':
    main()
