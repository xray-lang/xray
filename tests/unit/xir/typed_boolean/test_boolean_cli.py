"""Run the complete boolean fixture and preserve its rejection frontier."""
from pathlib import Path
import argparse
import ast
import json
import os
import re
import sys
import tempfile


def boolean_sources(root):
    text = (root/'tests/unit/xir/typed_boolean/boolean_fixture.h').read_text(encoding='utf-8')
    result = {}
    for name in ('boolean_source', 'boolean_expected'):
        match = re.search(r'\b'+name+r'\[\]\s*=\s*((?:"(?:\\.|[^"\\])*"\s*)+);', text, re.S)
        assert match, name
        result[name] = b''.join(ast.literal_eval(token).encode('latin1')
                                for token in re.findall(r'"(?:\\.|[^"\\])*"', match[1]))
    return result


def boolean_refusal_sources(root):
    text = (root/'tests/unit/xir/typed_boolean/boolean_fixture.h').read_text(encoding='utf-8')
    pattern = r'\{"([^"]+)",("(?:\\.|[^"\\])*"),("(?:\\.|[^"\\])*"),XR_SOURCE_[A-Z_]+\}'
    return [(name, ast.literal_eval(source), ast.literal_eval(message))
            for name, source, message in re.findall(pattern, text)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root', type=Path, required=True)
    parser.add_argument('--binary', type=Path, required=True)
    parser.add_argument('--evidence', type=Path)
    args = parser.parse_args()
    root, binary = args.root.resolve(), args.binary.resolve()
    sys.path.insert(0, str(root/'scripts'))
    from xray_process import run_child
    values = boolean_sources(root)
    evidence = args.evidence.resolve() if args.evidence else None
    if evidence:
        evidence.mkdir(parents=True, exist_ok=False)
    environment = dict(os.environ, NO_COLOR='1', PYTHONDONTWRITEBYTECODE='1')
    records = []
    with tempfile.TemporaryDirectory(prefix='xray-hir-boolean-') as temporary:
        directory = Path(temporary)

        def run(label, command, expected=b'', refusal=None):
            with tempfile.TemporaryFile() as stdout, tempfile.TemporaryFile() as stderr:
                code = run_child(list(map(str, command)), cwd=directory, env=environment,
                                 stdout=stdout, stderr=stderr, timeout=120)
                stdout.seek(0); actual = stdout.read(); stderr.seek(0); errors = stderr.read()
            records.append(dict(label=label, command=list(map(str, command)), exit=code))
            if evidence:
                (evidence/(label+'.stdout')).write_bytes(actual)
                (evidence/(label+'.stderr')).write_bytes(errors)
                (evidence/'commands.json').write_text(json.dumps(records, indent=2)+'\n', encoding="utf-8")
            assert (code, actual) == (1 if refusal else 0, expected), (label, code, actual, errors)
            assert refusal.encode() in errors if refusal else not errors, (label, errors)

        source = directory/'boolean.xr'; source.write_bytes(values['boolean_source'])
        run('check', [binary, 'check', source])
        run('vm', [binary, 'run', source], values['boolean_expected'])
        generated = directory/'boolean.c'
        run('c', [binary, 'build', source, '-c', '-o', generated], ('Generated: '+str(generated)+'\n').encode())
        assert generated.is_file() and b'({' not in generated.read_bytes()
        native = directory/'boolean.exe'
        run('build', [binary, 'build', source, '-o', native], ('Built: '+str(native)+'\n').encode())
        run('native', [native], values['boolean_expected'])
        if evidence:
            for path in (source, generated, native):
                (evidence/path.name).write_bytes(path.read_bytes())
        for name, text, reason in boolean_refusal_sources(root):
            source = directory/(name+'.xr');source.write_text(text, encoding='utf-8')
            run(name, [binary, 'check', source], refusal=reason)
    print('Boolean HIR: short-circuit effects and nullable facts through CLI VM/C/native with original refusals PASS')


if __name__ == '__main__':
    main()
