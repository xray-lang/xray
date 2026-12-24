"""Binary operators: the control flow demo, and operand types the operators refuse."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from cli_programs import ROOT, programs  # noqa: E402

REFUSED = (
    ('mixed-sign', 'fn f(a:i8,b:u8)->i8{return a+b}\n', 'integer signedness requires an explicit cast'),
    ('equality-types', 'fn f(a:i8,b:i64)->bool{return a==b}\n', 'E0352: `==` and `!=` need two values of one type'),
    ('string-sub', 'fn f(a:string,b:string)->string{return a-b}\n', 'E0324: operator is not defined for string operands'),
    ('float-rem', 'fn f(a:f32,b:f64)->f64{return a%b}\n', 'E0324: operator is not defined for floating operands'),
    ('integer-float', 'fn f(a:i64,b:f64)->f64{return a+b}\n',
     'E0324: this operator does not take values of these types'))


def main():
    demo = (ROOT/'demos/01-basics/control_flow.xr').read_text(encoding='utf-8')
    expected = (ROOT/'tests/smoke/expected/control_flow.txt').read_text(encoding='utf-8').encode()
    with programs() as case:
        case.accept('control-flow', demo.replace('\n', '\r\n'), expected)
        for name, text, reason in REFUSED:
            case.refuse(name, text, reason)


if __name__ == '__main__':
    main()
