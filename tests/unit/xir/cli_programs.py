"""Run whole programs through every product of the command line.

Each front-end test owns its programs and hands them to this driver, which takes
them through check, run, generated C and a native executable.
"""
from contextlib import contextmanager
from pathlib import Path
import argparse
import ast
import os
import re
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT/'scripts'))
from xray_process import run_child  # noqa: E402

_LITERALS = r'(?:"(?:\\.|[^"\\])*"\s*)+'


def c_string(text):
    """The bytes of adjacent C string literals."""
    return b''.join(ast.literal_eval(token).encode('latin1')
                    for token in re.findall(r'"(?:\\.|[^"\\])*"', text))


def fixture_strings(path):
    """Every `name[] = "..."` of a fixture header that a C test shares."""
    text = path.read_text(encoding='utf-8')
    return {name: c_string(body) for name, body in
            re.findall(r'\b(\w+)\[\]\s*=\s*(' + _LITERALS + ');', text, re.S)}


def fixture_rows(path, table):
    """The leading string columns of each row of a fixture table."""
    text = path.read_text(encoding='utf-8').split(table + '[]', 1)[1].split('\n};', 1)[0]
    rows = [[c_string(cell) for cell in re.findall(_LITERALS, row)]
            for row in re.findall(r'^\s*\{(".*)\},$', text, re.M)]
    assert rows, table
    return [(row[0].decode('ascii'), *row[1:]) for row in rows]


class Programs:
    def __init__(self, binary, directory):
        self.binary, self.directory = binary, directory

    def _run(self, label, command, expected, code=0, message=b''):
        with tempfile.TemporaryFile() as stdout, tempfile.TemporaryFile() as stderr:
            actual = run_child(list(map(str, command)), cwd=self.directory,
                               env=dict(os.environ, NO_COLOR='1'), stdout=stdout, stderr=stderr, timeout=120)
            stdout.seek(0)
            stderr.seek(0)
            output, errors = stdout.read(), stderr.read()
        assert (actual, output) == (code, expected), (label, actual, output, errors)
        assert message in errors if message else not errors, (label, errors)

    def _source(self, name, text):
        source = self.directory/(name+'.xr')
        source.write_bytes(text if isinstance(text, bytes) else text.encode('utf-8'))
        return source

    def accept(self, name, text, expected, panic=b''):
        """The same output from the VM and the native program. A panic also ends both."""
        source = self._source(name, text)
        generated, native = source.with_suffix('.c'), source.with_suffix('.exe')
        end = dict(code=1, message=panic) if panic else {}
        self._run(name+' check', [self.binary, 'check', source], b'')
        self._run(name+' vm', [self.binary, 'run', source], expected, **end)
        self._run(name+' c', [self.binary, 'build', source, '-c', '-o', generated],
                  f'Generated: {generated}\n'.encode())
        # A statement expression is a GNU extension that MSVC does not have.
        assert b'({' not in generated.read_bytes(), name
        self._run(name+' build', [self.binary, 'build', source, '-o', native], f'Built: {native}\n'.encode())
        self._run(name+' native', [native], expected, **end)

    def refuse(self, name, text, reason):
        source = text if isinstance(text, Path) else self._source(name, text)
        reason = reason if isinstance(reason, bytes) else reason.encode()
        self._run(name, [self.binary, 'check', source], b'', 1, reason)


@contextmanager
def programs():
    parser = argparse.ArgumentParser(description=sys.modules['__main__'].__doc__)
    parser.add_argument('--binary', type=Path, required=True)
    binary = parser.parse_args().binary.resolve()
    with tempfile.TemporaryDirectory(prefix='xray-hir-') as temporary:
        yield Programs(binary, Path(temporary).resolve())
    print('PASS')
