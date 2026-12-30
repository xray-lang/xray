"""Build and execute the checked C package through the normal product commands."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile

from test_native_package_source_contract import CALL, FUNCTION, NATIVE_C, declaration, write_package


def native_main_probe():
    if sys.platform == 'darwin':
        return (b'#include <stdint.h>\nint pthread_main_np(void);\n'
                b'int64_t fixture_double(int64_t value) { return pthread_main_np() ? value * 2 : -1; }\n')
    if sys.platform.startswith('linux'):
        return (b'#include <stdint.h>\n#include <sys/syscall.h>\n#include <unistd.h>\n'
                b'extern long syscall(long, ...);\n'
                b'int64_t fixture_double(int64_t value) { return syscall(SYS_gettid) == getpid() ? value * 2 : -1; }\n')
    return NATIVE_C


def run(*args):
    # The Xray diagnostic is UTF-8 and can include local-code-page MSVC output.
    result = subprocess.run(args, capture_output=True, timeout=30)
    text = [stream.decode('utf-8', errors='backslashreplace').replace('\r\n', '\n')
            for stream in (result.stdout, result.stderr)]
    return subprocess.CompletedProcess(args, result.returncode, *text)


def main():
    xray = str(Path(sys.argv[1]).resolve())
    compiler = ['--cc', sys.argv[2]] if len(sys.argv) > 2 else []
    with tempfile.TemporaryDirectory(prefix='xray-package-aot-') as directory:
        root = Path(directory)
        entry = root / 'main.xr'
        result_path = root / ('scalar.exe' if os.name == 'nt' else 'scalar')
        write_package(root, native_main_probe())
        generated = root / 'main.c'
        for modifier, call in [('', 'xrt_package_call_i64'),
                               (' blocks', 'xrt_package_call_blocking_i64')]:
            entry.write_text('@entry(main)\n\n' + declaration('main safe ', FUNCTION + modifier) +
                             f'main fn main_work() {{ assert(Task.isMain()); {CALL}}}\n'
                             'go(main) main_work()\n', encoding='utf-8')
            result = run(xray, 'build', '-c', '-o', str(generated), str(entry))
            assert result.returncode == 0, result.stdout + result.stderr
            assert f'{call}(xrp_call_' in generated.read_text(encoding='utf-8')
            result = run(xray, 'build', *compiler, '-o', str(result_path), str(entry))
            assert result.returncode == 0, result.stdout + result.stderr
            result = run(str(result_path))
            assert result.returncode == 0 and result.stdout == '42\n', result.stdout + result.stderr
        result = run(xray, 'run', str(entry))
        assert result.returncode != 0 and 'native package VM policy' in result.stderr

        published = result_path.read_bytes()
        for source in [b'int unrelated(void) { return 42; }\n',
                       b'unsigned fixture_double(unsigned value) { return value; }\n']:
            write_package(root, source)
            result = run(xray, 'build', *compiler, '-o', str(result_path), str(entry))
            assert result.returncode != 0 and 'native compile failed' in result.stderr, result.stdout + result.stderr
            assert result_path.read_bytes() == published

        (root / 'fixture.c').write_bytes(NATIVE_C)
        result = run(xray, 'build', *compiler, '-o', str(result_path), str(entry))
        assert result.returncode != 0 and 'E-NATIVE-HASH-MISMATCH' in result.stderr, result.stdout + result.stderr
        assert result_path.read_bytes() == published


if __name__ == '__main__':
    main()
