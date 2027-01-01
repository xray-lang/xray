"""VM admission uses the checked project's exact host policy before guest code."""

import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from test_native_package_source_contract import CALL, FUNCTION, NATIVE_C, declaration, write_package


MAIN_TASK = '@entry(main)\n\n' + declaration('main ', FUNCTION + ' blocks') + '''main fn invoke(value: i64) -> i64 {
    assert(Task.isMain())
    unsafe { return fixture_double(value) }
}
main fn run() {
    const task = go(main) invoke(-21)
    print(await task)
}
run()
'''

# The check of loans reads every function, and a foreign one has no body to read.
LENT_VIEW = '@entry(main)\n\nimport os\n\n' + declaration('main ', FUNCTION + ' blocks') + '''
main fn first(part: Slice<i64>) -> i64 {
    unsafe { return fixture_double(part[0]) }
}
const values = [-21, os.pid()]
print(first(values[:]))
'''

HOSTED_C = b'''#include <stdint.h>
int64_t fixture_double(int64_t value) {
#if __STDC_HOSTED__
    const int64_t factor = 2;
#else
    const int64_t factor = 3;
#endif
    return value < INT64_MIN / factor || value > INT64_MAX / factor ? value : value * factor;
}
'''

MSVC_LEAF_C = b'''static int64_t fixture_double(int64_t value) {
    return value < INT64_MIN / 2 || value > INT64_MAX / 2 ? value : value * 2;
}
'''


def run(argv, env=None):
    return subprocess.run(argv, capture_output=True, encoding='utf-8', timeout=30, env=env, errors="strict")


def write_bridge(bridge, source):
    bridge.write_bytes(b'#include <stdint.h>\n'
                       b'static int64_t fixture_double(int64_t);\n'
                       b'int64_t xrp_call_fixture_double(int64_t value) { return fixture_double(value); }\n'
                       + source)


def write_image_package(root, c_source, sdk, *, image_source=None, target_vm=None,
                        audit_mode='shipping', unit='fixture'):
    write_package(root, c_source, vm='unsupported' if target_vm else 'verified-dynamic',
                  host='aarch64-apple-darwin' if target_vm else None, target_vm=target_vm,
                  audit_mode=audit_mode)
    bridge = root / 'bridge.c'
    obj = root / 'package.o'
    image = root / 'package.bundle'
    write_bridge(bridge, c_source if image_source is None else image_source)
    clang = ['/usr/bin/clang', '-isysroot', sdk, '-arch', 'arm64']
    compiler_env = {'PATH': '/usr/bin:/bin', 'TMPDIR': str(root)}
    result = run(clang + ['-std=c11', '-Wall', '-Wextra', '-Werror', '-pedantic',
                  '-O3', '-ffp-contract=off', '-fPIC', '-fno-stack-protector',
                  '-fno-unwind-tables', '-fno-asynchronous-unwind-tables', '-fno-gnu-inline-asm',
                  '-nostdinc', '-ibuiltininc', '-MD', '-MF', str(root / 'bundle.d'),
                  '-c', str(bridge), '-o', str(obj)], env=compiler_env)
    assert result.returncode == 0, result.stderr
    result = run(clang + ['-nostdlib', '-bundle',
                  '-Wl,-no_compact_unwind', '-Wl,-no_fixup_chains', '-Wl,-no_uuid',
                  str(obj), '-lSystem', '-o', str(image)], env=compiler_env)
    assert result.returncode == 0, result.stderr
    write_verified_unit(root, image, unit)


def write_verified_unit(root, image, unit):
    fingerprint = hashlib.sha256(image.read_bytes()).hexdigest()
    with (root / 'xray.toml').open('a', encoding='utf-8') as manifest:
        manifest.write(f'''
[[native.unit]]
name = "verified-image"
kind = "dynamic-library"
sources = ["{image.name}"]
source_hashes = ["{fingerprint}"]
optimization = "release"
visibility = "default"
warnings = "strict"
output = "verified{image.suffix}"
purpose = "checked VM scalar bridge"

[[native.symbol]]
xray = "fixture_double"
native = "fixture_double"
kind = "function"
calling_convention = "c"
unit = "{unit}"

[native.symbol.contract]
params = [{{ index = 0, access = "read", nullable = false, length_from = -1, escape = "noescape", ownership = "value", output = "none", descriptor_rebind = false, may_relocate = false, may_shorten = false, invalidates_views = false }}]
return = {{ ownership = "value", nullable = false, validity = "i64" }}
effects = ["foreign"]
callbacks = []
failure = "none"
allocation = "none"
blocking = "never"
suspend = "never"
io = "none"
sync = "none"
panic = "never"
error = "none"
''')


def check_image_admission(xray, root, entry):
    discovery = run(['/usr/bin/xcrun', '--sdk', 'macosx', '--show-sdk-path'],
                    env={'PATH': '/usr/bin:/bin'})
    assert discovery.returncode == 0 and discovery.stdout.strip(), discovery.stderr
    sdk = discovery.stdout.strip()
    write_image_package(root, HOSTED_C, sdk)
    untrusted_env = dict(os.environ, DEVELOPER_DIR=str(root / 'missing-toolchain'),
                         SDKROOT=str(root / 'missing-sdk'), TMPDIR=str(root / 'ignored-tmp'))
    result = run([xray, 'run', str(entry)], env=untrusted_env)
    assert result.returncode == 0 and result.stdout == '-42\n' and not result.stderr, (
        result.stdout + result.stderr)
    program = root / 'native-product'
    result = run([xray, 'build', str(entry), '-o', str(program)], env=untrusted_env)
    assert result.returncode == 0, result.stderr
    result = run([str(program)])
    assert result.returncode == 0 and result.stdout == '-42\n' and not result.stderr, (
        result.stdout + result.stderr)
    write_image_package(root, HOSTED_C, sdk, target_vm='verified-dynamic')
    result = run([xray, 'run', str(entry)])
    assert result.returncode == 0 and result.stdout == '-42\n' and not result.stderr, (
        result.stdout + result.stderr)

    entry.write_text(declaration('safe ') + 'print(19)\n' + CALL, encoding='utf-8')
    for mode, unit in [('exploratory', 'fixture'), ('shipping', 'verified-image')]:
        write_image_package(root, HOSTED_C, sdk, audit_mode=mode, unit=unit)
        result = run([xray, 'run', str(entry)])
        assert result.returncode != 0 and not result.stdout, result.stdout + result.stderr
        assert 'a foreign declaration of this form is not supported' in result.stderr, result.stderr

    include = root / 'undeclared.h'
    include.write_text('#define FACTOR 2\n', encoding='utf-8')
    other_header = f'#include "{include}"\n'.encode() + NATIVE_C.replace(b'* 2', b'* FACTOR')
    mutable_image = NATIVE_C.replace(b'int64_t fixture_double',
                                     b'static volatile int64_t bias = 3;\nint64_t fixture_double')
    mutable_image = mutable_image.replace(b'value * 2', b'value * 2 + bias')
    startup_image = NATIVE_C + b'\n__attribute__((constructor)) static void start(void) { __builtin_trap(); }\n'
    for c_source, image_source, expected in [
            (NATIVE_C, NATIVE_C.replace(b'* 2', b'* 3'),
             'package VM image differs from the verified typed C build'),
            (other_header, None, 'package VM compiler used undeclared inputs'),
            (mutable_image, None, 'package VM image requires immutable scalar text'),
            (startup_image, None, 'package VM image requires immutable scalar text')]:
        write_image_package(root, c_source, sdk, image_source=image_source)
        result = run([xray, 'run', str(entry)])
        assert result.returncode != 0 and not result.stdout, result.stdout + result.stderr
        assert expected in result.stderr, result.stderr
        result = run([xray, 'build', str(entry), '-o', str(root / 'wrong-native-product')])
        assert result.returncode != 0 and expected in result.stderr, result.stdout + result.stderr


def write_msvc_image(root, source, *, image_source=None):
    write_package(root, source, vm='verified-dynamic', audit_mode='shipping')
    vc = Path(os.environ['VCToolsInstallDir']).resolve(strict=True)
    kit = Path(os.environ['WindowsSdkDir']).resolve(strict=True)
    sdk_version = os.environ['WindowsSDKVersion'].rstrip('\\/')
    bridge = root / 'fixture-bridge.c'
    obj = root / 'fixture-bridge.obj'
    image = root / 'package.dll'
    write_bridge(bridge, source if image_source is None else image_source)
    tools = vc / 'bin' / 'Hostx64' / 'x64'
    environment = {'SystemRoot': os.environ['SystemRoot'], 'VSLANG': '1033', 'TEMP': str(root), 'TMP': str(root)}
    result = run([str(tools / 'cl.exe'), '/TC', '/std:c11', '/utf-8', '/W4', '/WX', '/O2', '/X', '/Zl', '/c',
                  '/I', str(vc / 'include'), '/I', str(kit / 'Include' / sdk_version / 'ucrt'),
                  '/sourceDependencies', str(root / 'fixture-deps.json'), f'/Fo{obj}', str(bridge)], env=environment)
    assert result.returncode == 0, result.stdout + result.stderr
    result = run([str(tools / 'link.exe'), '/DLL', '/MACHINE:X64', '/NODEFAULTLIB', '/MANIFEST:NO', '/INCREMENTAL:NO',
                  '/FIXED:NO', '/DYNAMICBASE', '/Brepro', '/WX', '/EXPORT:xrp_call_fixture_double', '/NOENTRY',
                  f'/OUT:{image}', str(obj)], env=environment)
    assert result.returncode == 0, result.stdout + result.stderr
    write_verified_unit(root, image, 'fixture')
    return image


def check_msvc_image_admission(xray, root, entry):
    image = write_msvc_image(root, MSVC_LEAF_C)
    product = root / 'native-product.exe'
    environment = dict(os.environ, CL='/invalid-xray-option', _CL_='/invalid-xray-option',
                       LINK='/invalid-xray-option', INCLUDE=str(root), LIB=str(root))
    result = run([xray, 'run', str(entry)], env=environment)
    assert result.returncode == 0 and result.stdout == '-42\n' and not result.stderr, result.stdout + result.stderr
    result = run([xray, 'build', str(entry), '-o', str(product)], env=environment)
    assert result.returncode == 0, result.stdout + result.stderr
    result = run([str(product)])
    assert result.returncode == 0 and result.stdout == '-42\n' and not result.stderr, result.stdout + result.stderr

    def refused(expected):
        rejected = root / 'unexpected-product.exe'
        for command in ([xray, 'run', str(entry)], [xray, 'build', str(entry), '-o', str(rejected)]):
            result = run(command, env=environment)
            assert result.returncode != 0 and not result.stdout and expected in result.stderr, (
                result.stdout + result.stderr)
        assert not rejected.exists()

    audited = image.read_bytes()
    changed = audited + b'\x00'
    image.write_bytes(changed)
    expected_hash = hashlib.sha256(audited).hexdigest()
    actual_hash = hashlib.sha256(changed).hexdigest()
    refused(f'E-NATIVE-HASH-MISMATCH: {image.name} differs from audited hash '
            f'(expected {expected_hash}, actual {actual_hash})')
    different = MSVC_LEAF_C.replace(b'/ 2', b'/ 3').replace(b'* 2', b'* 3')
    write_msvc_image(root, MSVC_LEAF_C, image_source=different)
    refused('package VM image differs from the verified typed C build')
    header = root / 'undeclared.h'
    header.write_text('#define SCALE 2\n', encoding='utf-8')
    undeclared = f'#include "{header.as_posix()}"\n'.encode() + MSVC_LEAF_C.replace(b'* 2', b'* SCALE')
    write_msvc_image(root, undeclared)
    refused('package VM compiler used undeclared inputs')


def main():
    xray = str(Path(sys.argv[1]).resolve())
    host = sys.argv[2]
    if host == '--msvc-products':
        with tempfile.TemporaryDirectory(prefix='xray-package-msvc-') as directory:
            root = Path(directory)
            entry = root / 'main.xr'
            entry.write_text(MAIN_TASK, encoding='utf-8')
            check_msvc_image_admission(xray, root, entry)
        return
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
                                   encoding='utf-8', timeout=30, errors="strict")
            assert check.returncode == 0, check.stderr
            result = subprocess.run([xray, 'run', str(entry)], capture_output=True,
                                    encoding='utf-8', timeout=30, errors="strict")
            assert result.returncode != 0 and not result.stdout, result.stdout + result.stderr
            assert result.stderr and expected in result.stderr.splitlines()[0], result.stderr

        entry.write_text(declaration('safe ') + 'print(19)\n', encoding='utf-8')
        write_package(root, NATIVE_C)
        result = subprocess.run([xray, 'run', str(entry)], capture_output=True,
                                encoding='utf-8', timeout=30, errors="strict")
        assert result.returncode == 0 and result.stdout == '19\n', result.stdout + result.stderr

        write_package(root, NATIVE_C, vm='verified-dynamic')
        direct = '@entry(main)\n' + declaration('main ', FUNCTION + ' blocks') + 'unsafe { print(fixture_double(-21)) }\n'
        for source in (direct, MAIN_TASK, LENT_VIEW):
            entry.write_text(source, encoding='utf-8')
            result = subprocess.run([checked_driver, str(entry)], capture_output=True,
                                    encoding='utf-8', timeout=30, errors="strict")
            assert result.returncode == 0 and result.stdout == '-42\n' and not result.stderr, (
                result.stdout + result.stderr)
        if host == 'aarch64-apple-darwin':
            check_image_admission(xray, root, entry)


if __name__ == '__main__':
    main()
