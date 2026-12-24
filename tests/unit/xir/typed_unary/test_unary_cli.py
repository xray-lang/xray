"""Negation and complement at every numeric width, and the operands they refuse."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from cli_programs import fixture_strings, programs  # noqa: E402

REFUSED = (
    ('bool', 'fn f(a:bool)->bool{return -a}\n'),
    ('float-complement', 'fn f(a:f64)->f64{return ~a}\n'),
    ('string', 'fn f(a:string)->string{return -a}\n'))


def main():
    fixture = fixture_strings(Path(__file__).with_name('unary_fixture.h'))
    with programs() as case:
        case.accept('unary', fixture['unary_source'], fixture['unary_expected'])
        for name, text in REFUSED:
            case.refuse(name, text, 'E0324: this operator does not take a value of this type')
        case.refuse('nullable', 'fn f(a:i8?)->i8?{return ~a}\n', 'E0379: this value may be null')


if __name__ == '__main__':
    main()
