"""Record the candidate scalar PE shape and byte reproducibility with MSVC."""

import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import struct
import subprocess
import time
from typing import NamedTuple


BRIDGE = b'xrp_call_fixture_double'
SOURCE = '''#include <stdint.h>
static int64_t fixture_double(int64_t);
int64_t xrp_call_fixture_double(int64_t value) { return fixture_double(value); }
'''
LEAF = '''static int64_t fixture_double(int64_t value) {
    return value < INT64_MIN / 2 || value > INT64_MAX / 2 ? value : value * 2;
}
'''
NONLEAF = '''__declspec(noinline) static int64_t helper(int64_t value) { return value ^ 4; }
static int64_t fixture_double(int64_t value) { return helper(value) ^ 2; }
'''
RELOCATED = '''static int64_t target;
static int64_t *volatile address = &target;
static int64_t fixture_double(int64_t value) { return *address ^ value; }
'''
IMPORTED = '''__declspec(dllimport) unsigned long GetCurrentProcessId(void);
static int64_t fixture_double(int64_t value) { return value ^ GetCurrentProcessId(); }
'''
ENTRY = LEAF + '''int start(void *image, unsigned long reason, void *reserved) {
    (void)image;
    (void)reason;
    (void)reserved;
    return 1;
}
'''
DIRECTIVE = '#pragma comment(linker, "/SECTION:.text,ERW")\n' + LEAF

AMD64, DLL, READ, WRITE, EXECUTE, CODE = 0x8664, 0x2000, 0x40000000, 0x80000000, 0x20000000, 0x20
DIRECTORIES = ('exports', 'imports', 'resources', 'unwind', 'certificates', 'relocations', 'debug',
               'architecture', 'global_pointer', 'tls', 'load_config', 'bound_imports', 'iat',
               'delay_imports', 'clr', 'reserved')
MAX_BYTES = 16 * 1024 * 1024


class ProbeError(Exception):
    pass


class Section(NamedTuple):
    name: str
    virtual_size: int
    rva: int
    raw_size: int
    raw: int
    relocations: int
    relocation_count: int
    flags: int


def span(data, offset, width):
    if not 0 <= offset <= len(data) or not 0 <= width <= len(data) - offset:
        raise ProbeError(f'artifact range outside the file ({offset}, {width})')
    return data[offset:offset + width]


def read(data, offset, fmt):
    return struct.unpack(fmt, span(data, offset, struct.calcsize(fmt)))


def sections(data, offset, count):
    if not 0 < count <= 64:
        raise ProbeError('unsupported section count')
    result = []
    for index in range(count):
        name, virtual_size, rva, size, raw, rel, _, rel_count, _, flags = read(
            data, offset + index * 40, '<8s6I2HI')
        if size:
            span(data, raw, size)
        result.append(Section(name.rstrip(b'\0').decode('ascii'), virtual_size, rva, size, raw,
                              rel, rel_count, flags))
    return result


def coff_facts(data):
    machine, count, _, symbols, symbol_count, optional_size, _ = read(data, 0, '<HHIIIHH')
    if machine != AMD64 or optional_size or not symbols or not symbol_count:
        raise ProbeError('expected standard AMD64 COFF with a symbol table')
    rows = sections(data, 20, count)
    strings = symbols + symbol_count * 18
    string_size, = read(data, strings, '<I')
    names = span(data, strings, string_size)
    bridge = None
    external = []
    index = 0
    while index < symbol_count:
        name, value, section, symbol_type, storage, auxiliaries = read(data, symbols + index * 18, '<8sIhHBB')
        if name[:4] == b'\0' * 4:
            position, = read(name, 4, '<I')
            end = names.find(b'\0', position)
            if not 4 <= position < len(names) or end == -1:
                raise ProbeError('invalid COFF symbol name')
            name = names[position:end]
        name = name.rstrip(b'\0')
        if section > 0 and storage == 2:
            external.append(name.decode('ascii'))
        if name == BRIDGE:
            if bridge is not None or not 0 < section <= count or storage != 2 or not symbol_type & 0x20:
                raise ProbeError('invalid exact COFF bridge symbol')
            bridge = (rows[section - 1], value)
        index += 1 + auxiliaries
    if index != symbol_count or bridge is None:
        raise ProbeError('missing or invalid COFF symbol records')
    return rows, bridge, external


def pe_facts(data):
    header, = read(data, 0x3C, '<I')
    if data[:2] != b'MZ' or span(data, header, 4) != b'PE\0\0':
        raise ProbeError('expected a PE image')
    machine, count, _, _, _, optional_size, flags = read(data, header + 4, '<HHIIIHH')
    optional = span(data, header + 24, optional_size)
    magic, = read(optional, 0, '<H')
    if machine != AMD64 or magic != 0x20B:
        raise ProbeError('expected AMD64 PE32+')
    entry, = read(optional, 16, '<I')
    directory_count, = read(optional, 108, '<I')
    if directory_count > len(DIRECTORIES):
        raise ProbeError('unsupported PE data directory count')
    directories = {name: values for index, name in enumerate(DIRECTORIES[:directory_count])
                   if any(values := read(optional, 112 + index * 8, '<II'))}
    rows = sections(data, header + 24 + optional_size, count)
    return flags, entry, directories, rows


def pe_section(rows, rva, size):
    matches = [row for row in rows if 0 <= rva - row.rva <= min(row.raw_size, row.virtual_size)
               and size <= min(row.raw_size, row.virtual_size) - (rva - row.rva)]
    if len(matches) != 1:
        raise ProbeError('PE RVA does not identify exactly one file-backed section')
    row, = matches
    return row


def pe_span(data, rows, rva, size):
    row = pe_section(rows, rva, size)
    return span(data, row.raw + rva - row.rva, size)


def debug_records(data, rows, directory):
    def rdata(rva, size):
        row = pe_section(rows, rva, size)
        if not row.flags & READ or row.flags & (WRITE | EXECUTE):
            raise ProbeError('PE debug records must belong to read-only non-executable data')
        return row, span(data, row.raw + rva - row.rva, size)

    rva, size = directory
    if size not in (28, 56):
        raise ProbeError('unexpected PE debug directory size')
    _, records = rdata(rva, size)
    kinds = []
    for offset in range(0, size, 28):
        characteristics, _, major, minor, kind, count, address, pointer = read(records, offset, '<IIHHIIII')
        if characteristics or major or minor:
            raise ProbeError('unexpected PE debug record header')
        kinds.append(kind)
        if not count and not address and not pointer and kind == 16:
            continue
        if not count or not address or not pointer:
            raise ProbeError('incomplete PE debug record location')
        row, payload = rdata(address, count)
        if pointer != row.raw + address - row.rva:
            raise ProbeError('inconsistent PE debug record location')
        if kind == 16 and (count < 4 or read(payload, 0, '<I')[0] != count - 4):
            raise ProbeError('inconsistent PE reproducibility digest')
    # Only the selected linkers' reproducibility metadata is expected here.
    # POGO contribution records describe the link and do not authorize code.
    if kinds not in ([16], [13, 16]):
        raise ProbeError('unexpected PE debug record types')
    return kinds


def export_rva(data, rows, directory):
    if directory is None or directory[1] < 40:
        raise ProbeError('missing PE export directory')
    base, width = directory
    counts = pe_span(data, rows, base + 20, 20)
    functions, names, function_table, name_table, ordinal_table = read(counts, 0, '<5I')
    if functions != 1 or names != 1 or pe_span(data, rows, ordinal_table, 2) != b'\0\0':
        raise ProbeError('expected exactly one named export')
    name, = read(pe_span(data, rows, name_table, 4), 0, '<I')
    if pe_span(data, rows, name, len(BRIDGE) + 1) != BRIDGE + b'\0':
        raise ProbeError('unexpected PE export name')
    entry, = read(pe_span(data, rows, function_table, 4), 0, '<I')
    return entry, base <= entry < base + width


def bounded_read(path):
    with path.open('rb') as file:
        data = file.read(MAX_BYTES + 1)
    if len(data) > MAX_BYTES:
        raise ProbeError(f'artifact exceeds the receipt limit: {path.name}')
    return data


def inspect_pair(object_path, image_path=None):
    obj = bounded_read(object_path)
    object_rows, (object_text, object_entry), external = coff_facts(obj)
    rejections = []
    if any(row.name == '.drectve' and span(obj, row.raw, row.raw_size).strip(b' \0\t\r\n')
           for row in object_rows):
        rejections.append('object_directives')
    if any(row.relocation_count or row.flags & 0x01000000 for row in object_rows):
        rejections.append('object_relocations')
    if any(row.flags & WRITE and row.raw_size for row in object_rows):
        rejections.append('object_writable')
    if external != [BRIDGE.decode()]:
        rejections.append('object_external_symbols')
    code = span(obj, object_text.raw, object_text.raw_size)
    executable_objects = [row for row in object_rows if row.flags & (CODE | EXECUTE) and row.raw_size]
    if (object_text not in executable_objects or not 0 <= object_entry < object_text.raw_size or
            any(row.name not in ('.text', '.text$mn') or row.flags & (CODE | EXECUTE) != (CODE | EXECUTE) or
                span(obj, row.raw, row.raw_size) != code for row in executable_objects)):
        rejections.append('object_text')
    facts = {'object_sha256': sha256(obj).hexdigest(), 'object_sections': [row._asdict() for row in object_rows],
             'object_entry': object_entry, 'object_code_sha256': sha256(code).hexdigest(),
             'object_external_symbols': external, 'rejections': rejections}
    if image_path is None:
        return facts

    image = bounded_read(image_path)
    flags, start, directories, rows = pe_facts(image)
    if not flags & DLL:
        rejections.append('image_type')
    if start:
        rejections.append('image_entry')
    rejections.extend(f'image_{name}' for name in directories if name not in ('exports', 'debug'))
    if 'debug' in directories:
        try:
            facts['debug_types'] = debug_records(image, rows, directories['debug'])
        except ProbeError as error:
            facts['debug_error'] = str(error)
            rejections.append('image_debug')
    if any(row.flags & WRITE and row.virtual_size for row in rows):
        rejections.append('image_writable')
    executable = [row for row in rows if row.flags & EXECUTE]
    try:
        entry, forwarded = export_rva(image, rows, directories.get('exports'))
        if forwarded:
            rejections.append('image_forwarder')
            entry = None
    except ProbeError as error:
        entry = None
        rejections.append('image_exports')
        facts['export_error'] = str(error)
    if (len(executable) != 1 or executable[0].name != '.text' or
            executable[0].flags & (READ | CODE) != (READ | CODE)):
        rejections.append('image_text')
    elif entry is not None:
        text, = executable
        if (entry != text.rva + object_entry or len(code) != text.virtual_size or len(code) > text.raw_size
                or span(image, text.raw, len(code)) != code):
            rejections.append('image_text_provenance')
    facts.update(image_sha256=sha256(image).hexdigest(), image_sections=[row._asdict() for row in rows],
                 image_directories=directories, image_entry=start, export_rva=entry)
    return facts


def run(command, cwd, env, log, expected_exit=0):
    result = subprocess.run(command, cwd=cwd, env=env, capture_output=True, timeout=30)
    log.write_bytes(result.stdout + result.stderr)
    if result.returncode != expected_exit:
        raise ProbeError(f'{Path(command[0]).name} returned {result.returncode}, see {log.relative_to(cwd.parent)}')
    return result.stdout


def compile_fixture(root, name, body, compiler, includes, env):
    cwd = root / name
    cwd.mkdir()
    source, obj, deps = (cwd / leaf for leaf in ('package.c', 'package.obj', 'package.deps.json'))
    source.write_text(SOURCE + body, encoding='utf-8', newline='\n')
    local_env = dict(env, TEMP=str(cwd), TMP=str(cwd))
    run([str(compiler), '/TC', '/std:c11', '/utf-8', '/W4', '/WX', '/O2', '/X', '/Zl', '/c',
         *(f'/I{directory}' for directory in includes), '/sourceDependencies', str(deps),
         f'/Fo{obj}', str(source)], cwd, local_env, cwd / 'compile.log')
    facts = json.loads(bounded_read(deps).decode('utf-8-sig'))
    fields = facts['Data']
    dependencies = [Path(path).resolve(strict=True) for path in fields['Includes']]
    if (facts['Version'] != '1.2' or Path(fields['Source']).resolve() != source or
            any(fields.get(key) for key in ('ProvidedModule', 'PCH', 'ImportedModules', 'ImportedHeaderUnits')) or
            any(not any(path.is_relative_to(base) for base in includes) for path in dependencies)):
        raise ProbeError(f'unexpected MSVC dependency facts for {name}')
    return cwd, obj


def link_fixture(cwd, obj, linker, env, startup=None, libraries=(), forwarder=False):
    image = cwd / 'package.dll'
    name = BRIDGE.decode()
    export = f'/EXPORT:{name}'
    if forwarder:
        definition = cwd / 'package.def'
        definition.write_text(f'LIBRARY package\nEXPORTS\n    {name}=KERNEL32.GetCurrentProcessId PRIVATE\n',
                              encoding='ascii')
        export = f'/DEF:{definition}'
    run([str(linker), '/DLL', '/MACHINE:X64', '/NODEFAULTLIB', '/MANIFEST:NO', '/INCREMENTAL:NO',
         '/FIXED:NO', '/DYNAMICBASE', '/Brepro', '/WX', export,
         f'/ENTRY:{startup}' if startup else '/NOENTRY', f'/OUT:{image}', str(obj),
         *map(str, libraries)], cwd, dict(env, TEMP=str(cwd), TMP=str(cwd)), cwd / 'link.log')
    return image


def build_receipt(root, report, coff_verifier=None):
    if os.name != 'nt':
        raise ProbeError('activate the x64 MSVC toolset on a Windows host')
    if any(os.environ.get(f'VSCMD_ARG_{role}_ARCH', '').lower() != 'x64' for role in ('HOST', 'TGT')):
        raise ProbeError('activate the x64 host and target MSVC toolset')
    vc = Path(os.environ['VCToolsInstallDir']).resolve(strict=True)
    kit = Path(os.environ['WindowsSdkDir']).resolve(strict=True)
    sdk_version = os.environ['WindowsSDKVersion'].rstrip('\\/')
    includes = (vc / 'include', kit / 'Include' / sdk_version / 'ucrt')
    kernel = kit / 'Lib' / sdk_version / 'um' / 'x64' / 'kernel32.lib'
    compiler, linker = (vc / 'bin' / 'Hostx64' / 'x64' / tool for tool in ('cl.exe', 'link.exe'))
    env = {'SystemRoot': os.environ['SystemRoot'], 'VSLANG': '1033'}
    report.update(msvc_execution='STARTED', compiler=str(compiler), linker=str(linker), sdk=sdk_version)
    cases = report['cases']
    preflight = report['coff_preflight'] = {}
    errors = []
    images = []
    fixtures = [('leaf first', LEAF, None, (), None), ('leaf second', LEAF, None, (), None),
                ('unwind', NONLEAF, None, (), 'image_unwind'),
                ('relocation', RELOCATED, None, (), 'image_relocations'),
                ('import', IMPORTED, None, (kernel,), 'image_imports'),
                ('entry', ENTRY, 'start', (), 'image_entry'),
                ('forwarder', LEAF, None, (kernel,), 'image_forwarder'),
                ('directives', DIRECTIVE, None, (), 'object_directives')]
    for name, body, startup, libraries, expected in fixtures:
        if name == 'leaf second':
            time.sleep(1.1)
        try:
            cwd, obj = compile_fixture(root, name, body, compiler, includes, env)
            if coff_verifier and (expected is None or name == 'directives'):
                accepted = name != 'directives'
                outcome = 'ACCEPTED' if accepted else 'REFUSED'
                result = run([str(coff_verifier), '--verify-coff', str(obj)], cwd,
                             dict(env, TEMP=str(cwd), TMP=str(cwd)), cwd / 'prelink.log',
                             expected_exit=0 if accepted else 1)
                if result.strip() != f'COFF {outcome}'.encode('ascii'):
                    raise ProbeError(f'{name} has unexpected C prelink evidence')
                preflight[name] = outcome
            image = None if name == 'directives' else link_fixture(
                cwd, obj, linker, env, startup, libraries, forwarder=name == 'forwarder')
            if expected is None:
                images.append(image)
            facts = cases[name] = inspect_pair(obj, image)
            if expected is None:
                if facts['rejections']:
                    errors.append(f'{name} has unexpected image shape: {facts["rejections"]}')
            elif expected not in facts['rejections']:
                errors.append(f'{name} did not produce expected {expected} evidence')
        except ProbeError as error:
            cases[name] = {'error': str(error)}
            errors.append(f'{name}: {error}')
    if len(images) == 2:
        report['identical_images'] = bounded_read(images[0]) == bounded_read(images[1])
        if not report['identical_images']:
            errors.append('same inputs did not reproduce the exact PE bytes')
    if errors:
        report['errors'] = errors
        raise ProbeError(f'{len(errors)} fixture checks failed')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--output-dir', type=Path, help='write fresh MSVC artifacts and receipt.json')
    mode.add_argument('--inspect', nargs=2, type=Path, metavar=('OBJECT', 'IMAGE'),
                      help='inspect existing COFF and PE bytes without running MSVC')
    parser.add_argument('--coff-verifier', type=Path, help='check the MSVC COFF inputs before linking')
    args = parser.parse_args()
    if args.coff_verifier and not args.output_dir:
        parser.error('--coff-verifier requires --output-dir')
    receipt = {'msvc_execution': 'NOT_RUN', 'dll_execution': 'NOT_RUN', 'cases': {}}
    output = args.output_dir.resolve() if args.output_dir else None
    if output:
        output.mkdir(parents=True)
    try:
        if output:
            build_receipt(output, receipt, args.coff_verifier.resolve() if args.coff_verifier else None)
            receipt.update(status='PASS', msvc_execution='PASS')
        else:
            facts = receipt['cases']['inspection'] = inspect_pair(*args.inspect)
            receipt['status'] = 'REJECT' if facts['rejections'] else 'SHAPE_MATCH'
    except (OSError, ValueError, KeyError, struct.error, subprocess.SubprocessError, ProbeError) as error:
        if receipt['msvc_execution'] == 'STARTED':
            receipt['msvc_execution'] = 'FAIL'
        receipt.update(status='FAIL', error=str(error))
    rendered = json.dumps(receipt, indent=2) + '\n'
    if output:
        (output / 'receipt.json').write_text(rendered, encoding='utf-8')
    print(rendered, end='')
    return 0 if receipt['status'] in ('PASS', 'SHAPE_MATCH') else 1


if __name__ == '__main__':
    raise SystemExit(main())
