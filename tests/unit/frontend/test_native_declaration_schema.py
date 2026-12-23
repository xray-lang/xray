"""Verify source-backed native value declarations before compiler admission."""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'scripts'))
import gen_native_declarations as schema
import embed_native_types as embed


TYPES = ('array', 'string', 'map', 'set', 'i64', 'f64', 'bool', 'rune')
# What no back end can run yet, or what the compiler knows by another way than its operation.
WITHOUT_OPERATION = {
    'array': {'ptr', 'mutPtr', 'iterator', 'entriesIterator'},
    'string': {'fromUtf8Lossy', 'sliceBytes', 'bytes'},
    'map': {'iterator', 'entriesIterator', 'toString'}, 'set': {'iterator', 'toString'},
    'i64': {'toBigInt'}, 'f64': {'toFixed'}, 'bool': set(), 'rune': set(),
}


def declared(body, head='struct Sample<T, E: Error> {'):
    return f'// @native-type id=1\n{head}\n{body}\n}}\n'


class NativeDeclarations(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.sources = {stem: (ROOT / f'stdlib/types/{stem}.xr').read_text(encoding='utf-8') for stem in TYPES}
        cls.source = cls.sources['array']
        cls.prelude = (ROOT / 'stdlib/prelude/builtin_symbols.def').read_text(encoding='utf-8')

    def member(self, line):
        _, (member,) = schema.parse_source(declared('    ' + line))
        return member

    def test_fresh_deterministic_owned_projection(self):
        first, second = schema.render(ROOT), schema.render(ROOT)
        self.assertEqual(first, second)
        for name, text in first.items():
            self.assertEqual((ROOT / name).read_text(encoding='utf-8'), text)

    def test_every_type_declares_its_number_and_its_members(self):
        expected = {'array': (1, 'Array', ('T',), 34), 'string': (2, 'string', (), 19), 'map': (10, 'Map', ('K', 'V'), 13),
                    'set': (11, 'Set', ('T',), 15), 'i64': (12, 'i64', (), 29), 'f64': (13, 'f64', (), 4),
                    'bool': (14, 'bool', (), 3), 'rune': (15, 'rune', (), 6)}
        table = (ROOT / 'src/shared/xnative_declaration.h').read_text(encoding='utf-8')
        for stem, source in self.sources.items():
            header, members = schema.parse_source(source)
            rows = source.splitlines()
            with self.subTest(type=stem):
                self.assertEqual((*header[:3], len(members)), expected[stem])
                self.assertTrue(rows[header[3] - 1][header[4] - 1:].startswith(header[1]))
                self.assertEqual({member.name for member in members if member.operation == 'NONE'}, WITHOUT_OPERATION[stem])
                for member in members:
                    self.assertTrue(rows[member.line - 1][member.column - 1:].startswith(member.name), member.name)
                    self.assertIn('XR_NATIVE_OPERATION_' + member.operation, table)

    def test_a_line_declares_its_whole_member(self):
        member = self.member('ref push(value: T) -> ()')
        self.assertEqual((member.name, member.receiver, member.static, member.method, member.public, member.result),
                         ('push', 'REF', False, True, True, ('tuple', ())))
        self.assertEqual(member.parameters, [('value', ('name', 'T', ()), False, False)])
        self.assertEqual((member.line, member.column, member.signature), (3, 9, '(value: T) -> ()'))
        member = self.member('private static __of(...values: Array<T>) throws(E) -> T?')
        self.assertEqual((member.name, member.receiver, member.static, member.public), ('__of', 'READ', True, False))
        self.assertEqual((member.parameters[0][2:], member.error), ((False, True), ('name', 'E', ())))
        self.assertEqual(member.result, ('nullable', ('name', 'T', ())))
        member = self.member('add(delta: T, base?: i64) where T: Number')
        self.assertEqual([parameter[2] for parameter in member.parameters], [False, True])
        self.assertEqual((member.result, member.error), (('tuple', ()), None))
        member = self.member('size: i64')
        self.assertEqual((member.method, member.parameters, member.result), (False, [], ('name', 'i64', ())))

    def test_equal_types_are_one_row(self):
        types = schema.TypeRows()

        def number(text, binder=('T', 'E'), own=None):
            return types.number(schema.TypeParser(text).type(), binder, own)
        self.assertEqual(number('Array<T>'), number('Array<K>', ('K', 'V')))
        self.assertEqual(number('Iterator<T>'), number('Iterator<T, Never>'))
        self.assertEqual(number('()'), number('fn()') - 1)
        self.assertEqual(len({number('T'), number('T?'), number('Array<T>'), number('Set<T>'), number('(T, E)'),
                              number('E'), number('T | E'), number('Self'), number('i64'), number('Path')}), 10)
        own = []
        self.assertNotEqual(number('U', own=own), number('T'))
        self.assertEqual(number('fn(acc: U, item: T) -> U', own=own), number('fn(a: U, b: T) -> U', own=own))
        self.assertNotEqual(number('fn(acc: move U, item: T) -> U', own=own), number('fn(acc: U, item: T) -> U', own=own))
        self.assertEqual(own, ['U'])
        self.assertEqual(len(types.rows), len(set(types.rows)))
        for text in ('Array<T, E>', 'Set<T, E>', 'T<i64>', 'i64<T>', '(T, T, T, T)', 'fn(a: T, b: T, c: T) -> T'):
            with self.subTest(text=text), self.assertRaises(ValueError):
                number(text)

    def test_a_source_outside_the_grammar_is_rejected(self):
        accepted = declared('    @native("array_get", builtin)\n    get(index: i64) -> T')
        self.assertEqual(schema.parse_source(accepted)[1][0].operation, 'ARRAY_GET')
        unimplemented = accepted.replace('builtin', 'unimplemented')
        self.assertEqual(schema.parse_source(unimplemented)[1][0].operation, 'NONE')
        for before, after in [('get(', 'get'), ('-> T', '-> '), ('-> T', '-> Array<T'), ('index: i64', 'index: i64, index: T'),
                              ('get(', 'static ref get('), ('index: i64', 'value@index: i64'), ('index: i64', 'index: move i64'),
                              ('-> T', '-> T\n    get: i64'), ('-> T', '-> T extra'), ('array_get', 'ARRAY_GET'),
                              ('builtin', 'suspends'), (', builtin', ''), ('    @native', '    @native("other", builtin)\n    @native'),
                              ('// @native-type id=1', ''), ('// @native-type id=1', '// @native-type id=1\n// @native-type id=2'),
                              ('struct Sample', 'type Sample'), ('\n}\n', '\n'), ('\n}\n', '\n}\nclass Other {\n}\n'),
                              ('    get(index: i64) -> T\n', '')]:
            changed = accepted.replace(before, after)
            with self.subTest(after=after), self.assertRaises(ValueError):
                self.assertNotEqual(changed, accepted)
                schema.parse_source(changed)

    def test_an_enum_above_the_type_is_not_part_of_it(self):
        header, members = schema.parse_source('enum Error {\n    Bad,\n}\n' + declared('    size: i64'))
        self.assertEqual((header[1], [member.name for member in members]), ('Sample', ['size']))

    def test_legacy_embedding_preserves_unchanged_outputs(self):
        with tempfile.TemporaryDirectory(prefix='xray-native-embedding-') as directory:
            root = Path(directory)
            source = root / 'atomic.xr'
            source.write_text('class Atomic<T> {\n    load() -> T\n}\n', encoding='utf-8')
            output = root / 'generated.inc.c'
            command = [sys.executable, str(Path(embed.__file__)), str(root), '--output', str(output)]
            subprocess.run(command, check=True, capture_output=True)
            for newline in (b'\n', b'\r\n'):
                output.write_bytes(output.read_bytes().replace(b'\r\n', b'\n').replace(b'\n', newline))
                os.utime(output, ns=(1600000000123456700, 1600000000123456700))
                expected = output.read_bytes(), output.stat().st_mtime_ns
                subprocess.run(command, check=True, capture_output=True)
                self.assertEqual((output.read_bytes(), output.stat().st_mtime_ns), expected)
            source.write_text('// Changed provenance.\n' + source.read_text(encoding='utf-8'), encoding='utf-8')
            subprocess.run(command, check=True, capture_output=True)
            self.assertIn('Changed provenance', output.read_text(encoding='utf-8'))
            self.assertNotEqual(output.stat().st_mtime_ns, expected[1])
            subprocess.run([sys.executable, str(Path(embed.__file__)), str(root), '--check', str(output)],
                           check=True, capture_output=True)

    def test_iterator_identity_has_exact_pull_recipes(self):
        rows = schema.render_iterator_identity(ROOT)
        self.assertEqual(rows, schema.render_iterator_identity(ROOT))
        projected = '\n'.join(rows)
        self.assertIn('9, XR_NATIVE_DECLARATION_IDENTITY, "Iterator", xr_native_iterator_type_parameters, 2', projected)
        self.assertIn('xr_native_iterator_type_parameters[] = {"T", "E"};', projected)
        self.assertIn('() throws(E) -> bool', projected)
        self.assertIn('() throws(E) -> T', projected)
        self.assertEqual(projected.count('XR_NATIVE_OPERATION_NONE'), 2)
        self.assertEqual(projected.count('XR_NATIVE_OPERATION_ITERATOR_HAS_NEXT'), 1)
        self.assertEqual(projected.count('XR_NATIVE_OPERATION_ITERATOR_NEXT'), 1)
        self.assertEqual(projected.count('XR_NATIVE_OPERATION_ITERATOR_NTH'), 1)
        self.assertNotIn('XR_NATIVE_OPERATION_ARRAY_', projected)
        with tempfile.TemporaryDirectory(prefix='xray-iterator-identity-') as directory:
            root = Path(directory)
            for relative in ['stdlib/types/iterator.xr', 'stdlib/prelude/builtin_symbols.def']:
                target = root / relative
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes((ROOT / relative).read_bytes())
            source = root / 'stdlib/types/iterator.xr'
            original = source.read_text(encoding='utf-8')
            self.assertEqual(schema.render_iterator_identity(root), rows)
            for old, new in [('next() throws(E) -> T', 'next() throws(E) -> i64'),
                             ('Iterator<T, E: Error = Never>', 'Iterator<T, E: Error>'),
                             ('hasNext() throws(E)', 'hasNext()'),
                             ('next() throws(E)', 'next() throws(Error)'),
                             ('iterator() -> Iterator<T, E>', 'iterator() -> Iterator<T>'),
                             ('// @lowered\n    nth(', '// removed\n    nth('),
                             ('// @lowered\n    hasNext()', '// removed\n    hasNext()'),
                             ('// Built-in', '// @native-type id=6\n// Built-in')]:
                source.write_text(original.replace(old, new, 1), encoding='utf-8')
                with self.assertRaises(ValueError):
                    schema.render_iterator_identity(root)

    def test_projection_omits_retired_class_and_keeps_range(self):
        outputs = schema.render(ROOT)
        prelude = outputs['src/shared/xprelude_source.inc.c']
        declarations = outputs['src/shared/xnative_declarations.inc.c']
        self.assertNotIn('class StringBuilder', prelude)
        self.assertNotIn('xray-native:prelude/StringBuilder', declarations)
        self.assertIn('class Range', prelude)

    def test_generation_preserves_unchanged_outputs(self):
        with tempfile.TemporaryDirectory(prefix='xray-native-generation-') as directory:
            root = Path(directory)
            for relative in ['stdlib/types/array.xr', 'stdlib/types/string.xr', 'stdlib/types/atomic.xr',
                             'stdlib/types/coroutine.xr', 'stdlib/types/channel.xr', 'stdlib/types/iterator.xr',
                             'stdlib/types/i64.xr', 'stdlib/types/f64.xr', 'stdlib/types/bool.xr',
                             'stdlib/types/rune.xr', 'stdlib/types/map.xr', 'stdlib/types/set.xr',
                             'stdlib/types/thread.xr',
                             'stdlib/json/types.xr', 'stdlib/prelude/range.xr', 'stdlib/prelude/stringable.xr',
                             'stdlib/prelude/context_key.xr', 'stdlib/prelude/test_failure.xr',
                             'stdlib/prelude/builtin_symbols.def', 'src/xir/xcore_declarations.xr',
                             'stdlib/defs/core.def', 'stdlib/mem/mem.xr', 'stdlib/net/net.xr',
                             'src/shared/xr_target_query_registry_gen.h',
                             'tools/stdlibgen/stdlibgen.py']:
                target = root / relative
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes((ROOT / relative).read_bytes())
            outputs = schema.render(root)
            for relative in outputs:
                (root / relative).parent.mkdir(parents=True, exist_ok=True)
            command = [sys.executable, str(ROOT / 'scripts/gen_native_declarations.py'),
                       '--root', str(root)]
            subprocess.run(command, check=True, capture_output=True)
            # --check already accepts equivalent line endings. Generating must
            # not dirty a valid checkout or invalidate its compiler dependents.
            first = root / next(iter(outputs))
            first.write_bytes(first.read_bytes().replace(b'\n', b'\r\n'))
            expected = {}
            for relative in outputs:
                target = root / relative
                os.utime(target, ns=(1600000000123456700, 1600000000123456700))
                expected[relative] = (target.read_bytes(), target.stat().st_mtime_ns)
            subprocess.run(command + ['--check'], check=True, capture_output=True)
            subprocess.run(command, check=True, capture_output=True)
            for relative, (content, timestamp) in expected.items():
                target = root / relative
                self.assertEqual(target.read_bytes(), content, relative)
                self.assertEqual(target.stat().st_mtime_ns, timestamp, relative)

            source = root / 'stdlib/types/array.xr'
            source.write_text('// Changed source provenance.\n' + self.source, encoding='utf-8')
            wanted = schema.render(root)
            self.assertNotEqual(wanted, outputs)
            self.assertNotEqual(subprocess.run(command + ['--check'], capture_output=True).returncode, 0)
            subprocess.run(command, check=True, capture_output=True)
            subprocess.run(command + ['--check'], check=True, capture_output=True)
            for relative, text in wanted.items():
                target = root / relative
                self.assertEqual(target.read_text(encoding='utf-8'), text)
                if text == outputs[relative]:
                    self.assertEqual(target.stat().st_mtime_ns, expected[relative][1], relative)
                else:
                    self.assertNotEqual(target.stat().st_mtime_ns, expected[relative][1], relative)

    def test_channel_identity_covers_complete_source_with_exact_execution_recipes(self):
        with tempfile.TemporaryDirectory(prefix='xray-channel-identity-') as directory:
            root = Path(directory)
            for relative in ['stdlib/types/channel.xr', 'stdlib/prelude/builtin_symbols.def']:
                target = root / relative
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes((ROOT / relative).read_bytes())
            source_path = root / 'stdlib/types/channel.xr'
            source = source_path.read_text(encoding='utf-8')
            original = '\n'.join(schema.render_channel_identity(root))
            for identity, name in [(6, 'Channel'), (25, 'Sender'), (26, 'Receiver')]:
                self.assertIn(f'{identity}, XR_NATIVE_DECLARATION_IDENTITY, "{name}", xr_native_channel_type_parameters, 1,', original)
            self.assertIn('xr_native_sender_members, 6', original)
            self.assertIn('xr_native_receiver_members, 7', original)
            self.assertIn('xr_native_channel_type_parameters[] = {"T"};', original)
            self.assertEqual(original.count('XR_NATIVE_OPERATION_NONE'), 0)
            for operation in ['CHANNEL_CAPACITY', 'CHANNEL_IS_CLOSED', 'CHANNEL_CLOSE', 'CHANNEL_TRY_SEND',
                              'CHANNEL_TRY_RECV', 'CHANNEL_SEND', 'CHANNEL_RECV', 'CHANNEL_RECV_OR',
                              'CHANNEL_SEND_TIMEOUT', 'CHANNEL_RECV_TIMEOUT']:
                owners = 2 if operation in ('CHANNEL_CAPACITY', 'CHANNEL_IS_CLOSED', 'CHANNEL_CLOSE') else 1
                self.assertEqual(original.count('XR_NATIVE_OPERATION_' + operation + ','), owners, operation)
            for member in ['sendTimeout', 'recvTimeout']:
                rows = [row for row in original.splitlines() if '"' + member + '",' in row]
                self.assertEqual(len(rows), 1)
                operation = 'CHANNEL_SEND_TIMEOUT' if member == 'sendTimeout' else 'CHANNEL_RECV_TIMEOUT'
                self.assertIn('XR_NATIVE_OPERATION_' + operation, rows[0])
            for before, after in [('send(value: T)', 'send(value: i64)'),
                                  ('sendTimeout(value: T, timeout: i64)', 'sendTimeout(value: T, timeout: i32)'),
                                  ('recvTimeout(timeout: i64)', 'recvTimeout()'),
                                  ('recvTimeout(timeout: i64) -> Recv<T>', 'recvTimeout(timeout: i64) -> T'),
                                  ('capacity: i64', 'capacity: i32'),
                                  ('recv() -> Recv<T>', 'recv() -> T'),
                                  ('class Sender<T>', 'class Channel<T>'),
                                  ('class Receiver<T>', 'class Receiver'),
                                  ('(Sender<T>, Receiver<T>)', '(Receiver<T>, Sender<T>)'),
                                  ('isClosed() -> bool', 'isClosed: bool'),
                                  ('tryRecv() -> Recv<T>', 'trySend(value: T) -> SendResult'),
                                  ('send(value: T)', 'send(value: T) throws(SendResult)'),
                                  ('close()', 'ref close()'),
                                  ('fn Channel<T>', '// @native-operation CHANNEL_NEW\nfn Channel<T>')]:
                with self.subTest(before=before):
                    mutated = source.replace(before, after)
                    self.assertNotEqual(mutated, source)
                    source_path.write_text(mutated, encoding='utf-8')
                    with self.assertRaises(ValueError):
                        schema.render_channel_identity(root)
            source_path.write_text('// Full source provenance.\n' + source, encoding='utf-8')
            self.assertNotEqual('\n'.join(schema.render_channel_identity(root)), original)

    def test_channel_result_registry_has_exact_payload_and_variant_authority(self):
        with tempfile.TemporaryDirectory(prefix='xray-channel-results-') as directory:
            root = Path(directory)
            target = root / 'stdlib/prelude/builtin_symbols.def'
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(self.prelude, encoding='utf-8')
            _, rows = schema.channel_result_rows(root)
            self.assertEqual(rows[4:], [
                ('Recv', 'RECV', [('Value', 'TYPE_PARAM_0'), ('Empty', 'NONE'),
                                  ('Timeout', 'NONE'), ('Closed', 'NONE')], 7, 1),
                ('SendResult', 'SEND_RESULT', [('Sent', 'NONE'), ('Full', 'NONE'),
                                              ('Timeout', 'NONE'), ('Closed', 'NONE')], 8, 0),
                ('Cancelled', 'CANCELLED', [('Cancelled', 'NONE')], 18, 0),
                ('Timeout', 'TASK_TIMEOUT', [('Timeout', 'NONE')], 0, 0),
                ('TaskResult', 'TASK_RESULT', [('Success', 'TYPE_PARAM_0'), ('Error', 'ERROR'),
                                            ('Cancelled', 'NONE')], 19, 2),
                ('CompressionError', 'COMPRESSION_ERROR', [('InvalidData', 'NONE'),
                                                            ('OutputLimitExceeded', 'NONE')], 0, 0),
                ('NumberParseError', 'NUMBER_PARSE_ERROR', [('InvalidSyntax', 'NONE'),
                                                             ('OutOfRange', 'NONE')], 0, 0)])
            for before, after in [('XR_BUILTIN_ENUM_VARIANT("OutOfRange", NONE)',
                                   'XR_BUILTIN_ENUM_VARIANT("OutOfRange", TYPE_PARAM_0)'),
                                  ('"Recv", 1, RECV', '"Recv", 0, RECV'),
                                  ('"Recv", 1, RECV', '"Recv", 1, SEND_RESULT'),
                                  ('"Value", TYPE_PARAM_0', '"Value", NONE'),
                                  ('"Value", TYPE_PARAM_0', '"Other", TYPE_PARAM_0'),
                                  ('"Sent", NONE', '"Sent", TYPE_PARAM_0'),
                                  ('"SendResult", 0, SEND_RESULT', '"SendResult", 1, SEND_RESULT'),
                                  ('"Cancelled", 0, CANCELLED', '"Cancelled", 1, CANCELLED'),
                                  ('"TaskResult", 2, TASK_RESULT', '"TaskResult", 1, TASK_RESULT'),
                                  ('"Error", ERROR', '"Error", NONE'),
                                  ('XR_BUILTIN_ENUM_VARIANT("Error", ERROR)',
                                   'XR_BUILTIN_ENUM_VARIANT("Error", ERROR) XR_BUILTIN_ENUM_VARIANT("Panic", PANIC_INFO)'),
                                  ('"CompressionError", 0, COMPRESSION_ERROR', '"CompressionError", 1, COMPRESSION_ERROR'),
                                  ('"InvalidData", NONE', '"InvalidData", TYPE_PARAM_0')]:
                with self.subTest(before=before):
                    mutated = self.prelude.replace(before, after)
                    self.assertNotEqual(mutated, self.prelude)
                    target.write_text(mutated, encoding='utf-8')
                    with self.assertRaises(ValueError):
                        schema.channel_result_rows(root)
            target.write_text(self.prelude + '\nXR_BUILTIN_ENUM("Recv", 1, RECV,)\n', encoding='utf-8')
            with self.assertRaises(ValueError):
                schema.channel_result_rows(root)


class NativeEntryDeclarations(unittest.TestCase):
    def library(self, text, module='sample'):
        directory = tempfile.TemporaryDirectory(prefix='xray-native-entries-')
        self.addCleanup(directory.cleanup)
        source = Path(directory.name) / 'stdlib' / module / f'{module}.xr'
        source.parent.mkdir(parents=True)
        source.write_text(text, encoding='utf-8')
        return Path(directory.name)

    def test_one_declaration_projects_to_all_three_outputs(self):
        root = self.library('@native("xrt_b", ctfe)\nfn __b(x: f64, y: f64) -> f64\n'
                            '@native("xrt_a")\nfn __a(on: bool)\n')
        outputs = schema.render_registry(root)
        table = outputs['src/shared/xnative_registry.inc.c']
        self.assertIn('{.symbol="xrt_b", .module="stdlib-module-v1:module=6:sample:path=16:sample/sample.xr", .name="__b",\n'
                      '        .flags=XR_NATIVE_ENTRY_CTFE, .result=XR_NATIVE_VALUE_F64, .parameter_count=2, '
                      '.parameters={XR_NATIVE_VALUE_F64, XR_NATIVE_VALUE_F64}},', table)
        self.assertLess(table.index('"xrt_b"'), table.index('"xrt_a"'))
        header = outputs['include/xray_native_entries.h']
        self.assertIn('XRAY_API double xrt_b(double x, double y, uint32_t source_id);', header)
        self.assertIn('XRAY_API void xrt_a(bool on, uint32_t source_id);', header)
        calls = outputs['src/vm/register/xrbc_native_entries.inc.c']
        self.assertIn('    case 1024:\n        if (window[3].bits > locations) return false;\n', calls)
        self.assertIn('    case 1025:\n        if (window[2].bits > locations) return false;\n'
                      '        xrt_a(window[1].bits != 0, (uint32_t)window[2].bits);\n', calls)

    def test_a_managed_value_travels_as_its_backing(self):
        outputs = schema.render_registry(self.library('@native("xrt_a")\nfn __a(name: string) -> string\n'))
        self.assertIn('XRAY_API struct XrtManagedHeader *xrt_a(const struct XrtStringBacking *name, uint32_t source_id);',
                      outputs['include/xray_native_entries.h'])
        self.assertIn('        window[0].string = xrt_a((const XrtStringBacking *)window[1].string, '
                      '(uint32_t)window[2].bits);\n', outputs['src/vm/register/xrbc_native_entries.inc.c'])

    def test_a_managed_result_may_be_absent(self):
        outputs = schema.render_registry(self.library('@native("xrt_a")\nfn __a() -> Array<string>?\n'))
        self.assertIn('XRAY_API struct XrtManagedHeader *xrt_a(uint32_t source_id);', outputs['include/xray_native_entries.h'])
        self.assertIn('.result=XR_NATIVE_VALUE_STRINGS, .nullable=true}', outputs['src/shared/xnative_registry.inc.c'])

    def test_every_array_element_has_its_kind(self):
        for element, kind in (('u8', 'BYTES'), ('string', 'STRINGS'), ('i64', 'INTS'), ('f64', 'FLOATS')):
            outputs = schema.render_registry(self.library(f'@native("xrt_a")\nfn __a() -> Array<{element}>\n'))
            with self.subTest(element=element):
                self.assertIn('.result=XR_NATIVE_VALUE_' + kind, outputs['src/shared/xnative_registry.inc.c'])

    def test_a_waiting_operation_takes_its_wait_first(self):
        outputs = schema.render_registry(self.library('@native("xrt_a", suspends)\nfn __a(on: bool) -> string\n'))
        self.assertIn('.flags=XR_NATIVE_ENTRY_SUSPENDS, .result=XR_NATIVE_VALUE_STRING',
                      outputs['src/shared/xnative_registry.inc.c'])
        self.assertIn('XRAY_API struct XrtManagedHeader *xrt_a(struct XrtNativeWait *wait, bool on, uint32_t source_id);',
                      outputs['include/xray_native_entries.h'])
        self.assertIn('xrt_a(wait, window[1].bits != 0, ', outputs['src/vm/register/xrbc_native_entries.inc.c'])

    def test_a_target_fact_has_a_row_and_no_function(self):
        root = self.library('@native("arch.Aarch64", target)\nfn __arm() -> bool\n')
        registry = root / 'src/shared/xr_target_query_registry_gen.h'
        registry.parent.mkdir(parents=True)
        shutil.copy(ROOT / 'src/shared/xr_target_query_registry_gen.h', registry)
        outputs = schema.render_registry(root)
        self.assertIn('.flags=XR_NATIVE_ENTRY_TARGET, .result=XR_NATIVE_VALUE_BOOL, '
                      '.target={XR_TARGET_QUERY_ARCHITECTURE, XR_TARGET_QUERY_VALUE_ARCH_AARCH64}},',
                      outputs['src/shared/xnative_registry.inc.c'])
        self.assertNotIn('uint32_t source_id', outputs['include/xray_native_entries.h'])
        self.assertNotIn('case ', outputs['src/vm/register/xrbc_native_entries.inc.c'])
        for text in ('@native("arch.Vax", target)\nfn __arm() -> bool\n', '@native("size.Aarch64", target)\nfn __arm() -> bool\n'):
            root.joinpath('stdlib/sample/sample.xr').write_text(text, encoding='utf-8')
            with self.subTest(text=text), self.assertRaises(ValueError):
                schema.render_registry(root)

    def test_an_operation_without_a_back_end_has_a_row_and_no_function(self):
        text = '@native("xrt_a", main, unimplemented)\nfn __a(at: Ptr<u8>, handler: escaping fn()) -> Ptr<u8>?\n'
        outputs = schema.render_registry(self.library(text))
        self.assertIn('.flags=XR_NATIVE_ENTRY_MAIN | XR_NATIVE_ENTRY_UNIMPLEMENTED, '
                      '.result=XR_NATIVE_VALUE_CLASS + (int)XR_NATIVE_DECLARATION_BUFFER_PTR, .nullable=true, '
                      '.parameter_count=2, .parameters={XR_NATIVE_VALUE_CLASS + (int)XR_NATIVE_DECLARATION_BUFFER_PTR, '
                      'XR_NATIVE_VALUE_HANDLER}},', outputs['src/shared/xnative_registry.inc.c'])
        self.assertNotIn('xrt_a', outputs['include/xray_native_entries.h'])
        self.assertNotIn('case ', outputs['src/vm/register/xrbc_native_entries.inc.c'])
        for wrong in (text.replace(', unimplemented', ''), text.replace('main, ', 'ctfe, '),
                      text.replace('escaping fn()', 'fn()'), text.replace('fn()', 'fn(x: i64)')):
            with self.subTest(text=wrong), self.assertRaises(ValueError):
                schema.native_declarations(self.library(wrong))

    def test_a_declaration_outside_the_contract_is_rejected(self):
        accepted = '@native("xrt_a")\nfn __a(x: i64) -> i64\n'
        self.assertEqual(1, len(schema.native_declarations(self.library(accepted))))
        for text in (accepted.replace('i64)', 'Path)'), accepted.replace('-> i64', '-> Path'),
                     accepted.replace('"xrt_a"', '"os.Linux"'), accepted.replace('"xrt_a"', '"os.Linux", target'),
                     accepted.replace('x: i64', ', '.join(f'a{n}: i64' for n in range(schema.NATIVE_PARAMETERS + 1))),
                     accepted.replace('-> i64', '-> i64?'), accepted.replace('x: i64', 'x: string?'), accepted.replace('x: i64', 'x: i64 = 1'),
                     accepted.replace('-> i64', '-> i64 { return x }'), accepted.replace('fn ', 'export fn '),
                     accepted.replace('fn ', '\nfn '), accepted.replace('"xrt_a"', '"xrt_a", pure'),
                     accepted.replace('"xrt_a"', '"xrt_a", ctfe, ctfe'), accepted.replace('"xrt_a"', '"xrt_a", ctfe, suspends'),
                     '@native("xrt_a", suspends)\nfn __a(x: i64)\n', accepted.replace('"xrt_a"', '"xrt a"'),
                     accepted + accepted.replace('__a', '__b')):
            with self.subTest(text=text), self.assertRaises(ValueError):
                schema.native_declarations(self.library(text))

    def test_a_declared_function_is_registered_once(self):
        declared = schema.native_declarations(ROOT)
        names = {(module.split(':')[2], name) for _, module, name, *_ in declared}
        self.assertEqual(len(names), len(declared))
        self.assertNotRegex((ROOT / 'stdlib/defs/core.def').read_text(encoding='utf-8'), r'(?m)^\s*fn\b')

    def test_a_borrowed_result_names_its_lender(self):
        text = ('@native("xrt_a")\nfn __a(n: i64, storage: __BufferStorage) -> MutPtr<u8> from storage\n'
                '@native("view", builtin)\nfn __b(owner: ref Buffer) -> MutSlice<u8> from owner\n'
                '@native("read", builtin)\nfn __c(storage: __BufferStorage) -> Slice<u8> from storage\n')
        rows = {row[2]: row for row in schema.native_declarations(self.library(text))}
        self.assertEqual({'__a': 2, '__b': 1, '__c': 1}, {name: row[-1] for name, row in rows.items()})
        outputs = schema.render_registry(self.library(text))
        self.assertIn('xrt_a', outputs['include/xray_native_entries.h'])
        self.assertIn('.lender=2', outputs['src/shared/xnative_registry.inc.c'])
        # A builtin operation is expanded by the compiler: it has a row and no C function.
        self.assertEqual(2, outputs['src/shared/xnative_registry.inc.c'].count('XR_NATIVE_ENTRY_BUILTIN'))
        self.assertEqual(1, outputs['src/vm/register/xrbc_native_entries.inc.c'].count('case '))
        for wrong in (text.replace('from storage\n@native("view"', 'from other\n@native("view"'),
                      text.replace('Slice<u8> from storage', 'Slice<u8>'),
                      text.replace(', builtin', ''), text.replace('builtin', 'builtin, target'),
                      text.replace('ref Buffer', 'Buffer')):
            with self.subTest(text=wrong), self.assertRaises(ValueError):
                schema.native_declarations(self.library(wrong))


if __name__ == '__main__':
    unittest.main()
