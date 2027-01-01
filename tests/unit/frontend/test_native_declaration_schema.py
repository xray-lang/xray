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


FILES = ('array', 'string', 'map', 'set', 'i64', 'f64', 'bool', 'rune', 'atomic', 'coroutine', 'channel', 'iterator',
         'thread', 'slice')
# What no back end can run yet.
WITHOUT_OPERATION = {
    'Array': {'ptr', 'mutPtr', 'iterator', 'entriesIterator'}, 'string': {'sliceBytes'},
    'Map': {'iterator', 'entriesIterator'}, 'Set': {'iterator'},
    'f64': {'toFixed'}, 'Iterator': {'iterator', 'toString'},
}


def declared(body, head='struct Sample<T, E: Error> {'):
    return f'// @native-type id=1\n{head}\n{body}\n}}\n'


class NativeDeclarations(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.sources = {stem: (ROOT / f'stdlib/types/{stem}.xr').read_text(encoding='utf-8') for stem in FILES}
        cls.source = cls.sources['array']
        cls.prelude = (ROOT / 'stdlib/prelude/builtin_symbols.def').read_text(encoding='utf-8')

    def member(self, line):
        (native,) = schema.parse_source(declared('    @native("sample_member", builtin)\n    ' + line))
        return native.members[0]

    def test_fresh_deterministic_owned_projection(self):
        first, second = schema.render(ROOT), schema.render(ROOT)
        self.assertEqual(first, second)
        for name, text in first.items():
            self.assertEqual((ROOT / name).read_text(encoding='utf-8'), text)

    def test_every_type_declares_its_number_and_its_members(self):
        expected = {'Array': (1, ('T',), 73), 'string': (2, (), 31), 'Atomic': (3, ('T',), 10), 'Task': (5, ('T', 'E'), 12),
                    'Channel': (6, ('T',), 0), 'Iterator': (9, ('T', 'E'), 5), 'Map': (10, ('K', 'V'), 13),
                    'Set': (11, ('T',), 15), 'i64': (12, (), 25), 'f64': (13, (), 4), 'bool': (14, (), 3),
                    'rune': (15, (), 6), 'Sender': (25, ('T',), 6), 'Receiver': (26, ('T',), 7), 'Thread': (27, ('T',), 2),
                    'Slice': (32, ('T',), 12), 'MutSlice': (33, ('T',), 24)}
        operations = (ROOT / 'src/shared/xnative_operations_gen.h').read_text(encoding='utf-8')
        found = schema.declared_types(ROOT)
        self.assertEqual({native.name: (native.number, native.binder, len(native.members)) for _, _, native in found}, expected)
        self.assertEqual({path.stem for path, _, _ in found}, set(FILES))
        for _, source, native in found:
            rows = source.splitlines()
            files = {None: rows, **{name: (ROOT / 'stdlib' / name).read_text(encoding='utf-8').splitlines()
                                    for name in native.libraries}}
            with self.subTest(type=native.name):
                self.assertTrue(rows[native.line - 1][native.column - 1:].startswith(native.name))
                self.assertEqual({member.name for member in native.members
                                  if member.operation == 'NONE' and not member.function},
                                 WITHOUT_OPERATION.get(native.name, set()))
                self.assertEqual(set(native.libraries), {member.library for member in native.members if member.function})
                for member in native.members:
                    line = files[member.library][member.line - 1]
                    self.assertTrue(line[member.column - 1:].startswith(member.function or member.name), member.name)
                    self.assertIn('XR_NATIVE_OPERATION_' + member.operation, operations)

    def test_a_line_declares_its_whole_member(self):
        member = self.member('ref push(value: T) -> ()')
        self.assertEqual((member.name, member.receiver, member.static, member.method, member.public, member.result),
                         ('push', 'REF', False, True, True, ('tuple', ())))
        self.assertEqual(member.parameters, [('value', ('name', 'T', ()), False, False)])
        self.assertEqual((member.line, member.column, member.signature), (4, 9, '(value: T) -> ()'))
        member = self.member('ref push(value: move T) -> ()')
        self.assertEqual(member.parameters, [('value', ('move', ('name', 'T', ())), False, False)])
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
        self.assertEqual(schema.parse_source(accepted)[0].members[0].operation, 'ARRAY_GET')
        unimplemented = accepted.replace('builtin', 'unimplemented')
        self.assertEqual(schema.parse_source(unimplemented)[0].members[0].operation, 'NONE')
        for before, after in [('get(', 'get'), ('-> T', '-> '), ('-> T', '-> Array<T'), ('index: i64', 'index: i64, index: T'),
                              ('get(', 'static ref get('), ('index: i64', 'value@index: i64'), ('index: i64', 'index: move move i64'),
                              ('-> T', '-> T\n    @native("other", builtin)\n    get: i64'), ('-> T', '-> T\n    other: i64'), ('-> T', '-> T extra'), ('array_get', 'ARRAY_GET'),
                              ('builtin', 'suspends'), (', builtin', ''), ('    @native', '    @native("other", builtin)\n    @native'),
                              ('// @native-type id=1', ''), ('// @native-type id=1', '// @native-type id=1\n// @native-type id=2'),
                              ('struct Sample', 'type Sample'), ('\n}\n', '\n'), ('\n}\n', '\n}\nclass Other {\n}\n'), ('@native(', '// @native('),
                              ('    get(index: i64) -> T\n', ''), ('struct Sample<T, E: Error> {', 'struct Sample<T, E: Error> { }')]:
            changed = accepted.replace(before, after)
            with self.subTest(after=after), self.assertRaises(ValueError):
                self.assertNotEqual(changed, accepted)
                schema.parse_source(changed)

    def test_a_library_function_makes_a_member(self):
        native = schema.parse_source('// @native-type id=1 library=prelude/sample.xr\nstruct Sample<T> {\n}\n')[0]
        self.assertEqual((native.libraries, native.members), (('prelude/sample.xr',), []))
        source = ('// Members of Sample.\nexport fn each<T, U>(xs: Sample<T>, run: fn(item: T, index: i64) -> U) -> U? {\n'
                  '    return null\n}\n\n// @brief each\n'
                  'export fn eachItem<T, U>(xs: Sample<T>, run: fn(item: T) -> U) -> U? {\n    return null\n}\n\n'
                  'export fn fill<T>(xs: ref Sample<T>, value: T, start: i64 = 0) -> () {\n}\n')
        each, fill = schema.library_members(source, native)
        self.assertEqual((each.name, each.function, each.brief, each.operation, each.receiver, each.line, each.column),
                         ('each', 'each', 'eachItem', 'NONE', 'READ', 2, 11))
        self.assertEqual((fill.name, fill.function, fill.brief, fill.receiver), ('fill', 'fill', None, 'REF'))
        self.assertEqual([(name, optional) for name, _, optional, _ in fill.parameters], [('value', False), ('start', True)])
        for before, after in [('// @brief each\n', '// @brief other\n'), ('run: fn(item: T) -> U', 'run: fn(item: U) -> U'),
                              ('// @brief each\n', '// @brief each\nconst x = 1\n'), ('(xs: ref Sample<T>', '(xs: ref Other<T>'),
                              ('fill<T>(', 'fill<U>('), ('value: T, start: i64 = 0)', 'value: T,\n    start: i64)'),
                              ('export fn fill', '// @brief each\nexport fn eachItem2<T, U>(xs: Sample<T>, '
                               'run: fn(item: T) -> U) -> U? {\n}\nexport fn fill'),
                              ('    return null\n}\n\nexport fn fill', '    return null\n}\n\n// @brief each\n// export fn fill')]:
            changed = source.replace(before, after)
            with self.subTest(after=after), self.assertRaises(ValueError):
                self.assertNotEqual(changed, source)
                schema.library_members(changed, native)

    def test_a_library_function_may_ask_for_one_type_of_elements(self):
        native = schema.parse_source('// @native-type id=1 library=prelude/sample.xr\nstruct Sample<T> {\n}\n')[0]
        source = ('export fn sum(xs: Sample<u8>, from: i64) -> u16 {\n    return 0\n}\n'
                  'export fn wipe(xs: ref Sample<u8>) -> () {\n}\n')
        total, wipe = schema.library_members(source, native)
        self.assertEqual((total.name, total.receiver, total.element, total.result),
                         ('sum', 'READ', ('name', 'u8', ()), ('name', 'u16', ())))
        self.assertEqual((wipe.receiver, wipe.element, wipe.parameters), ('REF', ('name', 'u8', ()), []))
        for before, after in [('Sample<u8>, from', 'Other<u8>, from'), ('Sample<u8>, from', 'Sample<Byte>, from'),
                              ('Sample<u8>, from', 'Sample<T>, from'), ('sum(', 'sum<T>('), ('Sample<u8>, from', 'Sample, from')]:
            changed = source.replace(before, after)
            with self.subTest(after=after), self.assertRaises(ValueError):
                self.assertNotEqual(changed, source)
                schema.library_members(changed, native)

    def test_a_keyword_names_a_member_through_a_marker(self):
        native = schema.parse_source('// @native-type id=1 library=prelude/sample.xr\nstruct Sample<T> {\n}\n')[0]
        source = '// @member union\nexport fn unite<T>(xs: Sample<T>, other: Sample<T>) -> Sample<T> {\n}\n'
        member, = schema.library_members(source, native)
        self.assertEqual((member.name, member.function, member.receiver, member.line, member.column),
                         ('union', 'unite', 'READ', 2, 11))
        for changed in ['// @member union\n', '// @static\n' + source, '// @brief unite\n' + source,
                        '// @member union\n\nconst x = 1\n' + source]:
            with self.subTest(changed=changed), self.assertRaises(ValueError):
                schema.library_members(changed, native)

    def test_a_static_library_function_has_no_receiver(self):
        native = schema.parse_source('// @native-type id=1 library=prelude/sample.xr\nstruct Sample {\n}\n')[0]
        source = '// @static\nexport fn parse(text: string) throws(Bad) -> Sample {\n}\n'
        parse, = schema.library_members(source, native)
        self.assertEqual((parse.name, parse.function, parse.static, len(parse.parameters)), ('parse', 'parse', True, 1))
        for changed in ['// @static\n', '// @static\nconst x = 1\n' + source, source.replace('parse(', 'parse<T>('),
                        '// @brief parse\n' + source, source.replace('// @static\n', '')]:
            with self.subTest(changed=changed), self.assertRaises(ValueError):
                schema.library_members(changed, native)

    def test_a_member_has_a_form_for_each_type_of_an_argument(self):
        first = 'export fn cut(text: string, by: string, limit: i64? = null) -> Array<string> {\n    return []\n}\n'
        second = '// @form cut\nexport fn cutMatches(text: string, by: Regex, limit: i64? = null) -> Array<string> {\n    return []\n}\n'

        def member(*sources):
            with tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                for name in ('types', 'prelude'):
                    (root / 'stdlib' / name).mkdir(parents=True)
                for index, source in enumerate(sources):
                    (root / f'stdlib/prelude/sample_{index}.xr').write_text(source, encoding='utf-8')
                declared = root / 'stdlib/types/string.xr'
                files = ','.join(f'prelude/sample_{index}.xr' for index in range(len(sources)))
                declared.write_text(f'// @native-type id=2 library={files}\nstruct string {{\n}}\n', encoding='utf-8')
                native = next(native for native in schema.read_types(root, declared) if native.name == 'string')
                return next(member for member in native.members if member.name == 'cut')
        cut = member(first, second)
        self.assertEqual('(by: string | Regex, limit?: i64?) -> Array<string>', cut.signature)
        self.assertEqual([('cutMatches', 'prelude/sample_1.xr')], [(form.function, form.library) for form in cut.forms])
        for wrong in (second.replace('Array<string> {', 'string {'), second.replace('by:', 'with:'),
                      second.replace(' = null', ''), second.replace('Regex', 'string')):
            with self.subTest(source=wrong), self.assertRaisesRegex(ValueError, 'two forms of cut differ'):
                member(first, wrong)
        with self.assertRaises(ValueError):
            member(first, second.replace('export fn', 'fn'))

    def test_a_file_declares_several_types(self):
        source = ('enum Failure<T> {\n    Bad(T),\n}\n' + declared('') + '// @native-type id=2\nfn Pair<T>(count?: i64) -> (T, T)\n' +
                  declared('    @native("other_size", builtin)\n    size: i64', 'class Other {').replace('id=1', 'id=3'))
        found = schema.parse_source(source)
        self.assertEqual([(native.number, native.name, native.binder, [member.operation for member in native.members])
                          for native in found],
                         [(1, 'Sample', ('T', 'E'), []), (2, 'Pair', ('T',), []), (3, 'Other', (), ['OTHER_SIZE'])])

    def test_a_type_has_one_number_and_the_arity_of_the_prelude(self):
        with tempfile.TemporaryDirectory(prefix='xray-native-types-') as directory:
            root = Path(directory)
            for relative in ['stdlib/types/map.xr', 'stdlib/types/set.xr', 'stdlib/prelude/map.xr',
                             'stdlib/prelude/map_search.xr',
                             'stdlib/prelude/set.xr', 'stdlib/prelude/builtin_symbols.def']:
                target = root / relative
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes((ROOT / relative).read_bytes())
            self.assertEqual([native.name for _, _, native in schema.declared_types(root)], ['Map', 'Set'])
            path = root / 'stdlib/types/set.xr'
            for before, after, read in [('id=11', 'id=10', schema.declared_types),
                                        ('id=11 library=', 'id=11 file=', schema.declared_types),
                                        ('Set<T: Hashable>', 'Set<T: Hashable, U>',
                                         schema.render_types)]:
                changed = self.sources['set'].replace(before, after)
                self.assertNotEqual(changed, self.sources['set'])
                path.write_text(changed, encoding='utf-8')
                with self.subTest(after=after), self.assertRaises(ValueError):
                    read(root)

    def test_projection_omits_retired_class_and_keeps_range(self):
        outputs = schema.render(ROOT)
        prelude = outputs['src/shared/xprelude_source.inc.c']
        declarations = outputs['src/shared/xnative_registry.inc.c']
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
                             'stdlib/types/slice.xr', 'stdlib/types/thread.xr',
                             'stdlib/prelude/array.xr', 'stdlib/prelude/array_bytes.xr',
                             'stdlib/prelude/mut_slice_bytes.xr', 'stdlib/prelude/slice_bytes.xr',
                             'stdlib/prelude/array_order.xr',
                             'stdlib/prelude/array_search.xr', 'stdlib/prelude/array_text.xr',
                             'stdlib/prelude/bool.xr', 'stdlib/prelude/f64.xr', 'stdlib/prelude/functions.xr',
                             'stdlib/prelude/i64.xr',
                             'stdlib/prelude/map.xr', 'stdlib/prelude/map_search.xr', 'stdlib/prelude/regex.xr', 'stdlib/prelude/set.xr',
                             'stdlib/prelude/string.xr', 'stdlib/prelude/string_case.xr',
                             'stdlib/prelude/string_regex.xr', 'stdlib/prelude/string_replace.xr',
                             'stdlib/prelude/string_shape.xr', 'stdlib/prelude/string_trim.xr',
                             'stdlib/prelude/text.xr',
                             'stdlib/json/types.xr', 'stdlib/prelude/range.xr', 'stdlib/prelude/stringable.xr',
                             'stdlib/prelude/context_key.xr', 'stdlib/prelude/test_failure.xr',
                             'stdlib/prelude/task_failures.xr', 'stdlib/prelude/weak.xr',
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

    def test_channel_result_registry_has_exact_payload_and_variant_authority(self):
        with tempfile.TemporaryDirectory(prefix='xray-channel-results-') as directory:
            root = Path(directory)
            target = root / 'stdlib/prelude/builtin_symbols.def'
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(self.prelude, encoding='utf-8')
            _, rows = schema.channel_result_rows(root)
            self.assertEqual(rows[3:], [
                ('Recv', [('Value', 'TYPE_PARAM_0'), ('Empty', 'NONE'),
                          ('Timeout', 'NONE'), ('Closed', 'NONE')], 7, 1),
                ('SendResult', [('Sent', 'NONE'), ('Closed', 'TYPE_PARAM_0')], 8, 1),
                ('TrySendResult', [('Sent', 'NONE'), ('Closed', 'TYPE_PARAM_0'),
                                   ('Full', 'TYPE_PARAM_0')], 31, 1),
                ('Cancelled', [('Cancelled', 'NONE')], 18, 0),
                ('Timeout', [('Timeout', 'NONE')], 0, 0),
                ('TaskResult', [('Success', 'TYPE_PARAM_0'), ('Error', 'ERROR'), ('Cancelled', 'NONE')], 19, 2),
                ('NumberParseError', [('InvalidSyntax', 'NONE'), ('OutOfRange', 'NONE')], 0, 0)])
            for before, after in [('XR_BUILTIN_ENUM_VARIANT("OutOfRange", NONE)',
                                   'XR_BUILTIN_ENUM_VARIANT("OutOfRange", TYPE_PARAM_0)'),
                                  ('"Recv", 1,', '"Recv", 0,'),
                                  ('"Value", TYPE_PARAM_0', '"Value", NONE'),
                                  ('"Value", TYPE_PARAM_0', '"Other", TYPE_PARAM_0'),
                                  ('"Sent", NONE', '"Sent", TYPE_PARAM_0'),
                                  ('"SendResult", 1,', '"SendResult", 0,'),
                                  ('"TrySendResult", 1,', '"TrySendResult", 0,'),
                                  ('"Full", TYPE_PARAM_0', '"Full", NONE'),
                                  ('"Cancelled", 0,', '"Cancelled", 1,'),
                                  ('"TaskResult", 2,', '"TaskResult", 1,'),
                                  ('"Error", ERROR', '"Error", NONE'),
                                  ('XR_BUILTIN_ENUM_VARIANT("Error", ERROR)',
                                   'XR_BUILTIN_ENUM_VARIANT("Error", ERROR) XR_BUILTIN_ENUM_VARIANT("Panic", PANIC_INFO)'),
                                  ('"NumberParseError", 0,', '"NumberParseError", 1,'),
                                  ('"InvalidSyntax", NONE', '"InvalidSyntax", TYPE_PARAM_0')]:
                with self.subTest(before=before):
                    mutated = self.prelude.replace(before, after)
                    self.assertNotEqual(mutated, self.prelude)
                    target.write_text(mutated, encoding='utf-8')
                    with self.assertRaises(ValueError):
                        schema.channel_result_rows(root)
            target.write_text(self.prelude + '\nXR_BUILTIN_ENUM("Recv", 1,)\n', encoding='utf-8')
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

    def test_an_operation_says_that_it_never_allocates(self):
        text = '@native("xrt_a", never_allocates)\nfn __a(on: bool) -> f64\n'
        self.assertIn('.flags=XR_NATIVE_ENTRY_NEVER_ALLOCATES, .result=XR_NATIVE_VALUE_F64',
                      schema.render_registry(self.library(text))['src/shared/xnative_registry.inc.c'])
        for wrong in (text.replace('f64', 'string'), text.replace('"xrt_a"', '"xrt_a", suspends')):
            with self.subTest(text=wrong), self.assertRaises(ValueError):
                schema.native_declarations(self.library(wrong))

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
