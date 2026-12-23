#!/usr/bin/env python3
"""Project governed native value declarations into shared compiler metadata."""
from dataclasses import dataclass
import argparse
import hashlib
import json
from pathlib import Path
import re


TYPE_MARKER = re.compile(r'^\s*//\s*@native-type\s+id=([1-9][0-9]*)\s*$', re.M)
OP_MARKER = re.compile(r'// @native-operation ([A-Z][A-Z_0-9]*)\b')
# The operation of the member below. `builtin`: the compiler expands it. `unimplemented`: no back end has it.
NATIVE_MEMBER = re.compile(r'@native\("([a-z][a-z0-9_]*)", (builtin|unimplemented)\)')
IDENT = re.compile(r'[A-Za-z_][A-Za-z0-9_]*')
TOKENS = re.compile(r'\s*(\.\.\.|->|[A-Za-z_][A-Za-z0-9_]*|[<>()?,:|])')


def c_string(value):
    return json.dumps(value, ensure_ascii=True)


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
            params = self.parameters(depth + 1, modes=True)
            result = ('tuple', ())
            if self.peek() == '->':
                self.take('->')
                result = self.type(depth + 1)
            term = ('function', tuple(params), result)
        else:
            name = self.ident()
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

    def parameters(self, depth=0, modes=False):
        """Only a function type may say that its function takes an argument over."""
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
            taken = modes and self.peek() == 'move'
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


class TypeRows:
    """The types that declarations write, each one once. Row 0 is no type."""
    PLAIN = {'Never': 'NEVER', 'bool': 'BOOL', 'i64': 'I64', 'u8': 'U8', 'u32': 'U32', 'f64': 'F64', 'rune': 'RUNE',
             'string': 'STRING', 'Self': 'SELF'}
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


def member_rows(stem, members, binder, types):
    """The parameters and the members of one declared type."""
    lines = []
    letters = [[] for _ in members]
    for index, (member, own) in enumerate(zip(members, letters)):
        if member.parameters:
            lines.append(f'static const XrNativeParameter xr_native_{stem}_parameters_{index}[] = {{')
            lines += [f'    {{{c_string(name)}, {types.number(term, binder, own)}, {str(optional).lower()}, '
                      f'{str(variadic).lower()}}},' for name, term, optional, variadic in member.parameters]
            lines.append('};')
    lines.append(f'static const XrNativeMemberDeclaration xr_native_{stem}_members[] = {{')
    for index, (member, own) in enumerate(zip(members, letters)):
        error = types.number(member.error, binder, own) if member.error else 0
        lines.append('    {' + ', '.join([
            str(index + 1), c_string(member.name), c_string(member.signature), str(member.line), str(member.column),
            'XR_NATIVE_RECEIVER_' + member.receiver, str(member.static).lower(), str(member.method).lower(),
            str(member.public).lower(), 'XR_NATIVE_OPERATION_' + member.operation,
            f'xr_native_{stem}_parameters_{index}' if member.parameters else 'NULL', str(len(member.parameters)),
            str(types.number(member.result, binder, own) if member.result else 0), str(error)]) + '},')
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
    """The number, name, type parameters and place of the type that a file declares, and its members.

    An enum above the type is a companion that names the errors of its members.
    """
    marks = TYPE_MARKER.findall(source)
    if len(marks) != 1:
        raise ValueError('a native type needs exactly one number')
    header, members, operation, companion, closed = None, [], None, False, False
    for number, raw in enumerate(source.splitlines(), 1):
        line = raw.strip()
        if line.startswith('//'):
            if '@native-operation' in line:
                operation = OP_MARKER.match(line)
                if not operation or header is None or closed:
                    raise ValueError('misplaced or invalid operation: ' + line)
                operation = operation[1]
        elif line.startswith('@native'):
            declared = NATIVE_MEMBER.fullmatch(line)
            if not declared or header is None or closed or operation:
                raise ValueError('misplaced or invalid operation: ' + line)
            operation = declared[1].upper() if declared[2] == 'builtin' else 'NONE'
        elif companion or header is None and line.startswith('enum '):
            companion = line != '}'
        elif not line:
            continue
        elif closed:
            raise ValueError('trailing native declaration contents: ' + line)
        elif header is None:
            match = re.fullmatch(r'(?:struct|class) (\w+)(?:<([\w: ,]+)>)? \{', line)
            if not match:
                raise ValueError('expected a type: ' + line)
            binder = tuple(part.split(':')[0].strip() for part in match[2].split(',')) if match[2] else ()
            header = (int(marks[0]), match[1], binder, number, len(raw[:raw.index(match[1])].encode('utf-8')) + 1)
        elif line == '}':
            if operation:
                raise ValueError('an operation without a member: ' + operation)
            closed = True
        else:
            member = member_of(number, raw, operation or 'NONE')
            if any(other.name == member.name for other in members):
                raise ValueError('duplicate member: ' + member.name)
            members.append(member)
            operation = None
    if not closed:
        raise ValueError('incomplete native type')
    return header, members


def render_type(root, stem, types):
    path = root / f'stdlib/types/{stem}.xr'
    source = path.read_text(encoding='utf-8').replace('\r\n', '\n')
    header, members = parse_source(source)
    identity, name, binder, line, column = header
    if (stem, identity, name) not in (('array', 1, 'Array'), ('string', 2, 'string'),
                                     ('map', 10, 'Map'), ('set', 11, 'Set'),
                                     ('i64', 12, 'i64'), ('f64', 13, 'f64'),
                                     ('bool', 14, 'bool'), ('rune', 15, 'rune')):
        raise ValueError('native source path does not own this declaration identity')
    lines = member_rows(stem, members, binder, types)
    digest = hashlib.sha256(source.encode()).digest()
    if binder:
        lines.append(f'static const char *const xr_native_{stem}_type_parameters[] = ' +
                     '{' + ', '.join(c_string(name) for name in binder) + '};')
    type_parameters = f'xr_native_{stem}_type_parameters' if binder else 'NULL'
    lines += [f'static const XrNativeTypeDeclaration xr_native_{stem} = {{',
              f'    {identity}, XR_NATIVE_DECLARATION_VALUE, {c_string(name)}, {type_parameters}, {len(binder)},',
              f'    "stdlib/types/{stem}.xr", "xray-native:prelude/{name}", {{{{{", ".join(str(b) for b in digest)}}}}},',
              f'    {line}, {column}, xr_native_{stem}_members, {len(members)}', '};', '']
    return lines, header, members


def variant_member(number, raw, name, parameters=()):
    """A variant of an enum the prelude declares."""
    return Member(name, name, number, raw.index(name) + 1, 'READ', True, False, True, list(parameters), None)


def render_atomic_identities(root, types):
    source = (root / 'stdlib/types/atomic.xr').read_text(encoding='utf-8').replace('\r\n', '\n')
    lines = [line.strip() for line in source.splitlines() if line.strip() and not line.strip().startswith('//')]
    expected = [
        'class Atomic<T: AtomicValue> {',
        'load(ordering?: Ordering) -> T',
        'store(value: T, ordering?: Ordering)',
        'add(delta: T, ordering?: Ordering) where T: AtomicNumber',
        'sub(delta: T, ordering?: Ordering) where T: AtomicNumber',
        'fetchAdd(delta: T, ordering?: Ordering) -> T where T: AtomicNumber',
        'fetchSub(delta: T, ordering?: Ordering) -> T where T: AtomicNumber',
        'swap(value: T, ordering?: Ordering) -> T',
        'compareExchange(expected: T, desired: T, ordering?: Ordering) -> (T, bool)',
        'toggle(ordering?: Ordering) -> bool where T: AtomicBoolean',
        'toString() -> string', '}']
    if lines != expected:
        raise ValueError('Atomic declaration differs from its frozen closed contract')
    operations = ['LOAD','STORE','ADD','SUB','FETCH_ADD','FETCH_SUB','SWAP','COMPARE_EXCHANGE','TOGGLE','TO_STRING']
    members = [member_of(number, raw, 'ATOMIC_' + operation) for (number, raw), operation in
               zip([row for row in enumerate(source.splitlines(), 1) if row[1].strip() in lines[1:-1]], operations)]
    output = member_rows('atomic', members, ('T',), types)
    digest = hashlib.sha256(source.encode()).digest()
    output += ['static const char *const xr_native_atomic_type_parameters[] = {"T"};',
        'static const XrNativeTypeDeclaration xr_native_atomic = {',
        '    3, XR_NATIVE_DECLARATION_IDENTITY, "Atomic", xr_native_atomic_type_parameters, 1,',
        '    "stdlib/types/atomic.xr", "xray-native:prelude/Atomic", {{' + ', '.join(str(b) for b in digest) + '}},',
        '    2, 7, xr_native_atomic_members, 10', '};']
    prelude = (root / 'stdlib/prelude/builtin_symbols.def').read_text(encoding='utf-8').replace('\r\n', '\n')
    match = re.search(r'XR_BUILTIN_ENUM\("Ordering",\s*0,\s*ORDERING,(.*?)\n\n', prelude, re.S)
    variants = re.findall(r'XR_BUILTIN_ENUM_VARIANT\("([^" ]+)",\s*NONE\)', match.group(1)) if match else []
    canonical = ['Relaxed','Acquire','Release','AcquireRelease','SeqCst']
    expected_variants = ''.join('XR_BUILTIN_ENUM_VARIANT("'+v+'",NONE)' for v in canonical) + ')'
    if variants != canonical or ''.join(match.group(1).split()) != expected_variants:
        raise ValueError('Ordering registry differs from canonical variant identity')
    ordering_line, ordering_raw = next((number, raw) for number, raw in enumerate(prelude.splitlines(), 1)
                                      if 'XR_BUILTIN_ENUM("Ordering",' in raw)
    located = [next((number, raw) for number, raw in enumerate(prelude.splitlines(), 1)
                    if 'XR_BUILTIN_ENUM_VARIANT("'+name+'",' in raw) for name in variants]
    output += member_rows('ordering', [variant_member(*row, name) for row, name in zip(located, variants)], (), types)
    digest = hashlib.sha256(prelude.encode()).digest()
    output += ['static const XrNativeTypeDeclaration xr_native_ordering = {',
        '    4, XR_NATIVE_DECLARATION_VALUE, "Ordering", NULL, 0,',
        '    "stdlib/prelude/builtin_symbols.def", "xray-native:prelude/Ordering", {{' + ', '.join(str(b) for b in digest) + '}},',
        f'    {ordering_line}, {ordering_raw.index("Ordering")+1}, xr_native_ordering_members, 5', '};']
    return output

def render_task_identity(root, types):
    """Bind the governed handle and its single admitted cancellation recipe."""
    source = (root / 'stdlib/types/coroutine.xr').read_text(encoding='utf-8').replace('\r\n', '\n')
    prelude = (root / 'stdlib/prelude/builtin_symbols.def').read_text(encoding='utf-8')
    bindings = re.findall(r'^\s*XR_BUILTIN_TYPE\("Task",\s*([0-9]+)\)\s*$', prelude, re.M)
    registrations = re.findall(r'XR_BUILTIN_[A-Z_]+\(\s*"Task"', prelude)
    if bindings != ['2'] or len(registrations) != 1:
        raise ValueError('Task registry needs one exact value-and-error binding')
    if re.search(r'@native-|@lowered', source):
        raise ValueError('Task declaration grants no native member operation')
    rows = [(number, raw) for number, raw in enumerate(source.splitlines(), 1)
            if raw.strip() and not raw.strip().startswith('//')]
    expected = [
        'enum TaskResult<T, E: Error> {', 'Success { value: T },', 'Error { error: E },',
        'Cancelled,', '}',
        'class Task<T: Sendable, E: Error & Sendable = Never> {', 'ref cancel()',
        'ref poll() -> TaskResult<T, E>?', 'ref awaitResult() -> TaskResult<T, E>', '}',
    ]
    expected[-1:-1] = [
        'private static __allBegin(tasks: Array<Task<T, E>>) -> Task<Array<T>, E>',
        'private static __firstBegin(tasks: Array<Task<T, E>>) -> Task<T, E>',
        'static all(tasks: Array<Task<T, E>>) throws(E) -> Array<T>',
        'static first(tasks: Array<Task<T, E>>) throws(E) -> T',
        'static timeout(task: Task<T, E>, milliseconds: i64) throws(E | Timeout) -> T',
        'static checkpoint()',
        'static isCancelled() -> bool',
        'static isMain() -> bool',
        'static yieldNow()',
    ]
    if [raw.strip() for _, raw in rows] != expected:
        raise ValueError('Task source differs from its complete governed declaration')
    task_header = next(i for i, text in enumerate(expected) if text.startswith("class Task<"))
    operations = {'cancel': 'TASK_CANCEL', 'poll': 'TASK_POLL', 'awaitResult': 'TASK_AWAIT_RESULT', 'all': 'TASK_ALL',
                  'first': 'TASK_FIRST', 'timeout': 'TASK_TIMEOUT', 'checkpoint': 'TASK_CHECKPOINT',
                  'isCancelled': 'TASK_IS_CANCELLED', 'isMain': 'TASK_IS_MAIN', 'yieldNow': 'TASK_YIELD'}
    members = [member_of(number, raw, 'NONE') for number, raw in rows[task_header+1:-1]]
    for member in members:
        member.operation = operations.get(member.name, 'NONE')
    output = member_rows('task', members, ('T', 'E'), types)
    number, raw = rows[task_header]
    digest = hashlib.sha256(source.encode('utf-8')).digest()
    output += ['static const char *const xr_native_task_type_parameters[] = {"T", "E"};',
        'static const XrNativeTypeDeclaration xr_native_task = {',
        '    5, XR_NATIVE_DECLARATION_IDENTITY, "Task", xr_native_task_type_parameters, 2,',
        '    "stdlib/types/coroutine.xr", "xray-native:prelude/Task", {{' +
        ', '.join(str(byte) for byte in digest) + '}},',
        f'    {number}, {len(raw[:raw.index("Task")].encode("utf-8")) + 1}, xr_native_task_members, {len(members)}', '};']
    return output



def render_thread_identity(root, types):
    """Bind the governed OS-thread handle and its two admitted members."""
    path = 'stdlib/types/thread.xr'
    source = (root / path).read_text(encoding='utf-8').replace('\r\n', '\n')
    prelude = (root / 'stdlib/prelude/builtin_symbols.def').read_text(encoding='utf-8')
    if len(re.findall(r'XR_BUILTIN_[A-Z_]+\(\s*"Thread"', prelude)) != 1:
        raise ValueError('Thread registry needs one exact prelude binding')
    rows = [(number, raw) for number, raw in enumerate(source.splitlines(), 1)
            if raw.strip() and not raw.strip().startswith('//')]
    expected = ['class Thread<T: Sendable> {', 'done: bool', 'join() -> T', '}']
    if [raw.strip() for _, raw in rows] != expected:
        raise ValueError('Thread source differs from its complete governed declaration')
    members = [member_of(*row, operation) for row, operation in zip(rows[1:-1], ('THREAD_DONE', 'THREAD_JOIN'))]
    output = member_rows('thread', members, ('T',), types)
    number, raw = rows[0]
    digest = hashlib.sha256(source.encode('utf-8')).digest()
    output += ['static const char *const xr_native_thread_type_parameters[] = {"T"};',
        'static const XrNativeTypeDeclaration xr_native_thread = {',
        '    27, XR_NATIVE_DECLARATION_IDENTITY, "Thread", xr_native_thread_type_parameters, 1,',
        f'    "{path}", "xray-native:prelude/Thread", {{{{' +
        ', '.join(str(byte) for byte in digest) + '}},',
        f'    {number}, {len(raw[:raw.index("Thread")].encode("utf-8")) + 1}, xr_native_thread_members, 2', '};']
    return output


def render_iterator_identity(root, types=None):
    """Bind the complete declaration and its compiler-owned pull recipes."""
    source = (root / 'stdlib/types/iterator.xr').read_text(encoding='utf-8').replace('\r\n', '\n')
    prelude = (root / 'stdlib/prelude/builtin_symbols.def').read_text(encoding='utf-8')
    binding = re.findall(r'XR_BUILTIN_PRELUDE_TYPE\("Iterator",\s*2,\s*XR_TINSTANCE,\s*GENERIC_2\)', prelude)
    registrations = re.findall(r'XR_BUILTIN_[A-Z_]+\(\s*"Iterator"', prelude)
    if len(binding) != 1 or len(registrations) != 1:
        raise ValueError('Iterator registry needs one exact value-and-error binding')
    if re.search(r'@native-', source):
        raise ValueError('Iterator identity grants no native member operation')
    rows = [(number, raw) for number, raw in enumerate(source.splitlines(), 1)
            if raw.strip() and not raw.strip().startswith('//')]
    expected = ['class Iterator<T, E: Error = Never> {', 'hasNext() throws(E) -> bool', 'next() throws(E) -> T',
                'nth(index: i64) throws(E) -> T', 'iterator() -> Iterator<T, E>', 'toString() -> string', '}']
    if [raw.strip() for _, raw in rows] != expected:
        raise ValueError('Iterator source differs from its complete governed declaration')
    operations = {'hasNext': 'ITERATOR_HAS_NEXT', 'next': 'ITERATOR_NEXT', 'nth': 'ITERATOR_NTH'}
    members = [member_of(number, raw, 'NONE') for number, raw in rows[1:-1]]
    for member in members:
        member.operation = operations.get(member.name, 'NONE')
        if member.name in operations and source.splitlines()[member.line - 2].strip() != '// @lowered':
            raise ValueError('Iterator pull operation requires its exact lowered signature')
    output = member_rows('iterator', members, ('T', 'E'), types or TypeRows())
    number, raw = rows[0]
    digest = hashlib.sha256(source.encode('utf-8')).digest()
    output += ['static const char *const xr_native_iterator_type_parameters[] = {"T", "E"};',
        'static const XrNativeTypeDeclaration xr_native_iterator = {',
        '    9, XR_NATIVE_DECLARATION_IDENTITY, "Iterator", xr_native_iterator_type_parameters, 2,',
        '    "stdlib/types/iterator.xr", "xray-native:prelude/Iterator", {{' +
        ', '.join(str(byte) for byte in digest) + '}},',
        f'    {number}, {len(raw[:raw.index("Iterator")].encode("utf-8")) + 1}, xr_native_iterator_members, 5', '};']
    return output


def render_channel_identity(root, types=None):
    path = 'stdlib/types/channel.xr'
    source = (root / path).read_text(encoding='utf-8')
    prelude = (root / 'stdlib/prelude/builtin_symbols.def').read_text(encoding='utf-8')
    endpoints = {
        'Sender': (25, ['capacity: i64', 'isClosed() -> bool', 'send(value: T)',
                        'trySend(value: T) -> SendResult',
                        'sendTimeout(value: T, timeout: i64) -> SendResult', 'close()']),
        'Receiver': (26, ['capacity: i64', 'isClosed() -> bool', 'recv() -> Recv<T>',
                          'recvOr(default: T) -> T', 'tryRecv() -> Recv<T>',
                          'recvTimeout(timeout: i64) -> Recv<T>', 'close()']),
    }
    if re.search(r'@native-|@lowered', source):
        raise ValueError('Channel endpoints require governed declaration recipes')
    rows = [(line, raw) for line, raw in enumerate(source.splitlines(), 1)
            if raw.strip() and not raw.strip().startswith('//')]
    expected = ['enum Recv<T> {', 'Value { value: T },', 'Empty,', 'Timeout,', 'Closed,', '}',
                'enum SendResult {', 'Sent,', 'Full,', 'Timeout,', 'Closed,', '}',
                'fn Channel<T>(capacity: i64 = 0) -> (Sender<T>, Receiver<T>)']
    for name, (_, signatures) in endpoints.items():
        bindings = re.findall(r'^\s*XR_BUILTIN_TYPE\("' + name + r'",\s*1\)\s*$', prelude, re.M)
        if len(bindings) != 1:
            raise ValueError(f'{name} requires one unary builtin type declaration')
        expected.extend([f'class {name}<T> {{', *signatures, '}'])
    if [raw.strip() for _, raw in rows] != expected:
        raise ValueError('Channel source differs from its constructor and endpoint contracts')
    digest = ', '.join(str(byte) for byte in hashlib.sha256(source.encode('utf-8')).digest())
    types = types or TypeRows()
    output = ['static const char *const xr_native_channel_type_parameters[] = {"T"};']
    def identity(name, declaration_id, line, raw, members, count):
        output.extend([f'static const XrNativeTypeDeclaration xr_native_{name.lower()} = {{',
            f'    {declaration_id}, XR_NATIVE_DECLARATION_IDENTITY, "{name}", xr_native_channel_type_parameters, 1,',
            f'    "{path}", "xray-native:prelude/{name}", ' + '{{' + digest + '}},',
            f'    {line}, {raw.index(name) + 1}, {members}, {count}', '};'])
    identity('Channel', 6, *rows[12], 'NULL', 0)
    offset = 13
    for name, (declaration_id, signatures) in endpoints.items():
        count = len(signatures)
        prefix = name.lower()
        members = [member_of(*row, 'NONE') for row in rows[offset + 1:offset + 1 + count]]
        for member in members:
            member.operation = 'CHANNEL_' + re.sub('([A-Z])', r'_\1', member.name).upper()
        output.extend(member_rows(prefix, members, ('T',), types))
        identity(name, declaration_id, *rows[offset], f'xr_native_{prefix}_members', count)
        offset += count + 2
    return output


def channel_result_rows(root):
    prelude = (root / 'stdlib/prelude/builtin_symbols.def').read_text(encoding='utf-8').replace('\r\n', '\n')
    rows = [('Utf8Error', 'UTF8_ERROR', [('InvalidUtf8','NONE')], 17, 0),
            ('Ordering', 'ORDERING', [('Relaxed','NONE'),('Acquire','NONE'),('Release','NONE'),('AcquireRelease','NONE'),('SeqCst','NONE')], 4, 0),
            ('CryptoError', 'CRYPTO_ERROR', [('InvalidLength','NONE')], 0, 0),
            ('StringPatternError', 'STRING_PATTERN_ERROR', [('EmptyPattern','NONE')], 0, 0),
            ('Recv', 'RECV', [('Value','TYPE_PARAM_0'),('Empty','NONE'),('Timeout','NONE'),('Closed','NONE')], 7, 1),
            ('SendResult', 'SEND_RESULT', [('Sent','NONE'),('Full','NONE'),('Timeout','NONE'),('Closed','NONE')], 8, 0),
            ('Cancelled', 'CANCELLED', [('Cancelled','NONE')], 18, 0),
            ('Timeout', 'TASK_TIMEOUT', [('Timeout','NONE')], 0, 0),
            ('TaskResult', 'TASK_RESULT', [('Success','TYPE_PARAM_0'),('Error','ERROR'),('Cancelled','NONE')], 19, 2),
            ('CompressionError', 'COMPRESSION_ERROR', [('InvalidData','NONE'),('OutputLimitExceeded','NONE')], 0, 0),
            ('NumberParseError', 'NUMBER_PARSE_ERROR', [('InvalidSyntax','NONE'),('OutOfRange','NONE')], 0, 0)]
    for name, kind, variants, _, arity in rows:
        registrations = re.findall(r'^\s*XR_BUILTIN_ENUM\(\s*"'+name+r'"', prelude, re.M)
        matches = list(re.finditer(r'XR_BUILTIN_ENUM\("'+name+r'",\s*'+str(arity)+r',\s*'+kind+r',', prelude))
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


def render_channel_result_identities(root, types):
    prelude, rows = channel_result_rows(root);digest=hashlib.sha256(prelude.encode('utf-8')).digest();lines=[]
    for name, _, variants, native_id, arity in rows:
        if native_id not in (7,8,17,18,19):continue
        variable={7:'recv', 8:'send_result', 17:'utf8_error', 18:'cancelled', 19:'task_result'}[native_id]
        line,raw=next((number,raw) for number,raw in enumerate(prelude.splitlines(),1) if 'XR_BUILTIN_ENUM("'+name+'",' in raw)
        fields = {'TYPE_PARAM_0': [('value', ('name', 'T', ()), False, False)],
                  'ERROR': [('error', ('name', 'E', ()), False, False)], 'NONE': []}
        located = [next((number,raw) for number,raw in enumerate(prelude.splitlines(),1)
                        if 'XR_BUILTIN_ENUM_VARIANT("'+variant+'", '+payload+')' in raw and number>=line)
                   for variant, payload in variants]
        lines += member_rows(variable, [variant_member(*row, variant, fields[payload]) for row, (variant, payload) in
                                        zip(located, variants)], ('T', 'E')[:arity], types)
        if arity: lines.append('static const char *const xr_native_'+variable+'_type_parameters[] = {'+('"T", "E"' if arity==2 else '"T"')+'};')
        lines += ['static const XrNativeTypeDeclaration xr_native_'+variable+' = {',
                  '    '+str(native_id)+', XR_NATIVE_DECLARATION_VALUE, '+c_string(name)+', '+
                  ('xr_native_'+variable+'_type_parameters' if arity else 'NULL')+', '+str(arity)+',',
                  '    "stdlib/prelude/builtin_symbols.def", "xray-native:prelude/'+name+'", {{'+', '.join(str(byte) for byte in digest)+'}},',
                  '    '+str(line)+', '+str(raw.index(name)+1)+', xr_native_'+variable+'_members, '+str(len(variants)), '};']
    return lines


def prelude_declaration_rows(root):
    text = (root/'stdlib/prelude/builtin_symbols.def').read_text(encoding='utf-8')
    rows = re.findall(r'XR_BUILTIN_PRELUDE_DECLARATION\(\s*"([A-Za-z_][A-Za-z_0-9]*)"\s*,\s*"([A-Za-z_][A-Za-z_0-9]*)"\s*\)', text)
    names = [name for name, _ in rows]
    if len(names) != len(set(names)):
        raise ValueError('duplicate builtin prelude declaration')
    if names.count('Path') != 1:
        raise ValueError('Path requires one builtin prelude declaration route')
    return rows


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
    return failure, line, ('TestFailure', None, [('Failed', 'TEST_FAILURE')], 0, 0)


def render_prelude_source(root):
    """Project complete governed enum definitions through ordinary Source checking."""
    prelude,rows=channel_result_rows(root);digest=hashlib.sha256(prelude.encode('utf-8')).digest()
    text='// builtin_symbols.def sha256 '+digest.hex()+'\n'
    for name, _, variants, _, arity in rows:
        payloads={'TYPE_PARAM_0':' { value: T }', 'ERROR':' { error: E }', 'NONE':''}
        values=[variant+payloads[payload] for variant,payload in variants]
        suffix='<T, E: Error>' if arity==2 else '<T>' if arity else ''
        text+='export enum '+name+suffix+' { '+', '.join(values)+' }\n'
    failure, _, row = test_failure_declaration(root)
    text += '// test_failure.xr sha256 ' + hashlib.sha256(failure.encode('utf-8')).hexdigest() + '\n' + failure
    rows.append(row)
    range_source=(root/'stdlib/prelude/range.xr').read_text(encoding='utf-8').replace('\r\n','\n')
    range_digest=hashlib.sha256(range_source.encode('utf-8')).digest()
    text+='// range.xr sha256 '+range_digest.hex()+'\n'+range_source
    stringable_source=(root/'stdlib/prelude/stringable.xr').read_text(encoding='utf-8').replace('\r\n','\n')
    text+='// stringable.xr sha256 '+hashlib.sha256(stringable_source.encode('utf-8')).hexdigest()+'\n'+stringable_source
    key_source = (root / 'stdlib/prelude/context_key.xr').read_text(encoding='utf-8')
    text += '// context_key.xr sha256 ' + hashlib.sha256(key_source.encode('utf-8')).hexdigest() + '\n' + key_source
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
    for index, (_, _, variants, _, _) in enumerate(rows):
        lines.append('static const char *const xir_prelude_variants_'+str(index)+'[] = {'+', '.join(c_string(v) for v,_ in variants)+'};')
    lines.append('static const XirPreludeEnum xir_prelude_enums[] = {')
    for index,(name,_,variants,native_id,arity) in enumerate(rows):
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
    return '\n'.join(lines)+'\n'


# Explicit IDs are independent of source member order and operation ordinals.
INTRINSICS = (
    (1, 'string', 'STRING_CONTAINS', 'READ', True, 'xr_xir_string_contains'),
    (2, 'string', 'STRING_STARTS_WITH', 'READ', True, 'xr_xir_string_starts_with'),
    (3, 'string', 'STRING_ENDS_WITH', 'READ', True, 'xr_xir_string_ends_with'),
    (4, 'string', 'STRING_SLICE', 'READ', True, 'xr_xir_string_slice'),
)


def render_intrinsics(root):
    lines = ['static const XrNativeIntrinsicDeclaration xr_native_intrinsics[] = {']
    used = set()
    bindings = set()
    for identity, stem, operation, effects, ctfe, symbol in INTRINSICS:
        if not 0 < identity <= 0xffffffff or identity in used:
            raise ValueError('invalid or duplicate intrinsic ID')
        used.add(identity)
        _, _, members = render_type(root, stem, TypeRows())
        matches = [i for i, member in enumerate(members) if member.operation == operation]
        if len(matches) != 1:
            raise ValueError('intrinsic requires one canonical member: ' + operation)
        binding = (stem, matches[0])
        if binding in bindings:
            raise ValueError('duplicate intrinsic member binding')
        bindings.add(binding)
        if not re.fullmatch(r'[a-zA-Z_][a-zA-Z_0-9]*', symbol):
            raise ValueError('invalid intrinsic C symbol')
        lines.append(f'    {{UINT32_C({identity}), XR_NATIVE_INTRINSIC_{effects}, '
                     f'&xr_native_{stem}, &xr_native_{stem}_members[{matches[0]}], '
                     f'{str(ctfe).lower()}, XR_NATIVE_INTRINSIC_IMPLEMENTATION_{operation}, '
                     f'{c_string(symbol)}}},')
    return lines + ['};', '']


def render_internal_storage_table(root):
    """Every internal native class, with the module that alone may name it."""
    import sys
    sys.path.insert(0, str(root / 'tools/stdlibgen'))
    from stdlibgen import parse_native_classes
    entries = {entry.name: entry for entry in parse_native_classes(root)
               if entry.visibility == 'internal'}
    expected = {
        '__BufferStorage': ('mem', '0'),
        '__NetConnStorage': ('net', 'XR_NATIVE_DECLARATION_NET_CONN_STORAGE'),
        '__NetListenerStorage': ('net', 'XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE'),
        '__TlsContextStorage': ('net', 'XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE'),
        '__FileStorage': ('io', 'XR_NATIVE_DECLARATION_FILE_STORAGE'),
        '__ProtectedSlotStorage': ('sync', 'XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE'),
    }
    if set(entries) != set(expected):
        raise ValueError('Internal storage table differs from its governed class set')
    lines = ['static const XrInternalStorageType xr_internal_storage_types[] = {']
    for name in expected:
        entry = entries[name]
        module, identity = expected[name]
        if entry.module != module or entry.source_wrapper is None:
            raise ValueError('Internal storage class differs from its module: ' + name)
        carrier = 'XR_INTERNAL_STORAGE_BUFFER' if name == '__BufferStorage' else 'XR_INTERNAL_STORAGE_NOMINAL'
        lines += ['    {' + c_string(module) + ', ' + c_string(name) + ', ' + identity + ', ' + carrier + '},']
    lines += ['};']
    return lines


def render_net_storage_identities(root):
    """The three fieldless storage classes the network module owns."""
    import sys
    sys.path.insert(0, str(root / 'tools/stdlibgen'))
    from stdlibgen import parse_native_classes
    entries = [entry for entry in parse_native_classes(root)
               if entry.module == 'net' and entry.name in
               ('__NetConnStorage', '__NetListenerStorage', '__TlsContextStorage')]
    if len(entries) != 3:
        raise ValueError('Network storage requires its three governed native classes')
    expected = {
        '__NetConnStorage': ('netConnClass', 'xr_netconn_body_desc()',
                             'XR_CLASS_BUILTIN | XR_CLASS_HAS_NATIVE_BODY',
                             'XR_BK_NET_CONN_STORAGE', 'NetConn', '_storage'),
        '__NetListenerStorage': ('netListenerClass', 'xr_netlistener_body_desc()',
                                 'XR_CLASS_BUILTIN | XR_CLASS_HAS_NATIVE_BODY',
                                 'XR_BK_NET_LISTENER_STORAGE', 'NetListener', '_storage'),
        '__TlsContextStorage': ('tlsContextStorageClass', 'xr_tls_context_storage_body_desc()',
                                'XR_CLASS_BUILTIN | XR_CLASS_HAS_NATIVE_BODY', '', '', ''),
    }
    digest = hashlib.sha256((root / 'stdlib/defs/core.def').read_text(encoding='utf-8').encode('utf-8')).digest()
    fingerprint = '{{' + ','.join(str(byte) for byte in digest) + '}}'
    lines = []
    for name, identity in (('__NetConnStorage', 'NET_CONN_STORAGE'),
                           ('__NetListenerStorage', 'NET_LISTENER_STORAGE'),
                           ('__TlsContextStorage', 'TLS_CONTEXT_STORAGE')):
        entry = next(item for item in entries if item.name == name)
        slot, body, flags, builtin, wrapper, storage = expected[name]
        if (entry.core_slot, entry.native_body_expr, entry.flags, entry.builtin_kind,
                entry.source_wrapper, entry.source_storage_field, entry.visibility) != (
                slot, body, flags, builtin, wrapper, storage, 'internal'):
            raise ValueError('Network storage differs from its complete source contract: ' + name)
        symbol = 'xr_native_' + identity.lower()
        lines += ['static const XrNativeTypeDeclaration ' + symbol + ' = {',
                  '    XR_NATIVE_DECLARATION_' + identity +
                  ', XR_NATIVE_DECLARATION_STORAGE, ' + c_string(name) + ', NULL, 0,',
                  '    "stdlib/defs/core.def", "xray.native-type.v1/net/' + name + '", ' +
                  fingerprint + ', 0, 0, NULL, 0', '};']
    return lines


def render_host_storage_identities(root):
    from stdlibgen import parse_native_classes
    governed = {
        ('io', '__FileStorage'): 'file_storage',
        ('sync', '__ProtectedSlotStorage'): 'protected_slot_storage',
    }
    entries = {(row.module, row.name) for row in parse_native_classes(root) if row.host_storage}
    if entries != governed.keys():
        raise ValueError('Host storage requires its governed, fieldless declaration')
    digest = hashlib.sha256((root / 'stdlib/defs/core.def').read_text(encoding='utf-8').encode('utf-8')).digest()
    fingerprint = '{{' + ','.join(str(byte) for byte in digest) + '}}'
    lines = []
    for (module, name), symbol in governed.items():
        lines.extend([
            f'static const XrNativeTypeDeclaration xr_native_{symbol} = {{',
            f'    XR_NATIVE_DECLARATION_{symbol.upper()}, XR_NATIVE_DECLARATION_STORAGE, "{name}", NULL, 0,',
            f'    "stdlib/defs/core.def", "xray.native-type.v1/{module}/{name}", {fingerprint}, 0, 0, NULL, 0',
            '};',
        ])
    return lines


def render_callables(decoder, lossy):
    return [
        'static const XrNativeCallableDeclaration xr_native_callables[] = {',
        '    {XR_NATIVE_CALLABLE_STRING_FROM_UTF8, &xr_native_string, &xr_native_string_members[' + str(decoder) + '], &xr_native_utf8_error, false},',
        '    {XR_NATIVE_CALLABLE_STRING_FROM_UTF8_LOSSY, &xr_native_string, &xr_native_string_members[' + str(lossy) + '], NULL, false},',
        '    {XR_NATIVE_CALLABLE_TASK_ALL_BEGIN, &xr_native_task, &xr_native_task_members[3], NULL, false},',
        '    {XR_NATIVE_CALLABLE_TASK_FIRST_BEGIN, &xr_native_task, &xr_native_task_members[4], NULL, false},',
        '};',
    ]


NATIVE_DECLARATION = re.compile(
    r'@native\("(?P<symbol>[A-Za-z][A-Za-z0-9_.]*)"(?P<flags>(?:, [a-z_]+)*)\)\n'
    r'fn (?P<name>\w+)\((?P<parameters>(?:[^()\n]|\(\))*)\)(?: -> (?P<result>[\w<>]+)(?P<nullable>\??)'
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
                           ('MutSlice<u8>', 'MUT_BYTE_VIEW'), ('ref Buffer', 'BUFFER_REF'))},
}
NATIVE_FLAGS = {'ctfe': 'XR_NATIVE_ENTRY_CTFE', 'counts_values': 'XR_NATIVE_ENTRY_COUNTS_VALUES',
                'suspends': 'XR_NATIVE_ENTRY_SUSPENDS', 'target': 'XR_NATIVE_ENTRY_TARGET',
                'main': 'XR_NATIVE_ENTRY_MAIN', 'unimplemented': 'XR_NATIVE_ENTRY_UNIMPLEMENTED',
                'builtin': 'XR_NATIVE_ENTRY_BUILTIN'}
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
            raise ValueError(f'{relative}: @native needs "symbol" and a one-line private fn without a body')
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
            if len(NATIVE_WITHOUT_FUNCTION & set(flags)) > 1:
                raise ValueError(where + ': target, unimplemented and builtin exclude each other')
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


def render_registry(root):
    """One table row for every declaration; one C prototype and one VM call for each that has a C function."""
    note = '/* Generated by gen_native_declarations.py from @native declarations; do not edit. */'
    table = [note, 'static const XrNativeEntry native_entries[] = {']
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
    return {'src/shared/xnative_registry.inc.c': '\n'.join(table + ['};']) + '\n',
            'include/xray_native_entries.h': '\n'.join(header + ['#ifdef __cplusplus', '}', '#endif', '#endif']) + '\n',
            'src/vm/register/xrbc_native_entries.inc.c':
                '\n'.join(calls + ['    default: return false;', '    }', '}']) + '\n'}


def render(root):
    import sys
    sys.path.insert(0, str(root / 'tools' / 'stdlibgen'))
    types = TypeRows()
    lines = []
    for stem in ('array', 'string', 'i64', 'f64', 'bool', 'rune'):
        lines += render_type(root, stem, types)[0]
    for part in (render_atomic_identities, render_task_identity, render_thread_identity, render_channel_identity,
                 render_channel_result_identities, render_iterator_identity):
        lines += part(root, types)
    lines += render_type(root, 'map', types)[0] + render_type(root, 'set', types)[0]
    lines += render_net_storage_identities(root)
    lines += render_host_storage_identities(root)
    lines += render_internal_storage_table(root)
    lines += render_intrinsics(root)
    _, _, string_members = render_type(root, 'string', types)
    decoder = next(i for i, m in enumerate(string_members) if m.operation == 'STRING_FROM_UTF8')
    lossy = next(i for i, m in enumerate(string_members) if m.name == 'fromUtf8Lossy')
    lines += render_callables(decoder, lossy)
    return {'src/shared/xprelude_source.inc.c': render_prelude_source(root),
            'src/shared/xnative_declarations.inc.c': '\n'.join(
                ['/* Generated by gen_native_declarations.py; do not edit. */', *types.render(), *lines]) + '\n',
            **render_registry(root)}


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
