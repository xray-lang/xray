"""Compile public-only C/C++ clients against fresh C implementation objects."""
from pathlib import Path
import argparse
import json
import os
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.artifacts import attempt_folder, run_attempt


def run(argv, work):
    print('$ ' + json.dumps([str(item) for item in argv]), flush=True)
    result = subprocess.run([str(item) for item in argv], cwd=work, capture_output=True, timeout=30)
    for output in (result.stdout, result.stderr):
        if output:
            print(output.decode('utf-8', errors='replace'), end='', flush=True)
    if result.returncode:
        raise RuntimeError(f'command exited {result.returncode}')
    return result.stdout, result.stderr


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--compiler', required=True, type=Path)
    parser.add_argument('--kind', required=True, choices=['msvc', 'gnu'])
    parser.add_argument('--source', required=True, type=Path)
    parser.add_argument('--work', required=True, type=Path)
    args = parser.parse_args()
    source = args.source.resolve()
    args.work.mkdir(parents=True, exist_ok=True)
    work = attempt_folder('managed-public-', args.work).resolve()
    runtime_sources = [source / 'src/base/xtarget_data_layout.c']
    runtime_sources.extend(source / 'src/runtime/native' / (name + '.c')
                           for name in ('xnative_managed', 'xnative_managed_root', 'xnative_place', 'xnative_status'))

    def compile_file(path, name, private=False, cpp=False):
        obj = work / (name + ('.obj' if args.kind == 'msvc' else '.o'))
        includes = [source / 'include'] + ([source / 'src'] if private else [])
        if args.kind == 'msvc':
            flags = ['/nologo', '/W4', '/WX', '/utf-8', '/TP', '/std:c++17'] if cpp else [
                '/nologo', '/W4', '/WX', '/utf-8', '/TC', '/std:c11']
            if not cpp and args.compiler.stem.lower() != 'clang-cl':
                flags.append('/experimental:c11atomics')
            if private:
                flags.extend(['/D_CRT_SECURE_NO_WARNINGS', '/D_CRT_NONSTDC_NO_WARNINGS'])
            command = [args.compiler, *flags, *['/I' + str(p) for p in includes], '/c', path, '/Fo' + str(obj)]
        else:
            command = [args.compiler, '-x', 'c++' if cpp else 'c', '-std=c++17' if cpp else '-std=c11',
                       '-Wall', '-Wextra', '-Werror', '-pedantic', '-D_POSIX_C_SOURCE=200809L',
                       *['-I' + str(p) for p in includes], '-c', path, '-o', obj]
        run(command, work)
        return obj

    def link_and_run(name, client, runtime_objects):
        product = work / (name + ('.exe' if os.name == 'nt' else ''))
        command = [args.compiler, '/nologo', client, *runtime_objects, '/Fe' + str(product)] if args.kind == 'msvc' else [
            args.compiler, client, *runtime_objects, '-pthread', '-o', product]
        run(command, work)
        return run([product], work)

    # POSIX lock helpers have internal linkage in an amalgamation. Include their
    # implementation first so its feature macros also precede system headers.
    if os.name != 'nt':
        runtime_sources.insert(0, source / 'src/os/unix/thread_unix.c')
    objects = [compile_file(path, path.stem, private=True) for path in runtime_sources]
    clients = {}
    for name, cpp in [('managed_public_client', False), ('managed_public_cpp', True)]:
        path = source / 'tests/native_runtime' / (name + ('.cpp' if cpp else '.c'))
        client = compile_file(path, name, cpp=cpp)
        clients[name] = client, link_and_run(name, client, objects)
    amalg = work / 'managed_amalg.c'
    amalg.write_text('#define xray_amalg_c 1\n' + ''.join(
        '#include ' + json.dumps(path.as_posix()) + '\n' for path in runtime_sources), encoding='ascii')
    amalg_object = compile_file(amalg, 'managed_amalg', private=True)
    for name, (client, expected) in clients.items():
        actual = link_and_run(name + '-amalgamated', client, [amalg_object])
        if actual != expected:
            raise AssertionError(f'{name}: separate and amalgamated client output differs: {expected!r} != {actual!r}')
    print('public-only C11 and opaque C++ clients match across separate and amalgamated implementations', flush=True)


if __name__ == '__main__':
    raise SystemExit(run_attempt(main))
