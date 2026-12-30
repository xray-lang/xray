"""Check source-owned C contracts through the product project authority."""

import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile


MANIFEST = '''[project]
name = "native-source-contract"
main = "main.xr"

[native]
name = "scalar-fixture"
version = "1.0.0"
license = "MIT"
source = "local"
audit_mode = "{audit_mode}"
vm = "{vm}"

[[native.unit]]
name = "fixture"
kind = "c"
sources = ["fixture.c"]
source_hashes = ["{digest}"]
c_standard = "c11"
optimization = "release"
visibility = "default"
warnings = "strict"
output = "fixture.obj"
purpose = "scalar contract fixture"
'''
NATIVE_C = (Path(__file__).resolve().parents[2] / 'fixtures/lir_cli/native_package/fixture.c').read_bytes()
FUNCTION = 'fn fixture_double(value: i64) -> i64'
CALL = 'print(fixture_double(21))\n'


def declaration(qualifiers='', function=FUNCTION):
    return f'unsafe extern "C" {{ {qualifiers}{function} }}\n'


def check(xray, root, source, diagnostic=''):
    entry = root / 'main.xr'
    entry.write_text(source, encoding='utf-8')
    result = subprocess.run([xray, 'check', str(entry)], capture_output=True,
                            encoding='utf-8', timeout=30, errors="strict")
    assert (result.returncode == 0) == (not diagnostic), result.stderr
    assert diagnostic in result.stderr, result.stderr


def write_package(root, source, *, vm='unsupported', host=None, target_vm=None,
                  audit_mode='exploratory'):
    (root / 'fixture.c').write_bytes(source)
    manifest = MANIFEST.format(digest=hashlib.sha256(source).hexdigest(), vm=vm, audit_mode=audit_mode)
    if host:
        manifest += f'\n[native.target."{host}"]\nprofile = "release"\nvm = "{target_vm}"\n'
    (root / 'xray.toml').write_text(manifest, encoding='utf-8')


def main():
    xray = str(Path(sys.argv[1]).resolve())
    with tempfile.TemporaryDirectory(prefix='xray-native-source-') as directory:
        root = Path(directory)
        check(xray, root, declaration('safe ') + CALL,
              "this foreign function belongs to the native package of another project")
        write_package(root, NATIVE_C)
        check(xray, root, declaration('safe ') + CALL)
        check(xray, root, declaration() + f'unsafe {{ {CALL}}}\n')
        check(xray, root, '@entry(main)\n' + declaration('main safe ') + CALL)
        check(xray, root, declaration() + CALL, "call to unsafe function 'fixture_double' requires an unsafe block")
        check(xray, root, declaration('safe ') + 'go fixture_double(21)\n',
              'foreign declaration requires a direct call')
        check(xray, root, declaration('main safe ') + CALL,
              "`fixture_double` runs only on the main thread, and the code here can run on any thread; "
              "write '@entry(main)' at the top of the file")
        check(xray, root, declaration('main safe ') + f'fn work() {{ {CALL}}}\n',
              "declare `work` as 'main fn'")
        check(xray, root, declaration('safe ', FUNCTION + ' blocks') + CALL)
        check(xray, root, declaration('safe ', FUNCTION + ' reenters') + CALL,
              'foreign reentry requires a verified callback bridge')
        check(xray, root, declaration('safe ', 'fn fixture_double(value: Ptr<u8>) -> i64'),
              'foreign declaration requires the C signature')
        check(xray, root, f'extern "C" {{ {FUNCTION} }}\n', 'foreign declarations require unsafe extern')


if __name__ == '__main__':
    main()
