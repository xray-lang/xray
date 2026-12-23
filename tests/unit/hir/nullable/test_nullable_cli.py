"""Nullable values: presence tests, defaults, nested layers, refusals and the unwrap failure."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from cli_programs import fixture_rows, fixture_strings, programs  # noqa: E402

FIXTURE = Path(__file__).with_name('nullable_fixture.h')
CALLBACK = b'const callback=layer(fn()->i64{return 7})\nprint(callback!=null,(callback!)())\n'


def main():
    fixture = fixture_strings(FIXTURE)
    # No backend holds a nullable function value yet. The program
    # nullable-callable-reject.xr records that refusal.
    source, expected = fixture['complete_source'], fixture['complete_expected']
    assert source.endswith(CALLBACK) and expected.endswith(b'true 7\n')
    with programs() as case:
        case.accept('complete', source.removesuffix(CALLBACK), expected.removesuffix(b'true 7\n'))
        for name in ('nullable_operators', 'nullable_contract_factory_lazy_trace'):
            case.accept(name, fixture[name+'_source'], fixture[name+'_expected'])
        for name in ('nullable_unwrap_panic', 'nullable_contract_triple_third_fault'):
            case.accept(name, fixture[name+'_source'], fixture[name+'_expected'],
                        panic=b'E0413: null value unwrapped at ')
        for name, text, reason in fixture_rows(FIXTURE, 'nullable_refusals'):
            case.refuse(name, text, reason)


if __name__ == '__main__':
    main()
