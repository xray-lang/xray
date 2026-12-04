"""VM admission uses the checked project's exact host policy before guest code."""

from pathlib import Path
import subprocess
import sys
import tempfile

from test_native_package_source_contract import CALL, NATIVE_C, declaration, write_package


def main():
    xray = str(Path(sys.argv[1]).resolve())
    host = sys.argv[2]
    checked_driver = str(Path(sys.argv[3]).resolve())
    denied = f'native package VM policy for {host} is unsupported'
    missing = 'package C call has no verified VM binding'
    with tempfile.TemporaryDirectory(prefix='xray-package-vm-') as directory:
        root = Path(directory)
        entry = root / 'main.xr'
        for package_vm, target_vm, expected in [
                ('unsupported', None, denied),
                ('verified-dynamic', None, missing),
                ('verified-dynamic', 'unsupported', denied),
                ('unsupported', 'verified-dynamic', missing)]:
            entry.write_text(declaration('safe ') + 'print(19)\n' + CALL, encoding='utf-8')
            write_package(root, NATIVE_C, vm=package_vm,
                          host=host if target_vm else None, target_vm=target_vm)
            check = subprocess.run([xray, 'check', str(entry)], capture_output=True,
                                   encoding='utf-8', timeout=30)
            assert check.returncode == 0, check.stderr
            result = subprocess.run([xray, 'run', str(entry)], capture_output=True,
                                    encoding='utf-8', timeout=30)
            assert result.returncode != 0 and not result.stdout, result.stdout + result.stderr
            assert expected in result.stderr, result.stderr

        entry.write_text(declaration('safe ') + 'print(19)\n', encoding='utf-8')
        write_package(root, NATIVE_C)
        result = subprocess.run([xray, 'run', str(entry)], capture_output=True,
                                encoding='utf-8', timeout=30)
        assert result.returncode == 0 and result.stdout == '19\n', result.stdout + result.stderr

        write_package(root, NATIVE_C, vm='verified-dynamic')
        entry.write_text(declaration('main ') + '''fn invoke(value: i64) -> i64 {
    assert(Task.isMain())
    unsafe { return fixture_double(value) }
}
fn run() {
    const task = go(main) invoke(-21)
    print(await task)
}
run()
''', encoding='utf-8')
        result = subprocess.run([checked_driver, str(entry)], capture_output=True,
                                encoding='utf-8', timeout=30)
        assert result.returncode == 0 and result.stdout == '-42\n' and not result.stderr, (
            result.stdout + result.stderr)


if __name__ == '__main__':
    main()
