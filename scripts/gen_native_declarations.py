#!/usr/bin/env python3
"""Project governed native value declarations into shared compiler metadata."""
from dataclasses import dataclass, field
import argparse
import hashlib
import json
from pathlib import Path
import re


TYPE_MARKER = re.compile(r'^// @native-type id=([1-9][0-9]*)(?: library=([a-z0-9_/.]+(?:,[a-z0-9_/.]+)*))?$', re.M)
# A function makes values of a type that has no members of its own.
TYPE_HEADER = re.compile(r'(?:(?:struct|class) (\w+)(?:<([\w: ,&=]+)>)? \{|fn (\w+)<([\w, ]+)>\(.*\) -> .+)')
# The operation of the member below. `builtin`: the compiler expands it. `unimplemented`: no back end has it.
NATIVE_MEMBER = re.compile(r'@native\("([a-z][a-z0-9_]*)", (builtin|unimplemented)\)')
# A function of the library file of a type, on one line. Its first parameter is the receiver, unless it is static.
LIBRARY_FUNCTION = re.compile(r'export fn (\w+)(?:<([^()]+)>)?\((\w+): (.*) \{')
# The function below runs when the callback of this member leaves out its last parameter.
BRIEF_MARKER = re.compile(r'// @brief (\w+)')
# The function below is the member of this name, which is a keyword and so cannot name a function.
MEMBER_MARKER = re.compile(r'// @member (\w+)')
# The function below is a form of this member for other types of its arguments.
FORM_MARKER = re.compile(r'// @form (\w+)')
# The function below is a member of the type itself, so it has no receiver.
STATIC_MARKER = '// @static'
IDENT = re.compile(r'[A-Za-z_][A-Za-z0-9_]*')
TOKENS = re.compile(r'\s*(\.\.\.|->|[A-Za-z_][A-Za-z0-9_]*(?:\.[A-Za-z_][A-Za-z0-9_]*)?|[<>()?,:|])')


def c_string(value):
    return json.dumps(value, ensure_ascii=True)


def snake(name):
    return re.sub(r'(?<=[a-z0-9])(?=[A-Z])', '_', name).lower()


def tokens(text):
    result, pos = [], 0
    while pos < len(text):
        match = TOKENS.match(text, pos)
        if not match:
            raise ValueError('invalid signature token: ' + text[pos:])
        result.append(match.group(1))
        pos = match.end()
    return result


class TypeParser:
    def __init__(self, text):
        self.items, self.pos = tokens(text), 0

    def peek(self):
        return self.items[self.pos] if self.pos < len(self.items) else None

    def take(self, value=None):
        item = self.peek()
        if item is None or value is not None and item != value:
            raise ValueError('expected ' + str(value) + ', got ' + str(item))
        self.pos += 1
        return item

    def ident(self):
        name = self.take()
        if not IDENT.fullmatch(name):
            raise ValueError('expected identifier')
        return name

    def type_name(self):
        """A name, or two with a dot between them for a type that belongs to another."""
        name = self.take()
        if not all(IDENT.fullmatch(part) for part in name.split('.')):
            raise ValueError('expected a type')
        return name

    def type(self, depth=0):
        if depth >= 64:
            raise ValueError('native signature nesting exceeds its format limit')
        if self.peek() == '(':
            self.take('(')
            children = []
            if self.peek() != ')':
                children.append(self.type(depth + 1))
                while self.peek() == ',':
                    self.take(',')
                    children.append(self.type(depth + 1))
            self.take(')')
            term = ('tuple', tuple(children))
        elif self.peek() == 'fn':
            self.take('fn')
            params = self.parameters(depth + 1)
            result = ('tuple', ())
            if self.peek() == '->':
                self.take('->')
                result = self.type(depth + 1)
            term = ('function', tuple(params), result)
        else:
            name = self.type_name()
            children = []
            if self.peek() == '<':
                self.take('<')
                children.append(self.type(depth + 1))
                while self.peek() == ',':
                    self.take(',')
                    children.append(self.type(depth + 1))
                self.take('>')
            term = ('name', name, tuple(children))
        if self.peek() == '?':
            self.take('?')
            term = ('nullable', term)
        if self.peek() == '|':
            self.take('|')
            right = self.type(depth + 1)
            term = ('union', (term,) + (right[1] if right[0] == 'union' else (right,)))
        return term

    def parameters(self, depth=0):
        """A `move` parameter takes its argument over. A library function writes `ref` for its receiver alone."""
        self.take('(')
        params = []
        while self.peek() != ')':
            variadic = self.peek() == '...'
            if variadic:
                self.take('...')
            name = self.ident()
            optional = self.peek() == '?'
            if optional:
                self.take('?')
            self.take(':')
            taken = self.peek() == 'move'
            if taken:
                self.take('move')
            term = self.type(depth + 1)
            if taken:
                term = ('move', term)
            if any(item[0] == name for item in params):
                raise ValueError('duplicate parameter: ' + name)
            params.append((name, term, optional, variadic))
            if self.peek() != ',':
                break
            self.take(',')
        self.take(')')
        return params


@dataclass
class Member:
    name: str
    signature: str
    line: int
    column: int
    receiver: str
    static: bool
    method: bool
    public: bool
    parameters: list
    result: tuple
    error: tuple = None
    operation: str = 'NONE'
    function: str = None  # of a library file, for a member that is written in the language
    brief: str = None     # the function for a callback without its last parameter
    library: str = None   # the file with the function
    forms: list = field(default_factory=list)  # the same member for other types of its arguments
    element: tuple = None  # the one type of elements that the receiver has to hold


@dataclass
class NativeType:
    number: int | str
    name: str
    binder: tuple
    line: int
    column: int
    members: list
    libraries: tuple = ()  # the files with the members that are written in the language


class TypeRows:
    """The types that declarations write, each one once. Row 0 is no type."""
    PLAIN = {'Never': 'NEVER', 'bool': 'BOOL', 'i64': 'I64', 'i32': 'I32', 'i16': 'I16', 'u64': 'U64', 'u32': 'U32',
             'u16': 'U16', 'u8': 'U8', 'f64': 'F64', 'rune': 'RUNE', 'string': 'STRING', 'Self': 'SELF'}
    MADE = {'Array': ('ARRAY', 1), 'Set': ('SET', 1), 'Slice': ('SLICE', 1), 'Ptr': ('PTR', 1),
            'MutPtr': ('MUT_PTR', 1), 'Iterator': ('ITERATOR', 2), 'Task': ('TASK', 2)}
    PARTS = 3

    def __init__(self):
        self.rows = [('NONE', 0, (), None)]

    def number(self, term, binder=(), own=None):
        """The row of a type. `binder` are the type parameters of the receiver. A capital letter that is
        not one of them is a parameter of the member; `own` collects these."""
        kind, detail, parts, name = term[0], 0, (), None
        if kind == 'name':
            name, parts = term[1], term[2]
            if name in binder:
                kind, detail = 'PARAMETER', binder.index(name)
            elif own is not None and re.fullmatch('[A-Z]', name):
                if name not in own:
                    own.append(name)
                kind, detail = 'OWN', own.index(name)
            elif name in self.PLAIN:
                kind = self.PLAIN[name]
            elif name in self.MADE:
                kind, count = self.MADE[name]
                if len(parts) == 1 and count == 2:
                    parts += (('name', 'Never', ()),)
                if len(parts) != count:
                    raise ValueError(f'{name} takes {count} type arguments')
            else:
                kind = 'NAMED'
            if kind != 'NAMED':
                name = None
            if kind in ('PARAMETER', 'OWN', *self.PLAIN.values()) and parts:
                raise ValueError(f'{term[1]} takes no type arguments')
        elif kind == 'tuple':
            kind, parts = ('TUPLE', term[1]) if term[1] else ('UNIT', ())
        elif kind == 'nullable':
            kind, parts = 'NULLABLE', (term[1],)
        elif kind == 'union':
            kind, parts = 'UNION', term[1]
        elif kind == 'function':
            kind, parts = 'FUNCTION', tuple(parameter[1] for parameter in term[1]) + (term[2],)
            detail = sum(1 << at for at, part in enumerate(parts) if part[0] == 'move')
            parts = tuple(part[1] if part[0] == 'move' else part for part in parts)
        else:
            raise ValueError(f'a native declaration cannot write a {kind} type')
        if len(parts) > self.PARTS:
            raise ValueError(f'a native declaration writes at most {self.PARTS} parts of a type')
        numbers = tuple(self.number(part, binder, own) for part in parts)
        row = (kind, detail, numbers, name)
        if row not in self.rows:
            self.rows.append(row)
        return self.rows.index(row)

    def render(self):
        lines = ['static const XrNativeShape native_shapes[] = {']
        for number, (kind, detail, parts, name) in enumerate(self.rows):
            fields = [f'.kind=XR_NATIVE_SHAPE_{kind}']
            fields += [f'.detail={detail}'] if detail else []
            fields += [f'.count={len(parts)}, .parts={{{", ".join(str(part) for part in parts)}}}'] if parts else []
            fields += [f'.name={c_string(name)}'] if name else []
            lines.append(f'    /* {number} */ {{{", ".join(fields)}}},')
        return lines + ['};']


def parameter_rows(name, parameters, binder, own, types):
    lines = [f'static const XrNativeParameter {name}[] = {{']
    for label, term, optional, variadic in parameters:
        taken = term[0] == 'move'
        number = types.number(term[1] if taken else term, binder, own)
        flags = ', '.join(str(flag).lower() for flag in (optional, variadic, taken))
        lines.append(f'    {{{c_string(label)}, {number}, {flags}}},')
    return lines + ['};']


def member_rows(stem, members, binder, types):
    """The parameters and the members of one declared type."""
    lines = []
    letters = [[] for _ in members]
    for index, (member, own) in enumerate(zip(members, letters)):
        if member.parameters:
            lines += parameter_rows(f'native_{stem}_parameters_{index}', member.parameters, binder, own, types)
        for at, form in enumerate(member.forms):
            lines += parameter_rows(f'native_{stem}_parameters_{index}_{at}', form.parameters, binder, own, types)
        if member.forms:
            lines.append(f'static const XrNativeForm native_{stem}_forms_{index}[] = {{')
            lines += [f'    {{{c_string(form.function)}, {c_string(form.library)}, native_{stem}_parameters_{index}_{at}}},'
                      for at, form in enumerate(member.forms)]
            lines.append('};')
    lines.append(f'static const XrNativeMemberDeclaration native_{stem}_members[] = {{')
    for index, (member, own) in enumerate(zip(members, letters)):
        error = types.number(member.error, binder, own) if member.error else 0
        lines.append('    {' + ', '.join([
            str(index + 1), c_string(member.name), c_string(member.signature), str(member.line), str(member.column),
            'XR_NATIVE_RECEIVER_' + member.receiver, str(member.static).lower(), str(member.method).lower(),
            str(member.public).lower(), 'XR_NATIVE_OPERATION_' + member.operation,
            f'native_{stem}_parameters_{index}' if member.parameters else 'NULL', str(len(member.parameters)),
            str(types.number(member.result, binder, own) if member.result else 0), str(error),
            *(c_string(name) if name else 'NULL' for name in (member.function, member.brief, member.library)),
            f'native_{stem}_forms_{index}' if member.forms else 'NULL', str(len(member.forms)),
            str(types.number(member.element) if member.element else 0)]) + '},')
    return lines + ['};']


def member_of(number, raw, operation='NONE'):
    """The member that one line of a type declares. `operation` is what the line above it names."""
    text = raw.split(' where ', 1)[0].strip()
    words = set()
    for word in ('private', 'static', 'ref'):
        if text.startswith(word + ' '):
            words.add(word)
            text = text[len(word) + 1:]
    match = IDENT.match(text)
    if not match or {'static', 'ref'} <= words:
        raise ValueError('invalid member: ' + raw.strip())
    parser = TypeParser(text[match.end():])
    method, parameters, result, error = parser.peek() == '(', [], ('tuple', ()), None
    if method:
        parameters = parser.parameters()
        if parser.peek() == 'throws':
            parser.take('throws')
            parser.take('(')
            error = parser.type()
            parser.take(')')
        if parser.peek() == '->':
            parser.take('->')
            result = parser.type()
    else:
        parser.take(':')
        result = parser.type()
    if parser.peek() is not None:
        raise ValueError('trailing signature tokens: ' + raw.strip())
    start = raw.index(match.group(), len(raw) - len(raw.lstrip()) + sum(len(word) + 1 for word in words))
    return Member(match.group(), raw[start + len(match.group()):].strip(), number, len(raw[:start].encode('utf-8')) + 1,
                  'REF' if 'ref' in words else 'READ', 'static' in words, method, 'private' not in words, parameters,
                  result, error, operation)


def parse_source(source):
    """The types that a file declares. The line above such a type gives its number, and the one above a member its
    operation. An enum has no number: it names errors or answers of the members, and the prelude declares it."""
    found, number, libraries, current, operation, companion = [], None, (), None, None, False
    for row, raw in enumerate(source.splitlines(), 1):
        line = raw.strip()
        mark = TYPE_MARKER.match(line)
        if mark:
            if number or current or companion:
                raise ValueError('misplaced type number: ' + line)
            number, libraries = int(mark[1]), tuple(mark[2].split(',')) if mark[2] else ()
        elif not line or line.startswith('//'):
            continue
        elif companion or not current and not number and re.fullmatch(r'enum \w+(<[\w: ,]+>)? \{', line):
            companion = line != '}'
        elif not current:
            match = TYPE_HEADER.fullmatch(line)
            if not match or not number:
                raise ValueError('expected a type with a number: ' + line)
            name, binder = match[1] or match[3], match[2] or match[4]
            current = NativeType(number, name, tuple(part.split(':')[0].strip() for part in binder.split(','))
                                 if binder else (), row, len(raw[:raw.index(name)].encode('utf-8')) + 1, [], libraries)
            found.append(current)
            number, current = None, current if match[1] else None
        elif line == '}':
            if operation:
                raise ValueError('an operation without a member: ' + operation)
            current = None
        elif line.startswith('@native'):
            match = NATIVE_MEMBER.fullmatch(line)
            if not match or operation:
                raise ValueError('misplaced or invalid operation: ' + line)
            operation = match[1].upper() if match[2] == 'builtin' else 'NONE'
        else:
            if not operation:
                raise ValueError('a member without an operation: ' + line)
            member = member_of(row, raw, operation)
            if any(other.name == member.name for other in current.members):
                raise ValueError('duplicate member: ' + member.name)
            current.members.append(member)
            operation = None
    if number or current or companion:
        raise ValueError('incomplete native type')
    return found


def optional_defaults(parameters):
    """A parameter with a default value may be left out."""
    return re.sub(r'(\w+): (\w+\??) = (?:"[^"]*"|-?\w+)(?=[,)])', r'\1?: \2', parameters)


def library_receiver(native, written, parameters):
    """The receiver that a function of a library file writes for its first parameter, and the type of the elements that
    it asks for: `Array<T>` has every array, `Array<u8>` the arrays of bytes."""
    generic = native.name + (f'<{", ".join(native.binder)}>' if native.binder else '')
    if parameters[:len(native.binder)] == list(native.binder) and re.match(re.escape(generic) + r'[,)]', written):
        return generic, None
    if len(native.binder) == 1 and not parameters:
        match = re.match(native.name + r'<(\w+)>(?=[,)])', written)
        if match and match[1] in TypeRows.PLAIN:
            return match[0], ('name', match[1], ())
    raise ValueError(f'the first parameter of a library function is the receiver {generic}: ' + written)


def library_members(source, native):
    """The members of a type that the functions of a library file make: `xs.map(f)` runs `map(xs, f)`."""
    found = []
    brief, named, form, static = None, None, None, False
    for row, raw in enumerate(source.splitlines(), 1):
        mark, name, other = (marker.fullmatch(raw) for marker in (BRIEF_MARKER, MEMBER_MARKER, FORM_MARKER))
        if mark or name or other or not raw.startswith('export '):
            if (brief or named or form or static) and raw[:1] not in ('', '/'):
                raise ValueError('a marker without a function: ' + raw)
            brief, named = mark[1] if mark else brief, name[1] if name else named
            form, static = other[1] if other else form, static or raw == STATIC_MARKER
            continue
        match = LIBRARY_FUNCTION.fullmatch(raw)
        if not match:
            raise ValueError('a library file of a type exports one-line functions: ' + raw)
        if named and (static or brief or form):
            raise ValueError('a function has one marker: ' + raw)
        if static:
            if brief or form or native.binder or match[2]:
                raise ValueError('a static function of a library is not generic and has no other form: ' + raw)
            member = member_of(row, f'static {match[1]}(' + optional_defaults(f'{match[3]}: {match[4]}'))
            member.column, member.function, static = match.start(1) + 1, match[1], False
            found.append(member)
            continue
        parameters = [part.split(':')[0].strip() for part in (match[2] or '').split(',') if part]
        mode, rest = 'ref ' if match[4].startswith('ref ') else '', match[4].removeprefix('ref ')
        receiver, element = library_receiver(native, rest, parameters)
        rest = optional_defaults(rest[len(receiver):].removeprefix(', '))
        member = member_of(row, mode + (named or match[1]) + '(' + rest)
        member.element = element
        named = None
        member.column, member.function = match.start(1) + 1, match[1]
        if brief:
            whole = next((other for other in found if other.name == brief), None)
            if not whole or whole.brief or not brief_form(whole, member):
                raise ValueError(f'{match[1]} is not {brief} with a shorter callback or none')
            whole.brief, brief = match[1], None
            continue
        member.name, form = form or member.name, None
        found.append(member)
    if brief or named or form or static:
        raise ValueError('a marker without a function')
    return found


def brief_form(whole, brief):
    """Whether one function does what the other does without the callback, its first parameter, or for a callback that
    leaves out its own last parameter. A callback that may be left out is optional from here on."""
    name, term, *rest = whole.parameters[0] if whole.parameters else ('', ('name', '', ()))
    if term[0] != 'function' or (whole.result, whole.receiver) != (brief.result, brief.receiver):
        return False
    if brief.parameters == whole.parameters[1:]:
        whole.parameters[0] = (name, term, True, False)
        whole.signature = whole.signature.replace(f'({name}: ', f'({name}?: ', 1)
        return True
    return len(term[1]) > 1 and brief.parameters == \
        [(name, ('function', term[1][:-1], term[2]), *rest)] + whole.parameters[1:]


def type_text(term):
    """A type as a signature spells it."""
    kind = term[0]
    if kind == 'name':
        return term[1] + (f'<{", ".join(map(type_text, term[2]))}>' if term[2] else '')
    if kind == 'nullable':
        return type_text(term[1]) + '?'
    if kind == 'function' and term[2] != ('tuple', ()):
        return f'fn({", ".join(type_text(parameter[1]) for parameter in term[1])}) -> {type_text(term[2])}'
    raise ValueError(f'a form of a member cannot take a {kind} type')


def another_form(known, member):
    """Make a function the form of a member for other types of its arguments. The first argument has a type of its
    own, or the same one as in the form before while a later argument differs."""
    def rest(form):
        return ([(name, *flags) for name, _, *flags in form.parameters], form.result, form.error, form.receiver,
                form.static)
    earlier = [known, *known.forms]
    kinds = [tuple(term for _, term, *_ in form.parameters) for form in (*earlier, member)]
    if rest(known) != rest(member) or known.brief or known.error or kinds[-1] in kinds[:-1] or not kinds[-1]:
        raise ValueError(f'two forms of {known.name} differ in more than the types of the arguments')
    known.forms.append(member)
    parts = []
    for (name, _, optional, _), *terms in zip(known.parameters, *kinds):
        parts.append(f'{name}{"?" if optional else ""}: {" | ".join(dict.fromkeys(map(type_text, terms)))}')
    known.signature = f'({", ".join(parts)}) -> {type_text(known.result)}'


def read_types(root, path):
    """The types that a file declares, with the members that the language writes behind the native ones."""
    source = path.read_text(encoding='utf-8').replace('\r\n', '\n')
    if source.count('@native-type') != len(TYPE_MARKER.findall(source)):
        raise ValueError(f'{path.name}: a malformed @native-type line')
    types = parse_source(source)
    for native in types:
        for library in native.libraries:
            members = library_members((root / 'stdlib' / library).read_text(encoding='utf-8').replace('\r\n', '\n'), native)
            for member in members:
                member.library = library
                known = next((other for other in native.members if other.name == member.name), None)
                if known:
                    another_form(known, member)
                else:
                    native.members.append(member)
        if len({member.name for member in native.members}) != len(native.members):
            raise ValueError('duplicate member of ' + native.name)
    return types


def declared_types(root):
    """Every type of the standard library that has a number, with its path and source."""
    found = [(path, source, native) for path in sorted((root / 'stdlib/types').glob('*.xr'))
             for source in [path.read_text(encoding='utf-8').replace('\r\n', '\n')] if '@native-type' in source
             for native in read_types(root, path)]
    if len({native.number for _, _, native in found}) != len(found):
        raise ValueError('two types have one number')
    return sorted(found, key=lambda row: row[2].number)


def type_row(native, kind, source, identity, text, types):
    """The arrays that the row of one type refers to, and the row itself."""
    stem, lines = snake(native.name.strip('_')), []
    if native.members:
        lines += member_rows(stem, native.members, native.binder, types)
    if native.binder:
        lines.append(f'static const char *const native_{stem}_type_parameters[] = ' +
                     '{' + ', '.join(c_string(name) for name in native.binder) + '};')
    digest = ', '.join(str(byte) for byte in hashlib.sha256(text.encode('utf-8')).digest())
    return lines, [
        f'    [{native.number}] = {{{native.number}, XR_NATIVE_DECLARATION_{kind}, {c_string(native.name)}, ' +
        (f'native_{stem}_type_parameters' if native.binder else 'NULL') + f', {len(native.binder)},',
        f'        {c_string(source)}, {c_string(identity)}, {{{{{digest}}}}},',
        f'        {native.line}, {native.column}, ' +
        (f'native_{stem}_members' if native.members else 'NULL') + f', {len(native.members)}}},']


def render_types(root):
    """The table of the types that have a number, with everything that its rows refer to."""
    prelude = (root / 'stdlib/prelude/builtin_symbols.def').read_text(encoding='utf-8')
    types, lines, table = TypeRows(), [], []
    for path, source, native in declared_types(root):
        for arity in re.findall(rf'XR_BUILTIN_(?:PRELUDE_)?TYPE\("{native.name}",\s*(\d+)', prelude):
            if int(arity) != len(native.binder):
                raise ValueError(f'the prelude registers {native.name} with another number of type parameters')
        parts = type_row(native, 'VALUE', path.relative_to(root).as_posix(), 'xray-native:prelude/' + native.name,
                         source, types)
        lines, table = lines + parts[0], table + parts[1]
    text, enums = prelude_enums(root)
    for native in enums:
        parts = type_row(native, 'VALUE', 'stdlib/prelude/builtin_symbols.def', 'xray-native:prelude/' + native.name,
                         text, types)
        lines, table = lines + parts[0], table + parts[1]
    core = (root / 'stdlib/defs/core.def').read_text(encoding='utf-8')
    storage, classes = storage_classes(root)
    for module, name, identity in classes:
        table += type_row(NativeType(identity, name, (), 0, 0, []), 'STORAGE', 'stdlib/defs/core.def',
                          f'xray.native-type.v1/{module}/{name}', core, types)[1]
    return [*types.render(), *lines, 'static const XrNativeTypeDeclaration native_types[] = {', *table, '};', *storage]


def variant_member(number, raw, name, parameters=()):
    """A variant of an enum the prelude declares."""
    return Member(name, name, number, raw.index(name) + 1, 'READ', True, False, True, list(parameters), None)


def channel_result_rows(root):
    prelude = (root / 'stdlib/prelude/builtin_symbols.def').read_text(encoding='utf-8').replace('\r\n', '\n')
    rows = [('Utf8Error', [('InvalidUtf8','NONE')], 17, 0),
            ('Ordering', [('Relaxed','NONE'),('Acquire','NONE'),('Release','NONE'),('AcquireRelease','NONE'),('SeqCst','NONE')], 4, 0),
            ('CryptoError', [('InvalidLength','NONE')], 0, 0),
            ('Recv', [('Value','TYPE_PARAM_0'),('Empty','NONE'),('Timeout','NONE'),('Closed','NONE')], 7, 1),
            ('SendResult', [('Sent','NONE'),('Closed','TYPE_PARAM_0')], 8, 1),
            ('TrySendResult', [('Sent','NONE'),('Closed','TYPE_PARAM_0'),('Full','TYPE_PARAM_0')], 31, 1),
            ('Cancelled', [('Cancelled','NONE')], 18, 0),
            ('Timeout', [('Timeout','NONE')], 0, 0),
            ('TaskResult', [('Success','TYPE_PARAM_0'),('Error','ERROR'),('Cancelled','NONE')], 19, 2),
            ('NumberParseError', [('InvalidSyntax','NONE'),('OutOfRange','NONE')], 0, 0)]
    for name, variants, _, arity in rows:
        registrations = re.findall(r'^\s*XR_BUILTIN_ENUM\(\s*"'+name+r'"', prelude, re.M)
        matches = list(re.finditer(r'XR_BUILTIN_ENUM\("'+name+r'",\s*'+str(arity)+r',', prelude))
        if len(registrations)!=1 or len(matches)!=1: raise ValueError('prelude needs one exact enum binding: '+name)
        tail=prelude[matches[0].end():];depth=1;end=0
        for end,ch in enumerate(tail):
            if ch=='(':depth+=1
            elif ch==')':
                depth-=1
                if not depth:break
        fixed=''.join('XR_BUILTIN_ENUM_VARIANT("'+variant+'",'+payload+')' for variant,payload in variants)
        if ''.join(tail[:end].split())!=fixed: raise ValueError('prelude enum inventory differs: '+name)
    return prelude, rows


def prelude_enums(root):
    """The enums of the prelude that have a number, with the source that declares them."""
    prelude, rows = channel_result_rows(root)
    source, found = prelude.splitlines(), []
    fields = {'TYPE_PARAM_0': [('value', ('name', 'T', ()), False, False)],
              'ERROR': [('error', ('name', 'E', ()), False, False)], 'NONE': []}
    for name, variants, number, arity in rows:
        if not number:
            continue
        line = next(at for at, raw in enumerate(source, 1) if f'XR_BUILTIN_ENUM("{name}",' in raw)
        members = []
        for variant, payload in variants:
            pattern = re.compile(rf'XR_BUILTIN_ENUM_VARIANT\("{variant}",\s*{payload}\)')
            at = next(at for at, raw in enumerate(source, 1) if at >= line and pattern.search(raw))
            members.append(variant_member(at, source[at - 1], variant, fields[payload]))
        found.append(NativeType(number, name, ('T', 'E')[:arity], line, source[line - 1].index(name) + 1, members))
    return prelude, sorted(found, key=lambda native: native.number)


def prelude_declaration_rows(root):
    text = (root/'stdlib/prelude/builtin_symbols.def').read_text(encoding='utf-8')
    rows = re.findall(r'XR_BUILTIN_PRELUDE_DECLARATION\(\s*"([A-Za-z_][A-Za-z_0-9]*)"\s*,\s*"([A-Za-z_][A-Za-z_0-9]*)"\s*\)', text)
    names = [name for name, _ in rows]
    if len(names) != len(set(names)):
        raise ValueError('duplicate builtin prelude declaration')
    for name in ('Path', 'Duration'):
        if names.count(name) != 1:
            raise ValueError(f'{name} requires one builtin prelude declaration route')
    return rows


PRELUDE_FUNCTIONS = 'prelude/functions.xr'


def prelude_function_names(root):
    """The functions of the prelude that are written in the language."""
    text = (root / 'stdlib/prelude/builtin_symbols.def').read_text(encoding='utf-8')
    names = re.findall(r'^XR_BUILTIN_PRELUDE_FUNCTION\("([A-Za-z_][A-Za-z_0-9]*)"\)$', text, re.M)
    source = (root / 'stdlib' / PRELUDE_FUNCTIONS).read_text(encoding='utf-8')
    exported = re.findall(r'^export fn ([A-Za-z_][A-Za-z_0-9]*)', source, re.M)
    if not names or names != exported:
        raise ValueError(f'builtin_symbols.def must name the exports of {PRELUDE_FUNCTIONS} in their order')
    return names


TEST_FAILURE_SOURCE = 'stdlib/prelude/test_failure.xr'


def test_failure_declaration(root):
    failure = (root / TEST_FAILURE_SOURCE).read_text(encoding='utf-8')
    declaration = re.sub(r'//[^\n]*', '', failure)
    normalized = ' '.join(declaration.split())
    if normalized != (
            'export enum TestFailure { Failed { message: string, line: i64, column: i64 } }'):
        raise ValueError('TestFailure must carry the message and source location')
    core = (root / 'src/xir/xcore_declarations.xr').read_text(encoding='utf-8')
    if normalized not in core.splitlines():
        raise ValueError('isolated assertion factory disagrees with the TestFailure prelude declaration')
    line = declaration.count('\n', 0, declaration.index('export')) + 1
    return failure, line, ('TestFailure', [('Failed', 'TEST_FAILURE')], 0, 0)


TASK_FAILURES_SOURCE = 'stdlib/prelude/task_failures.xr'


def task_failures_declaration(root):
    """What an isolated scope throws, and the entries that it lists."""
    source = (root / TASK_FAILURES_SOURCE).read_text(encoding='utf-8')
    lines = source.splitlines()
    entry = next((n for n, line in enumerate(lines, 1) if line == 'export struct TaskFailure<E: Error> {'), 0)
    line = next((n for n, line in enumerate(lines, 1)
                 if line == 'export enum TaskFailures<E: Error> { Failed { errors: Array<TaskFailure<E>> } }'), 0)
    if not entry or lines[entry:entry + 4] != ['    name: string', '    position: i64', '    error: E', '}'] or not line:
        raise ValueError('TaskFailures must list the name, position and error of every member that failed')
    return source, entry, line


def embedded(source):
    """The declarations without the lines that only comment on them.

    The prelude is one C literal, and a compiler need not take more than 4095
    characters in one.
    """
    return ''.join(line for line in source.splitlines(keepends=True) if not line.lstrip().startswith('//'))


def render_prelude_source(root):
    """Project complete governed enum definitions through ordinary Source checking."""
    prelude,rows=channel_result_rows(root);digest=hashlib.sha256(prelude.encode('utf-8')).digest()
    text='// builtin_symbols.def sha256 '+digest.hex()+'\n'
    for name, variants, _, arity in rows:
        payloads={'TYPE_PARAM_0':' { value: T }', 'ERROR':' { error: E }', 'NONE':''}
        values=[variant+payloads[payload] for variant,payload in variants]
        suffix='<T, E: Error>' if arity==2 else '<T>' if arity else ''
        text+='export enum '+name+suffix+' { '+', '.join(values)+' }\n'
    failure, _, row = test_failure_declaration(root)
    text += '// test_failure.xr sha256 ' + hashlib.sha256(failure.encode('utf-8')).hexdigest() + '\n' + embedded(failure)
    rows.append(row)
    range_source=(root/'stdlib/prelude/range.xr').read_text(encoding='utf-8').replace('\r\n','\n')
    range_digest=hashlib.sha256(range_source.encode('utf-8')).digest()
    text+='// range.xr sha256 '+range_digest.hex()+'\n'+embedded(range_source)
    stringable_source=(root/'stdlib/prelude/stringable.xr').read_text(encoding='utf-8').replace('\r\n','\n')
    text+='// stringable.xr sha256 '+hashlib.sha256(stringable_source.encode('utf-8')).hexdigest()+'\n'+embedded(stringable_source)
    key_source = (root / 'stdlib/prelude/context_key.xr').read_text(encoding='utf-8')
    text += '// context_key.xr sha256 ' + hashlib.sha256(key_source.encode('utf-8')).hexdigest() + '\n' + embedded(key_source)
    weak_source = (root / 'stdlib/prelude/weak.xr').read_text(encoding='utf-8')
    text += '// weak.xr sha256 ' + hashlib.sha256(weak_source.encode('utf-8')).hexdigest() + '\n' + embedded(weak_source)
    failures, _, _ = task_failures_declaration(root)
    text += '// task_failures.xr sha256 ' + hashlib.sha256(failures.encode('utf-8')).hexdigest() + '\n' + embedded(failures)
    lines=['/* Generated by gen_native_declarations.py; do not edit. */']
    json_logical = 'json/types.xr'
    json_types = (root / 'stdlib' / json_logical).read_text(encoding='utf-8')
    lines.extend([
        'static const char xir_json_types_logical[] = ' + c_string(json_logical) + ';',
        'static const char xir_json_types_canonical[] = ' +
        c_string(f'stdlib-module-v1:module=4:json:path={len(json_logical)}:{json_logical}') + ';',
        'static const char xir_json_types_source[] = ' + c_string(json_types) + ';',
    ])
    source = re.sub(r'//[^\n]*', '', json_types).strip()
    json_enums = {}
    identifier = r'[A-Za-z_][A-Za-z_0-9]*'
    while source.startswith('export enum'):
        declaration = re.match(rf'export\s+enum\s+({identifier})\s*\{{([^{{}}]*)\}}', source)
        if not declaration:
            raise ValueError('expected a public JSON enum declaration')
        name, body = declaration.groups()
        variants = [v.strip() for v in body.strip().removesuffix(',').split(',')]
        if (name in json_enums or not all(re.fullmatch(identifier, v) for v in variants)
                or len(set(variants)) != len(variants)):
            raise ValueError(f'invalid JSON enum declaration: {name}')
        json_enums[name] = variants
        source = source[declaration.end():].lstrip()
    if set(json_enums) != {'ParseError', 'UnknownFields', 'EncodeError', 'PathError'}:
        raise ValueError('expected ParseError, UnknownFields, EncodeError, and PathError in json/types.xr')
    if not re.fullmatch(r'export\s+struct\s+WithRest\s*<\s*T\s*>\s*\{'
                        r'\s*value\s*:\s*T\s+rest\s*:\s*JSON\.Object\s*\}', source):
        raise ValueError('expected the public JSON.WithRest<T> record in json/types.xr')
    for name, variants in json_enums.items():
        lines.append(f'static const char *const xir_json_{name}_variants[] = {{' +
                     ', '.join(c_string(v) for v in variants) + '};')
    lines.append('static const XirPreludeEnum xir_json_enums[] = {')
    for name, variants in json_enums.items():
        lines.append(f'    {{.name={c_string(name)}, .variant_count={len(variants)}, ' +
                     f'.variants=xir_json_{name}_variants}},')
    lines.append('};')
    for index, (_, variants, _, _) in enumerate(rows):
        lines.append('static const char *const xir_prelude_variants_'+str(index)+'[] = {'+', '.join(c_string(v) for v,_ in variants)+'};')
    lines.append('static const XirPreludeEnum xir_prelude_enums[] = {')
    for index,(name,variants,native_id,arity) in enumerate(rows):
        field_count=sum(3 if payload == 'TEST_FAILURE' else int(payload != 'NONE') for _,payload in variants)
        lines.append('    {'+c_string(name)+', '+str(native_id)+', '+str(len(variants))+', '+str(arity)+', '+str(field_count)+', xir_prelude_variants_'+str(index)+'},')
    lines += ['};','static const XirPreludeSource xir_prelude_source = {','    '+c_string(text)+',',
              '    {'+', '.join(str(byte) for byte in digest)+'},','    xir_prelude_enums, '+str(len(rows))+',',
              '    {'+', '.join(str(byte) for byte in range_digest)+'}', '};']
    lines.append('static inline const char *xir_prelude_declaration_module(const char *name) {')
    lines.append('    if (!name) return NULL;')
    for name, module in prelude_declaration_rows(root):
        lines.append('    if (!strcmp(name,'+c_string(name)+')) return '+c_string(module)+';')
    lines += ['    return NULL;', '}']
    lines += [f'static const char xir_prelude_functions_file[] = {c_string(PRELUDE_FUNCTIONS)};',
              'static inline bool xir_prelude_function(const char *name) {',
              '    return name && (' + ' || '.join(f'!strcmp(name, {c_string(name)})' for name in prelude_function_names(root)) + ');',
              '}']
    return '\n'.join(lines)+'\n'


def render_operations(root):
    """The number of every operation of a built-in type; the declarations of the library number the others."""
    names = dict.fromkeys(member.operation for _, _, native in declared_types(root) for member in native.members
                          if member.operation != 'NONE')
    return '\n'.join([
        '/* Generated by gen_native_declarations.py from the declarations of the built-in types; do not edit. */',
        '#ifndef XNATIVE_OPERATIONS_GEN_H', '#define XNATIVE_OPERATIONS_GEN_H', 'typedef enum XrNativeOperation {',
        *(f'    XR_NATIVE_OPERATION_{name},' for name in ['NONE', *names]), '    XR_NATIVE_OPERATION_COUNT',
        '} XrNativeOperation;', '#endif', ''])


def storage_classes(root):
    """The storage classes that the host owns: the table of the module that alone may name each, and the ones with a
    number of their own. The distinguished buffer type has none."""
    from stdlibgen import parse_native_classes
    entries = {entry.name: entry for entry in parse_native_classes(root) if entry.visibility == 'internal'}
    identities = {'__BufferStorage': ('mem', '0'),
                  '__NetConnStorage': ('net', 'XR_NATIVE_DECLARATION_NET_CONN_STORAGE'),
                  '__NetListenerStorage': ('net', 'XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE'),
                  '__TlsContextStorage': ('net', 'XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE'),
                  '__FileStorage': ('io', 'XR_NATIVE_DECLARATION_FILE_STORAGE')}
    if entries.keys() != identities.keys():
        raise ValueError('the storage classes of the library differ from the ones with an identity')
    for name, entry in entries.items():
        hosted = name == '__FileStorage'
        if entry.module != identities[name][0] or entry.source_wrapper is None or entry.host_storage != hosted:
            raise ValueError('a storage class differs from its declaration: ' + name)
    lines = ['static const XrInternalStorageType native_storage_types[] = {']
    lines += [f'    {{{c_string(module)}, {c_string(name)}, {identity}, XR_INTERNAL_STORAGE_' +
              ('BUFFER' if identity == '0' else 'NOMINAL') + '},' for name, (module, identity) in identities.items()]
    return lines + ['};'], [(module, name, identity) for name, (module, identity) in identities.items() if identity != '0']


NATIVE_DECLARATION = re.compile(
    r'@native\("(?P<symbol>[A-Za-z][A-Za-z0-9_.]*)"(?P<flags>(?:, [a-z_]+)*)\)\n'
    r'(?P<export>export )?fn (?P<name>\w+)\((?P<parameters>(?:[^()\n]|\(\))*)\)(?: -> (?P<result>[\w<>.]+)(?P<nullable>\??)'
    r'(?: from (?P<lender>\w+))?)?\n')
# Source type: registry value, C parameter, C result, argument from the VM
# window, result into the VM window.
NATIVE_VALUES = {
    'bool': ('BOOL', 'bool ', 'bool ', 'window[%d].bits != 0', '.bits = %s'),
    'i64': ('I64', 'int64_t ', 'int64_t ', 'xr_rbc_signed(window[%d].bits)', '.bits = (uint64_t)%s'),
    'f64': ('F64', 'double ', 'double ', 'xr_rbc_float(window[%d].bits)', '.bits = xr_rbc_float_bits(%s)'),
    'string': ('STRING', 'const struct XrtStringBacking *', 'struct XrtManagedHeader *',
               '(const XrtStringBacking *)window[%d].string', '.string = %s'),
    **{f'Array<{element}>': (value, 'const struct XrtManagedHeader *', 'struct XrtManagedHeader *',
                             'window[%d].array', '.array = %s')
       for element, value in (('u8', 'BYTES'), ('string', 'STRINGS'), ('i64', 'INTS'), ('f64', 'FLOATS'))},
    **{storage: ('CLASS + (int)XR_NATIVE_DECLARATION_' + identity, 'const struct XrtManagedHeader *',
                 'struct XrtManagedHeader *', 'window[%d].array', '.array = %s')
       for storage, identity in (('__FileStorage', 'FILE_STORAGE'), ('__NetConnStorage', 'NET_CONN_STORAGE'),
                                 ('__NetListenerStorage', 'NET_LISTENER_STORAGE'),
                                 ('__TlsContextStorage', 'TLS_CONTEXT_STORAGE'),
                                 ('__BufferStorage', 'BUFFER_STORAGE'),
                                 ('Ptr<u8>', 'BUFFER_PTR'), ('MutPtr<u8>', 'BUFFER_MUT_PTR'))},
    # No C function takes or returns one of these.
    **{kind: (value, None, None, None, None)
       for kind, value in (('escaping fn()', 'HANDLER'), ('Slice<u8>', 'BYTE_VIEW'),
                           ('MutSlice<u8>', 'MUT_BYTE_VIEW'), ('ref Buffer', 'BUFFER_REF'),
                           ('JSON.Value', 'JSON'), ('Array<JSON.Value>', 'JSON_ARRAY'),
                           ('JSON.Object', 'JSON_OBJECT'))},
}
NATIVE_FLAGS = {'ctfe': 'XR_NATIVE_ENTRY_CTFE', 'counts_values': 'XR_NATIVE_ENTRY_COUNTS_VALUES',
                'suspends': 'XR_NATIVE_ENTRY_SUSPENDS', 'target': 'XR_NATIVE_ENTRY_TARGET',
                'main': 'XR_NATIVE_ENTRY_MAIN', 'unimplemented': 'XR_NATIVE_ENTRY_UNIMPLEMENTED',
                'builtin': 'XR_NATIVE_ENTRY_BUILTIN', 'never_allocates': 'XR_NATIVE_ENTRY_NEVER_ALLOCATES'}
# What a declaration has instead of a C function.
NATIVE_WITHOUT_FUNCTION = {'target', 'unimplemented', 'builtin'}
NATIVE_FIRST = 1024
NATIVE_PARAMETERS = 9


def native_target_fact(root, symbol):
    """The query and the value that a target fact such as os.Windows names."""
    registry = (root / 'src/shared/xr_target_query_registry_gen.h').read_text(encoding='utf-8')
    query, _, member = symbol.partition('.')
    prefix = {'os': 'OPERATING_SYSTEM', 'arch': 'ARCHITECTURE'}.get(query)
    value = re.search(r'\{"' + re.escape(member) + r'", (XR_TARGET_QUERY_VALUE_' + query.upper() + r'_\w+)\}', registry)
    if not prefix or not value:
        raise ValueError(f'{symbol} is not a target fact')
    return f'XR_TARGET_QUERY_{prefix}, {value[1]}'


def native_declarations(root):
    """Every @native declaration of the standard library, in its numbering order."""
    found, symbols = [], set()
    library = root / 'stdlib'
    for path in sorted(library.glob('*/*.xr')):
        text = path.read_text(encoding='utf-8')
        relative = path.relative_to(library).as_posix()
        module = relative.split('/')[0]
        if module == 'types':
            continue
        rows = list(NATIVE_DECLARATION.finditer(text))
        if len(rows) != len(re.findall(r'^\s*@native\b', text, re.M)):
            raise ValueError(f'{relative}: @native needs "symbol" and a one-line fn without a body')
        for row in rows:
            where = f'{relative}: {row["name"]}'
            parameters = [part.split(': ') for part in row['parameters'].split(', ')] if row['parameters'] else []
            flags = row['flags'].split(', ')[1:]
            if any(len(part) != 2 or part[1] not in NATIVE_VALUES for part in parameters) or \
                    len(parameters) > NATIVE_PARAMETERS or (row['result'] and row['result'] not in NATIVE_VALUES):
                raise ValueError(f'{where}: a native operation takes at most {NATIVE_PARAMETERS} and returns one of ' +
                                 ', '.join(NATIVE_VALUES))
            if row['nullable'] and row['result'] in ('bool', 'i64', 'f64'):
                raise ValueError(where + ': a scalar result cannot be null')
            if any(flag not in NATIVE_FLAGS for flag in flags) or len(set(flags)) != len(flags):
                raise ValueError(where + ': unknown or repeated @native option')
            if 'ctfe' in flags and {'suspends', 'main', 'unimplemented', 'builtin'} & set(flags):
                raise ValueError(where + ': a constant expression cannot call it')
            if 'never_allocates' in flags and ('suspends' in flags or row['result'] not in (None, 'bool', 'i64', 'f64')):
                raise ValueError(where + ': a wait and a result with storage of its own allocate')
            if len(NATIVE_WITHOUT_FUNCTION & set(flags)) > 1:
                raise ValueError(where + ': target, unimplemented and builtin exclude each other')
            if row['export'] and 'builtin' not in flags:
                raise ValueError(where + ': only a builtin declaration, which names no C function, can be exported')
            kinds = [part[1] for part in parameters] + ([row['result']] if row['result'] else [])
            if not NATIVE_WITHOUT_FUNCTION & set(flags) and any(not NATIVE_VALUES[kind][1] for kind in kinds):
                raise ValueError(where + ': no C function takes or returns a value of this type')
            names = [part[0] for part in parameters]
            if row['lender'] and row['lender'] not in names:
                raise ValueError(where + ': the result borrows from a parameter')
            if row['result'] in ('Slice<u8>', 'MutSlice<u8>') and not row['lender']:
                raise ValueError(where + ': a view says which parameter it borrows from')
            if 'suspends' in flags and not row['result'] and [part[1] for part in parameters] == ['i64'] and \
                    parameters[0][0] != 'milliseconds':
                raise ValueError(where + ': a wait for one number is a delay in milliseconds')
            if 'target' in flags:
                if flags != ['target'] or parameters or row['result'] != 'bool':
                    raise ValueError(where + ': a target fact has no other option and no parameter, and returns bool')
            elif not re.fullmatch('[a-z][a-z0-9_]*', row['symbol']) or row['symbol'] in symbols:
                raise ValueError(where + ': the C function has another name style or already implements a declaration')
            symbols.add(row['symbol'])
            identity = f'stdlib-module-v1:module={len(module)}:{module}:path={len(relative)}:{relative}'
            found.append((row['symbol'], identity, row['name'], parameters, row['result'], bool(row['nullable']), flags,
                          names.index(row['lender']) + 1 if row['lender'] else 0))
    return found


def render_registry(root, types=()):
    """One table row for every declaration, after the table of `types`; one C prototype and one VM call for each that
    has a C function."""
    note = '/* Generated by gen_native_declarations.py from @native declarations; do not edit. */'
    table = ['static const XrNativeEntry native_entries[] = {']
    header = [note, '#ifndef XRAY_NATIVE_ENTRIES_H', '#define XRAY_NATIVE_ENTRIES_H', '#include "xray_export.h"',
              '#include <stdbool.h>', '#include <stdint.h>', '#ifdef __cplusplus', 'extern "C" {', '#endif',
              'struct XrtBoundClass;', 'struct XrtManagedHeader;', 'struct XrtNativeWait;', 'struct XrtStringBacking;']
    calls = [note, '/* A result replaces window[0]. The arguments follow it, then the source location. */',
             'static bool rbc_call_native_entry(uint32_t id, XrRbcRegister *window, uint64_t locations,',
             '    XrtNativeWait *wait, const XrtBoundClass *made) {',
             '    switch (id) {']
    for number, (symbol, module, name, parameters, result, nullable, flags, lender) in \
            enumerate(native_declarations(root), NATIVE_FIRST):
        table += [f'    {{.symbol={c_string(symbol)}, .module={c_string(module)}, .name={c_string(name)},',
                  '        ' + (f'.flags={" | ".join(NATIVE_FLAGS[flag] for flag in flags)}, ' if flags else '') +
                  f'.result=XR_NATIVE_VALUE_{NATIVE_VALUES[result][0] if result else "UNIT"}' +
                  (', .nullable=true' if nullable else '') + (f', .lender={lender}' if lender else '') +
                  (f', .parameter_count={len(parameters)}, .parameters={{' +
                   ', '.join('XR_NATIVE_VALUE_' + NATIVE_VALUES[kind][0] for _, kind in parameters) + '}'
                   if parameters else '') +
                  (f', .target={{{native_target_fact(root, symbol)}}}' if 'target' in flags else '') + '},']
        if NATIVE_WITHOUT_FUNCTION & set(flags):
            continue
        makes = result and NATIVE_VALUES[result][0].startswith('CLASS')
        waits = 'suspends' in flags
        formals = ('struct XrtNativeWait *wait, ' if waits else '') + ('struct XrtBoundClass made, ' if makes else '') + \
            ''.join(f'{NATIVE_VALUES[kind][1]}{formal}, ' for formal, kind in parameters)
        header.append(f'XRAY_API {NATIVE_VALUES[result][2] if result else "void "}{symbol}({formals}uint32_t source_id);')
        location = f'window[{len(parameters) + 1}].bits'
        actuals = ''.join(NATIVE_VALUES[kind][3] % at + ', ' for at, (_, kind) in enumerate(parameters, 1))
        call = f'{symbol}({"wait, " if waits else ""}{"*made, " if makes else ""}{actuals}(uint32_t){location})'
        calls += [f'    case {number}:', f'        if ({location} > locations) return false;',
                  '        ' + ('window[0]' + NATIVE_VALUES[result][4] % call if result else call) + ';',
                  '        return true;']
    return {'src/shared/xnative_registry.inc.c': '\n'.join([note, *types, *table, '};']) + '\n',
            'include/xray_native_entries.h': '\n'.join(header + ['#ifdef __cplusplus', '}', '#endif', '#endif']) + '\n',
            'src/vm/register/xrbc_native_entries.inc.c':
                '\n'.join(calls + ['    default: return false;', '    }', '}']) + '\n'}


def render(root):
    import sys
    sys.path.insert(0, str(root / 'tools' / 'stdlibgen'))
    return {'src/shared/xprelude_source.inc.c': render_prelude_source(root),
            'src/shared/xnative_operations_gen.h': render_operations(root),
            **render_registry(root, render_types(root))}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root', type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()
    try:
        outputs = render(args.root)
        for relative, text in outputs.items():
            path = args.root / relative
            if args.check:
                if not path.exists() or path.read_text(encoding='utf-8') != text:
                    raise ValueError('stale generated native declaration: ' + relative)
            elif not path.exists() or path.read_text(encoding='utf-8') != text:
                path.write_text(text, encoding='utf-8', newline='\n')
    except (ValueError, OSError) as error:
        parser.exit(1, str(error) + '\n')


if __name__ == '__main__':
    main()
