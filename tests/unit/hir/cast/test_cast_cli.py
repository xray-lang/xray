"""Explicit numeric and text conversions at every width, their refusals and range failures."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from cli_programs import ROOT, fixture_rows, fixture_strings, programs  # noqa: E402

FIXTURE = Path(__file__).with_name('cast_fixture.h')
ALL = b'x as i8,x as i16,x as i32,x as i64,x as u8,x as u16,x as u32,x as u64,x as f32,x as f64'


def supported_float_casts(source, expected):
    """A float converts to i64 and to the other float type. No backend takes the
    other targets yet: float-narrowing-reject.xr and f64-same-width-unsupported.xr
    record those refusals."""
    for name, other in ((b'f32', b'f64'), (b'f64', b'f32')):
        call = b'print("'+name+b'",'
        row = name+b' 5 5 5 5 5 5 5 5 5.75 5.75\n'
        assert source.count(call+ALL) == 1 and expected.count(row) == 1
        source = source.replace(call+ALL, call+b'x as i64,x as '+other)
        expected = expected.replace(row, name+b' 5 5.75\n')
    return source, expected


def main():
    fixture = fixture_strings(FIXTURE)
    with programs() as case:
        case.accept('cast', *supported_float_casts(fixture['cast_source'], fixture['cast_expected']))
        for name, text, reason in fixture_rows(FIXTURE, 'cast_refusals'):
            case.refuse(name, text, reason)
        case.refuse('numeric-as', ROOT/'tests/regression/03_operators/0006_as_numeric_cast.xr',
                    'numeric cast requires a concrete nonnullable numeric target')
        for name, text in fixture_rows(FIXTURE, 'cast_panics'):
            case.accept('panic-'+name, text, b'', panic=b'E0422: numeric conversion is out of range')


if __name__ == '__main__':
    main()
