#!/usr/bin/env python3
"""Generate the semantic owner identifiers from the operation definitions.

    xisagen.py semantic-ops <ops.def> <output-root>

writes src/shared/xr_semantic_owner_ids_gen.h, which the shared cores use to
name the one owner of each observable operation.
"""

from __future__ import annotations

import hashlib
import json
import os
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path


def die(msg: str):
    print(f"xisagen: error: {msg}", file=sys.stderr)
    sys.exit(1)


def read_file(path: str) -> str:
    try:
        with open(path, 'r', encoding='utf-8') as f:
            return f.read()
    except OSError as e:
        die(f"cannot read {path}: {e}")


def write_file(path: str, content: str) -> bool:
    """Publish canonical UTF-8/LF bytes only when those exact bytes changed."""
    expected = content.replace('\r\n', '\n').replace('\r', '\n').encode('utf-8')
    try:
        with open(path, 'rb') as stream:
            previous = stream.read()
        previous.decode('utf-8')
        if previous == expected:
            return False
    except FileNotFoundError:
        pass
    except (OSError, UnicodeError) as error:
        die(f"cannot compare generated output {path}: {error}")
    try:
        os.makedirs(os.path.dirname(path) or '.', exist_ok=True)
        with open(path, 'wb') as stream:
            stream.write(expected)
    except OSError as error:
        die(f"cannot write generated output {path}: {error}")
    return True


@dataclass
class SExpr:
    """S-expression node: either an atom or a list."""
    pass


@dataclass
class SAtom(SExpr):
    value: str          # raw text
    line: int = 0
    col: int = 0

    @property
    def is_keyword(self) -> bool:
        return self.value.startswith(':')

    @property
    def is_variable(self) -> bool:
        return self.value.startswith('$')

    @property
    def is_string(self) -> bool:
        return self.value.startswith('"')

    @property
    def is_number(self) -> bool:
        if not self.value:
            return False
        v = self.value
        if v.startswith('-'):
            v = v[1:]
        if not v:
            return False
        if v.startswith('0x') or v.startswith('0X'):
            return len(v) > 2 and all(c in '0123456789abcdefABCDEF' for c in v[2:])
        if v.startswith('0b') or v.startswith('0B'):
            return len(v) > 2 and all(c in '01' for c in v[2:])
        return v.isdigit()

    @property
    def int_value(self) -> int:
        v = self.value
        if v.startswith('0x') or v.startswith('0X'):
            return int(v, 16)
        if v.startswith('0b') or v.startswith('0B'):
            return int(v, 2)
        if v.startswith('-'):
            return -int(v[1:], 0)
        return int(v)

    @property
    def str_value(self) -> str:
        """Strip quotes from string atoms."""
        if self.is_string:
            return self.value[1:-1]
        return self.value


@dataclass
class SList(SExpr):
    children: list       # list of SExpr
    line: int = 0
    col: int = 0

    @property
    def head(self) -> SExpr | None:
        return self.children[0] if self.children else None

    def get_kw(self, keyword: str) -> SExpr | None:
        """Find value after :keyword in this list."""
        for i, child in enumerate(self.children):
            if isinstance(child, SAtom) and child.value == keyword:
                if i + 1 < len(self.children):
                    return self.children[i + 1]
        return None

    def get_kw_int(self, keyword: str, default: int = 0) -> int:
        v = self.get_kw(keyword)
        if v and isinstance(v, SAtom) and v.is_number:
            return v.int_value
        return default

    def get_kw_str(self, keyword: str, default: str = '') -> str:
        v = self.get_kw(keyword)
        if v and isinstance(v, SAtom):
            return v.str_value
        return default

    def get_kw_list(self, keyword: str) -> SList | None:
        v = self.get_kw(keyword)
        if isinstance(v, SList):
            return v
        return None


def tokenize_sexpr(text: str, path: str = '<input>'):
    """Tokenize S-expression text into (token, line, col) tuples."""
    tokens = []
    i = 0
    line = 1
    line_start = 0

    while i < len(text):
        c = text[i]

        # Whitespace
        if c in ' \t\r':
            i += 1
            continue
        if c == '\n':
            i += 1
            line += 1
            line_start = i
            continue

        # Comment
        if c == ';':
            while i < len(text) and text[i] != '\n':
                i += 1
            continue

        col = i - line_start + 1

        # Parens
        if c == '(':
            tokens.append(('(', line, col))
            i += 1
            continue
        if c == ')':
            tokens.append((')', line, col))
            i += 1
            continue

        # String
        if c == '"':
            start = i
            i += 1
            while i < len(text) and text[i] != '"':
                if text[i] == '\\':
                    i += 1
                i += 1
            if i >= len(text):
                die(f"{path}:{line}:{col}: unterminated string")
            i += 1  # closing "
            tokens.append((text[start:i], line, col))
            continue

        # Number (including negative)
        if c.isdigit() or (c == '-' and i + 1 < len(text) and text[i + 1].isdigit()):
            start = i
            if c == '-':
                i += 1
            if i + 1 < len(text) and text[i] == '0' and text[i + 1] in 'xXbB':
                i += 2
                while i < len(text) and (text[i].isalnum()):
                    i += 1
            else:
                while i < len(text) and text[i].isdigit():
                    i += 1
            tokens.append((text[start:i], line, col))
            continue

        # Symbol / keyword / variable
        # Starts with: letter _ : $ + * /
        if c.isalpha() or c in '_:$+*/':
            start = i
            i += 1
            while i < len(text) and (text[i].isalnum() or text[i] in '_-.:'):
                i += 1
            tokens.append((text[start:i], line, col))
            continue

        die(f"{path}:{line}:{col}: unexpected character '{c}'")

    return tokens


def parse_sexpr(tokens: list, path: str = '<input>') -> list[SExpr]:
    """Parse token list into S-expression tree. Returns list of top-level forms."""
    pos = [0]  # mutable index

    def parse_one() -> SExpr | None:
        if pos[0] >= len(tokens):
            return None
        tok, line, col = tokens[pos[0]]

        if tok == ')':
            die(f"{path}:{line}:{col}: unexpected ')'")

        if tok == '(':
            pos[0] += 1
            children = []
            while pos[0] < len(tokens) and tokens[pos[0]][0] != ')':
                child = parse_one()
                if child:
                    children.append(child)
            if pos[0] >= len(tokens):
                die(f"{path}:{line}:{col}: unclosed '('")
            pos[0] += 1  # skip ')'
            return SList(children=children, line=line, col=col)

        # Atom
        pos[0] += 1
        return SAtom(value=tok, line=line, col=col)

    forms = []
    while pos[0] < len(tokens):
        form = parse_one()
        if form:
            forms.append(form)
    return forms

VALID_XI_EFFECTS = {
    'allocates',
    'may-suspend',
    'may-throw',
    'memory-read',
    'memory-write',
    'releases',
    'retains',
    'side-effect',
}

VALID_XI_TARGETS = {
    'aot-c',
    'aot-verify',
    'vm-bytecode',
}

VALID_XI_LOWERING_POLICIES = {
    'generated',
    'pass-local',
    'special',
    'verifier-only',
}

VALID_XI_SPECULATION_POLICIES = {
    'never',
    'safe',
}

VALID_XI_VN_KINDS = {
    'memory-read',
    'none',
    'pure',
}

VALID_XI_ALGEBRAIC_TRAITS = {
    'associative',
    'commutative',
}

# TBAA groups partition the memory an op may touch.
#
#   'none'  -- the op touches no memory at all.  An op declaring a
#              memory-read/memory-write effect may NOT use it (see the
#              memory-scope rule in parse_xi_ops_def): conflating "no memory"
#              with "memory I cannot classify" makes such an op invisible to
#              xi_tbaa_may_alias, which is unsound rather than conservative.
#   'fresh' -- the op writes only into storage it allocates itself, which no
#              other value can reach yet.  Aliases nothing, by construction.
#   'top'   -- the op touches memory outside the lattice.  Aliases everything.
#   others  -- a concrete disjoint region.
VALID_XI_TBAA_GROUPS = {
    'array',
    'chan',
    'const',
    'field',
    'fresh',
    'global',
    'object',
    'none',
    'shared',
    'struct',
    'tls',
    'top',
    'tuple',
    'upval',
}

# Language-level synchronisation edge established by an op (spec §16.9.2).
# This is the *memory model* dimension, distinct from TBAA: it says which
# happens-before edge the op creates, which in turn tells the optimiser which
# direction ordinary memory operations must not move across it.
#
#   'none'     -- establishes no happens-before edge.
#   'acquire'  -- later memory operations must not move above this op.
#   'release'  -- earlier memory operations must not move below this op.
#   'acq-rel'  -- both.
#   'seq-cst'  -- both, and participates in a single total order.
#
# Ops whose ordering is chosen at runtime by an `Ordering` argument declare the
# strongest edge they can carry; this is the fail-closed upper bound.
VALID_XI_SYNC_ORDERS = {
    'none',
    'acquire',
    'release',
    'acq-rel',
    'seq-cst',
}

VALID_XI_RESULT_NATIVE_TYPES = {
    'i8',
    'u8',
    'i16',
    'u16',
    'i32',
    'u32',
    'i64',
    'u64',
    'f32',
    'f64',
    'bool',
}

VALID_XI_RESULT_KINDS = {
    'value',
    'void',
    'dynamic',
}

VALID_XI_RESULT_OWNERSHIPS = {
    'borrowed',
    'call-result',
    'none',
    'owned',
}

VALID_XI_BACKEND_REWRITES = {
    'none',
    'builtin',
}

VALID_XI_ESCAPE_USES = {
    'arg',
    'global',
    'heap',
    'none',
}

VALID_XI_ESCAPE_ALLOCS = {
    'heap',
    'none',
}

VALID_XI_OWN_USES = {
    'borrow',
    'consume',
    'method-args',
    'pass',
    'stored-value',
}

VALID_XI_IC_SITES = {
    'field',
    'method',
    'none',
}

VALID_XI_SEMANTIC_OWNERS = {
    'capability-provider',
    'declarative-primitive',
    'generated-specialization',
    'shared-semantic-kernel',
}

XI_SEMANTIC_CONSUMERS = {
    'semantic-plan': 1 << 0,
    'vm': 1 << 1,
    'aot-hosted': 1 << 2,
    'aot-freestanding': 1 << 3,
    'cgen': 1 << 4,
    'runtime': 1 << 5,
}

DEFAULT_SEMANTIC_PLAN_BINDING = (
    'src/plan/semantic/xr_semantic_ops.c',
    'xr_semantic_op_contract',
)


@dataclass
class XiOperandDef:
    kind: str
    name: str
    attrs: dict = field(default_factory=dict)


@dataclass
class XiResultDef:
    kind: str
    name: str
    attrs: dict = field(default_factory=dict)


@dataclass
class XiOpDef:
    name: str
    ident: str
    cls: str
    arity: int
    operands: list[XiOperandDef]
    results: list[XiResultDef]
    effects: list
    requires: list
    observable: list
    targets: list
    observable_contract: str
    result_kind: str
    result_ownership: str
    result_native_type: str
    lowering_policy: str
    speculation: str
    vn_kind: str
    algebraic: list
    tbaa_group: str
    sync_order: str
    backend_rewrite: str
    backend_rewrite_name: str | None
    escape_use: str
    escape_alloc: str
    own_use: str
    ic_site: str
    negated_op: str | None


@dataclass(frozen=True)
class XiProductionBinding:
    consumer: str
    path: str
    symbol: str


@dataclass(frozen=True)
class XiObservableOwnerDef:
    name: str
    category: str
    operations: tuple[str, ...]
    consumers: tuple[str, ...]
    cgen_adapter: str
    production_bindings: tuple[XiProductionBinding, ...]


@dataclass(frozen=True)
class XiObservableOperation:
    operation: str
    category: str
    owner: str
    operation_id_hi: int
    operation_id_lo: int
    owner_id_hi: int
    owner_id_lo: int
    observable_contract: str
    consumers: tuple[str, ...]
    consumer_bits: int
    cgen_adapter: str
    production_bindings: tuple[XiProductionBinding, ...]


def _xi_c_ident(token: str) -> str:
    ident = re.sub(r'[^0-9A-Za-z_]', '_', token).upper()
    ident = re.sub(r'_+', '_', ident).strip('_')
    if ident and ident[0].isdigit():
        ident = '_' + ident
    return ident


def _xi_op_ident(name: str) -> str:
    if not name.startswith('xi.'):
        die(f"Xi op name must start with 'xi.': {name}")
    return _xi_c_ident(name[3:])


def _sexpr_atom_value(expr: SExpr, context: str) -> str:
    if not isinstance(expr, SAtom):
        die(f"{context}: expected atom")
    return expr.str_value


def _xi_get_kw(form: SList, keyword: str) -> SExpr | None:
    found = []
    for i, child in enumerate(form.children):
        if isinstance(child, SAtom) and child.value == keyword:
            if i + 1 >= len(form.children):
                die(f"{keyword}: missing value")
            found.append(form.children[i + 1])
    if len(found) > 1:
        die(f"duplicate {keyword}")
    return found[0] if found else None


def _xi_get_kw_str(form: SList, keyword: str, default: str = '') -> str:
    value = _xi_get_kw(form, keyword)
    if value is None:
        return default
    return _sexpr_atom_value(value, keyword)


def _xi_get_kw_list(form: SList, keyword: str) -> SList | None:
    value = _xi_get_kw(form, keyword)
    if value is None:
        return None
    if not isinstance(value, SList):
        die(f"{keyword}: expected list")
    return value


def _xi_parse_atom_list(expr: SList | None, context: str) -> list:
    if expr is None:
        return []
    values = []
    for child in expr.children:
        values.append(_sexpr_atom_value(child, context))
    return values


def _xi_parse_arity(expr: SExpr | None, default: int, context: str) -> int:
    if expr is None:
        return default
    value = _sexpr_atom_value(expr, context)
    if value == 'variadic':
        return 0xFF
    if not isinstance(expr, SAtom) or not expr.is_number:
        die(f"{context}: arity must be a number or variadic")
    arity = expr.int_value
    if arity < 0 or arity > 254:
        die(f"{context}: fixed arity must be in [0, 254]")
    return arity


def _xi_parse_value_defs(expr: SList | None, context: str, result: bool) -> list:
    if expr is None:
        return []
    values = []
    for entry in expr.children:
        if not isinstance(entry, SList) or len(entry.children) < 2:
            die(f"{context}: expected entries like (value $name)")
        kind = _sexpr_atom_value(entry.children[0], context)
        name = _sexpr_atom_value(entry.children[1], context)
        if not name.startswith('$'):
            die(f"{context}: value name must start with '$': {name}")
        attrs = {}
        i = 2
        while i < len(entry.children):
            key_expr = entry.children[i]
            if not isinstance(key_expr, SAtom) or not key_expr.is_keyword:
                die(f"{context}: expected attribute keyword")
            if i + 1 >= len(entry.children):
                die(f"{context}: missing value for {key_expr.value}")
            key = key_expr.value[1:]
            value = _sexpr_atom_value(entry.children[i + 1], context)
            attrs[key] = value
            i += 2
        item = XiResultDef(kind=kind, name=name, attrs=attrs)
        if not result:
            item = XiOperandDef(kind=kind, name=name, attrs=attrs)
        values.append(item)
    return values


def _xi_parse_backend_rewrite(expr: SList | None,
                              context: str) -> tuple[str, str | None]:
    if expr is None:
        return 'none', None
    if len(expr.children) != 2:
        die(f"{context}: expected (builtin name)")
    kind = _sexpr_atom_value(expr.children[0], context)
    if kind not in VALID_XI_BACKEND_REWRITES or kind == 'none':
        die(f"{context}: unknown backend rewrite '{kind}'")
    name = _sexpr_atom_value(expr.children[1], context)
    if not name:
        die(f"{context}: backend rewrite name cannot be empty")
    return kind, name


def parse_xi_ops_def(text: str, path: str = '<input>') -> list[XiOpDef]:
    forms = parse_sexpr(tokenize_sexpr(text, path), path)
    ops = []
    seen = set()
    for form in forms:
        if not isinstance(form, SList) or not form.children:
            die(f"{path}: top-level form must be a list")
        head = _sexpr_atom_value(form.children[0], path)
        if head in {'define-xi-semantic-owner', 'define-xi-observable-owner'}:
            continue
        if head != 'define-xi-op':
            die(f"{path}:{form.line}:{form.col}: expected define-xi-op")
        if len(form.children) < 2:
            die(f"{path}:{form.line}:{form.col}: missing Xi op name")
        name = _sexpr_atom_value(form.children[1], 'define-xi-op')
        if name in seen:
            die(f"{path}: duplicate Xi op '{name}'")
        seen.add(name)
        ident = _xi_op_ident(name)
        cls = _xi_get_kw_str(form, ':class')
        if not cls:
            die(f"{path}: Xi op '{name}' is missing :class")
        operands = _xi_parse_value_defs(_xi_get_kw_list(form, ':operands'),
                                        f"{name}:operands", result=False)
        results = _xi_parse_value_defs(_xi_get_kw_list(form, ':results'),
                                       f"{name}:results", result=True)
        arity = _xi_parse_arity(_xi_get_kw(form, ':arity'), len(operands), f"{name}:arity")
        effects = _xi_parse_atom_list(_xi_get_kw_list(form, ':effects'), f"{name}:effects")
        for effect in effects:
            if effect not in VALID_XI_EFFECTS:
                die(f"{path}: Xi op '{name}' uses unknown effect '{effect}'")
        requires = _xi_parse_atom_list(_xi_get_kw_list(form, ':requires'), f"{name}:requires")
        observable = _xi_parse_atom_list(_xi_get_kw_list(form, ':observable'),
                                         f"{name}:observable")
        targets = _xi_parse_atom_list(_xi_get_kw_list(form, ':targets'), f"{name}:targets")
        if not targets:
            die(f"{path}: Xi op '{name}' is missing :targets")
        for target in targets:
            if target not in VALID_XI_TARGETS:
                die(f"{path}: Xi op '{name}' uses unknown target '{target}'")
        # The default label is part of the hashed semantic op identity. It is a
        # stable name, not a path that must exist in the source tree.
        observable_contract = _xi_get_kw_str(
            form, ':observable-contract', 'contracts/xi-canonical-ops.md')
        contract_path = Path(observable_contract)
        if (not observable_contract or '\\' in observable_contract or contract_path.is_absolute()
                or '..' in contract_path.parts):
            die(f"{path}: Xi op '{name}' has invalid observable contract "
                f"'{observable_contract}'")
        result_native_type = _xi_get_kw_str(form, ':result-native-type', 'none')
        if result_native_type != 'none' and result_native_type not in VALID_XI_RESULT_NATIVE_TYPES:
            die(f"{path}: Xi op '{name}' uses unknown result native type "
                f"'{result_native_type}'")
        result_kind = _xi_get_kw_str(form, ':result-kind', 'value')
        if result_kind not in VALID_XI_RESULT_KINDS:
            die(f"{path}: Xi op '{name}' uses unknown result kind '{result_kind}'")
        result_ownership = _xi_get_kw_str(form, ':result-ownership', 'owned')
        if result_ownership not in VALID_XI_RESULT_OWNERSHIPS:
            die(f"{path}: Xi op '{name}' uses unknown result ownership "
                f"'{result_ownership}'")
        if result_kind == 'void' and result_native_type != 'none':
            die(f"{path}: Xi op '{name}' cannot combine void result kind with "
                f"result native type '{result_native_type}'")
        lowering_policy = _xi_get_kw_str(form, ':lowering-policy', 'generated')
        if lowering_policy not in VALID_XI_LOWERING_POLICIES:
            die(f"{path}: Xi op '{name}' uses unknown lowering policy "
                f"'{lowering_policy}'")
        speculation = _xi_get_kw_str(form, ':speculation', 'never')
        if speculation not in VALID_XI_SPECULATION_POLICIES:
            die(f"{path}: Xi op '{name}' uses unknown speculation policy "
                f"'{speculation}'")
        vn_kind = _xi_get_kw_str(form, ':vn-kind', 'none')
        if vn_kind not in VALID_XI_VN_KINDS:
            die(f"{path}: Xi op '{name}' uses unknown value-numbering kind "
                f"'{vn_kind}'")
        algebraic = _xi_parse_atom_list(_xi_get_kw_list(form, ':algebraic'),
                                        f"{name}:algebraic")
        for trait in algebraic:
            if trait not in VALID_XI_ALGEBRAIC_TRAITS:
                die(f"{path}: Xi op '{name}' uses unknown algebraic trait "
                    f"'{trait}'")
        tbaa_group = _xi_get_kw_str(form, ':tbaa-group', 'none')
        if tbaa_group not in VALID_XI_TBAA_GROUPS:
            die(f"{path}: Xi op '{name}' uses unknown TBAA group "
                f"'{tbaa_group}'")
        # Memory-scope rule (fail-closed): an op that reads or writes memory
        # must say which memory.  'none' means "touches no memory"; using it
        # for unclassified memory makes the op invisible to alias analysis,
        # so stores through it stop killing loads and the op silently stops
        # being a barrier.  Declare a concrete group, 'fresh' (writes only
        # into storage this op allocates), or 'top' (unknown memory).
        touches_memory = bool({'memory-read', 'memory-write'} & set(effects))
        if touches_memory and tbaa_group == 'none':
            die(f"{path}: Xi op '{name}' declares a memory effect but no "
                f":tbaa-group; use a concrete group, 'fresh' (writes only "
                f"into its own fresh allocation) or 'top' (unclassified "
                f"memory). 'none' means 'touches no memory' and would make "
                f"this op invisible to alias analysis")
        if not touches_memory and tbaa_group != 'none':
            die(f"{path}: Xi op '{name}' declares :tbaa-group "
                f"'{tbaa_group}' without any memory effect; a TBAA group "
                f"only classifies memory an op actually touches")
        if tbaa_group == 'fresh' and 'memory-read' in effects:
            die(f"{path}: Xi op '{name}' cannot use :tbaa-group fresh with a "
                f"memory-read effect; 'fresh' claims the op only writes "
                f"storage nothing else can reach, so it has nothing to read")
        sync_order = _xi_get_kw_str(form, ':sync', 'none')
        if sync_order not in VALID_XI_SYNC_ORDERS:
            die(f"{path}: Xi op '{name}' uses unknown sync order "
                f"'{sync_order}'")
        if sync_order != 'none' and not (touches_memory or
                                         {'side-effect', 'may-suspend'} & set(effects)):
            die(f"{path}: Xi op '{name}' declares :sync '{sync_order}' but "
                f"has no memory, side-effect or suspension effect; a "
                f"synchronisation edge needs an observable operation to "
                f"attach to")
        # A barrier that can be speculated or value-numbered is not a barrier:
        # duplicating it invents an edge and eliminating it removes one. Both
        # columns must pin the op in place, and both are checked here rather
        # than per-value in the verifier because they are facts about the op.
        if sync_order != 'none' and speculation != 'never':
            die(f"{path}: Xi op '{name}' declares :sync '{sync_order}' with "
                f":speculation '{speculation}'; a synchronisation edge must "
                f"not be speculatable, since executing it on a path that "
                f"would not have reached it invents an ordering edge")
        if sync_order != 'none' and vn_kind != 'none':
            die(f"{path}: Xi op '{name}' declares :sync '{sync_order}' with "
                f":vn-kind '{vn_kind}'; a synchronisation edge must not be "
                f"value-numbered, since CSE-ing two of them removes an edge")
        escape_use = _xi_get_kw_str(form, ':escape-use', 'none')
        if escape_use not in VALID_XI_ESCAPE_USES:
            die(f"{path}: Xi op '{name}' uses unknown escape-use "
                f"'{escape_use}'")
        escape_alloc = _xi_get_kw_str(form, ':escape-alloc', 'none')
        if escape_alloc not in VALID_XI_ESCAPE_ALLOCS:
            die(f"{path}: Xi op '{name}' uses unknown escape-alloc "
                f"'{escape_alloc}'")
        # Task 219 C5 (fail-closed operand ownership): every Xi op MUST declare
        # its operand-ownership column explicitly. There is no default guess —
        # an undeclared op is a compile error. This structurally eliminates the
        # incident-5 class (a receiver silently defaulting to `consume`).
        if _xi_get_kw(form, ':own-use') is None:
            die(f"{path}: Xi op '{name}' is missing required :own-use "
                f"(one of {sorted(VALID_XI_OWN_USES)}); ownership must be "
                f"declared explicitly (task 219 C5, no default)")
        own_use = _xi_get_kw_str(form, ':own-use')
        if own_use not in VALID_XI_OWN_USES:
            die(f"{path}: Xi op '{name}' uses unknown own-use "
                f"'{own_use}'")
        ic_site = _xi_get_kw_str(form, ':ic-site', 'none')
        if ic_site not in VALID_XI_IC_SITES:
            die(f"{path}: Xi op '{name}' uses unknown ic-site "
                f"'{ic_site}'")
        negated_op = _xi_get_kw_str(form, ':negates-to')
        if negated_op and not negated_op.startswith('xi.'):
            die(f"{path}: Xi op '{name}' has invalid negates-to target "
                f"'{negated_op}'")
        backend_rewrite, backend_rewrite_name = _xi_parse_backend_rewrite(
            _xi_get_kw_list(form, ':backend-rewrite'),
            f"{name}:backend-rewrite")
        if backend_rewrite != 'none' and lowering_policy == 'verifier-only':
            die(f"{path}: Xi op '{name}' cannot combine backend rewrite with "
                "verifier-only lowering")
        ops.append(XiOpDef(name=name, ident=ident, cls=cls, arity=arity, operands=operands,
                           results=results, effects=effects, requires=requires,
                           observable=observable, targets=targets,
                           observable_contract=observable_contract,
                           result_kind=result_kind,
                           result_ownership=result_ownership,
                           result_native_type=result_native_type,
                           lowering_policy=lowering_policy,
                           speculation=speculation,
                           vn_kind=vn_kind,
                           algebraic=algebraic,
                           tbaa_group=tbaa_group,
                           sync_order=sync_order,
                           backend_rewrite=backend_rewrite,
                           backend_rewrite_name=backend_rewrite_name,
                           escape_use=escape_use,
                           escape_alloc=escape_alloc,
                           own_use=own_use,
                           ic_site=ic_site,
                           negated_op=negated_op if negated_op else None))
    op_by_name = {op.name: op for op in ops}
    for op in ops:
        if op.negated_op is None:
            continue
        target = op_by_name.get(op.negated_op)
        if target is None:
            die(f"{path}: Xi op '{op.name}' negates to unknown op "
                f"'{op.negated_op}'")
        if op.cls != 'comparison' or target.cls != 'comparison':
            die(f"{path}: Xi op '{op.name}' negates-to must connect "
                "comparison ops")
        if target.negated_op != op.name:
            die(f"{path}: Xi op '{op.name}' negates-to relation is not "
                f"symmetric with '{target.name}'")
    return ops


def parse_xi_semantic_owners(text: str, ops: list[XiOpDef],
                             path: str = '<input>') -> dict[str, str]:
    forms = parse_sexpr(tokenize_sexpr(text, path), path)
    op_names = {op.name for op in ops}
    owners: dict[str, str] = {}
    category_count = {category: 0 for category in VALID_XI_SEMANTIC_OWNERS}
    for form in forms:
        if not isinstance(form, SList) or not form.children:
            die(f"{path}: top-level form must be a list")
        head = _sexpr_atom_value(form.children[0], path)
        if head != 'define-xi-semantic-owner':
            continue
        if len(form.children) < 2:
            die(f"{path}:{form.line}:{form.col}: missing semantic owner category")
        category = _sexpr_atom_value(form.children[1], 'define-xi-semantic-owner')
        if category not in VALID_XI_SEMANTIC_OWNERS:
            die(f"{path}: unknown Xi semantic owner category '{category}'")
        category_count[category] += 1
        if category_count[category] != 1:
            die(f"{path}: duplicate Xi semantic owner category '{category}'")
        operation_list = _xi_get_kw_list(form, ':operations')
        if operation_list is None:
            die(f"{path}: semantic owner category '{category}' is missing :operations")
        for operation in _xi_parse_atom_list(operation_list, f"{category}:operations"):
            if operation not in op_names:
                die(f"{path}: semantic owner category '{category}' names unknown op "
                    f"'{operation}'")
            if operation in owners:
                die(f"{path}: Xi op '{operation}' has multiple semantic owners")
            owners[operation] = category
    missing_categories = sorted(category for category, count in category_count.items()
                                if count == 0)
    if missing_categories:
        die(f"{path}: missing Xi semantic owner categories: "
            f"{', '.join(missing_categories)}")
    missing_ops = sorted(op_names - owners.keys())
    if missing_ops:
        die(f"{path}: Xi ops have no semantic owner: {', '.join(missing_ops)}")
    return owners


def _semantic_stable_id(name: str, hasher=None) -> tuple[int, int]:
    if hasher is None:
        digest = hashlib.sha256(b'xray-semantic-id-v1\0' + name.encode('utf-8')).digest()[:16]
    else:
        digest = hasher(name)
    if not isinstance(digest, bytes) or len(digest) != 16:
        die(f"stable ID hasher returned an invalid digest for '{name}'")
    return int.from_bytes(digest[:8], 'big'), int.from_bytes(digest[8:], 'big')


def _parse_production_bindings(expr: SList | None, consumers: tuple[str, ...],
                               context: str) -> tuple[XiProductionBinding, ...]:
    if expr is None:
        die(f"{context}: missing :production-bindings")
    bindings = []
    seen = set()
    for entry in expr.children:
        if not isinstance(entry, SList) or len(entry.children) != 3:
            die(f"{context}: production binding must be (consumer \"path\" \"symbol\")")
        consumer = _sexpr_atom_value(entry.children[0], context)
        path_expr = entry.children[1]
        symbol_expr = entry.children[2]
        if consumer not in XI_SEMANTIC_CONSUMERS:
            die(f"{context}: production binding names unknown consumer '{consumer}'")
        if consumer in seen:
            die(f"{context}: duplicate production binding for consumer '{consumer}'")
        if (not isinstance(path_expr, SAtom) or not path_expr.is_string or
                not isinstance(symbol_expr, SAtom) or not symbol_expr.is_string):
            die(f"{context}: production binding path and symbol must be strings")
        path_value = path_expr.str_value
        symbol_value = symbol_expr.str_value
        if not path_value or not symbol_value:
            die(f"{context}: production binding path and symbol cannot be empty")
        seen.add(consumer)
        bindings.append(XiProductionBinding(consumer, path_value, symbol_value))
    expected = set(consumers)
    if seen != expected:
        missing = sorted(expected - seen)
        extra = sorted(seen - expected)
        detail = []
        if missing:
            detail.append(f"missing bindings for {', '.join(missing)}")
        if extra:
            detail.append(f"unknown bindings for {', '.join(extra)}")
        die(f"{context}: {'; '.join(detail)}")
    return tuple(bindings)


def parse_xi_observable_owners(text: str, ops: list[XiOpDef],
                               semantic_owners: dict[str, str], path: str = '<input>',
                               id_hasher=None) -> tuple[list[XiObservableOwnerDef],
                                                        list[XiObservableOperation]]:
    forms = parse_sexpr(tokenize_sexpr(text, path), path)
    op_names = {op.name for op in ops}
    explicit_owners = []
    explicit_by_operation = {}
    owner_names = set()
    for form in forms:
        if not isinstance(form, SList) or not form.children:
            die(f"{path}: top-level form must be a list")
        head = _sexpr_atom_value(form.children[0], path)
        if head != 'define-xi-observable-owner':
            continue
        if len(form.children) < 2:
            die(f"{path}:{form.line}:{form.col}: missing observable owner name")
        name = _sexpr_atom_value(form.children[1], 'define-xi-observable-owner')
        if not name or name in owner_names:
            die(f"{path}: duplicate observable owner '{name}'")
        owner_names.add(name)
        category = _xi_get_kw_str(form, ':category')
        if category not in VALID_XI_SEMANTIC_OWNERS:
            die(f"{path}: observable owner '{name}' has unknown category '{category}'")
        operations = tuple(_xi_parse_atom_list(_xi_get_kw_list(form, ':operations'),
                                               f"{name}:operations"))
        if not operations:
            die(f"{path}: observable owner '{name}' has no operations")
        for operation in operations:
            if operation not in op_names:
                die(f"{path}: observable owner '{name}' names unknown operation '{operation}'")
            if operation in explicit_by_operation:
                die(f"{path}: Xi op '{operation}' has multiple observable owners")
            if semantic_owners.get(operation) != category:
                die(f"{path}: observable owner '{name}' category does not match '{operation}'")
            explicit_by_operation[operation] = name
        consumer_values = _xi_parse_atom_list(_xi_get_kw_list(form, ':consumers'),
                                              f"{name}:consumers")
        if not consumer_values:
            die(f"{path}: observable owner '{name}' has no consumers")
        consumers = tuple(consumer_values)
        if len(set(consumers)) != len(consumers):
            die(f"{path}: observable owner '{name}' has duplicate consumers")
        for consumer in consumers:
            if consumer not in XI_SEMANTIC_CONSUMERS:
                die(f"{path}: observable owner '{name}' names unknown consumer '{consumer}'")
        cgen_adapter = _xi_get_kw_str(form, ':cgen-adapter')
        if 'cgen' in consumers and not cgen_adapter:
            die(f"{path}: observable owner '{name}' is missing :cgen-adapter")
        if cgen_adapter and 'cgen' not in consumers:
            die(f"{path}: observable owner '{name}' has a cgen adapter without a cgen consumer")
        if cgen_adapter and not re.fullmatch(r'[A-Za-z_][A-Za-z0-9_]*', cgen_adapter):
            die(f"{path}: observable owner '{name}' has invalid cgen adapter '{cgen_adapter}'")
        bindings = _parse_production_bindings(_xi_get_kw_list(form, ':production-bindings'),
                                              consumers, name)
        explicit_owners.append(XiObservableOwnerDef(name, category, operations, consumers,
                                                    cgen_adapter, bindings))

    owner_by_name = {owner.name: owner for owner in explicit_owners}
    claimed_ids = {}

    def claim_stable_id(name: str) -> tuple[int, int]:
        stable_id = _semantic_stable_id(name, id_hasher)
        previous = claimed_ids.get(stable_id)
        if previous is not None and previous != name:
            die(f"{path}: stable semantic ID collision between '{previous}' and '{name}'")
        claimed_ids[stable_id] = name
        return stable_id

    operation_ids = {op.name: claim_stable_id(op.name) for op in ops}
    for owner in explicit_owners:
        claim_stable_id(owner.name)

    rows = []
    for op in ops:
        explicit_name = explicit_by_operation.get(op.name)
        if explicit_name:
            owner = owner_by_name[explicit_name]
            owner_id = claim_stable_id(owner.name)
            consumers = owner.consumers
            cgen_adapter = owner.cgen_adapter
            bindings = owner.production_bindings
        else:
            owner = None
            owner_id = operation_ids[op.name]
            consumers = ('semantic-plan',)
            cgen_adapter = ''
            bindings = (XiProductionBinding('semantic-plan', *DEFAULT_SEMANTIC_PLAN_BINDING),)
        consumer_bits = 0
        for consumer in consumers:
            consumer_bits |= XI_SEMANTIC_CONSUMERS[consumer]
        rows.append(XiObservableOperation(
            operation=op.name,
            category=semantic_owners[op.name],
            owner=owner.name if owner else op.name,
            operation_id_hi=operation_ids[op.name][0],
            operation_id_lo=operation_ids[op.name][1],
            owner_id_hi=owner_id[0],
            owner_id_lo=owner_id[1],
            observable_contract=op.observable_contract,
            consumers=consumers,
            consumer_bits=consumer_bits,
            cgen_adapter=cgen_adapter,
            production_bindings=bindings,
        ))
    return explicit_owners, rows


def _c_string_literal(value: str) -> str:
    escaped = (value.replace('\\', '\\\\')
                    .replace('"', '\\"')
                    .replace('\n', '\\n')
                    .replace('\r', '\\r')
                    .replace('\t', '\\t'))
    return f'"{escaped}"'


def _c_u64(value: int) -> str:
    return f'UINT64_C(0x{value:016x})'


def _c_u32(value: int) -> str:
    return f'UINT32_C(0x{value:08x})'


def _semantic_id_hex(hi: int, lo: int) -> str:
    return f'{hi:016x}{lo:016x}'


def build_semantic_owner_registry(rows: list[XiObservableOperation]) -> dict:
    operations = []
    owners_by_name = {}
    for row in rows:
        binding_rows = [
            {
                'consumer': binding.consumer,
                'path': binding.path,
                'symbol': binding.symbol,
            }
            for binding in row.production_bindings
        ]
        operation_row = {
            'operation': row.operation,
            'operation_id': _semantic_id_hex(row.operation_id_hi, row.operation_id_lo),
            'operation_id_hi': f'0x{row.operation_id_hi:016x}',
            'operation_id_lo': f'0x{row.operation_id_lo:016x}',
            'owner': row.owner,
            'owner_id': _semantic_id_hex(row.owner_id_hi, row.owner_id_lo),
            'owner_id_hi': f'0x{row.owner_id_hi:016x}',
            'owner_id_lo': f'0x{row.owner_id_lo:016x}',
            'observable_contract': row.observable_contract,
            'category': row.category,
            'consumers': list(row.consumers),
            'consumer_bits': f'0x{row.consumer_bits:08x}',
            'cgen_adapter': row.cgen_adapter or None,
            'production_bindings': binding_rows,
        }
        operations.append(operation_row)
        owner_row = owners_by_name.get(row.owner)
        if owner_row is None:
            owner_row = {
                'owner': row.owner,
                'owner_id': operation_row['owner_id'],
                'owner_id_hi': operation_row['owner_id_hi'],
                'owner_id_lo': operation_row['owner_id_lo'],
                'category': row.category,
                'operations': [],
                'consumers': list(row.consumers),
                'consumer_bits': operation_row['consumer_bits'],
                'cgen_adapter': operation_row['cgen_adapter'],
                'production_bindings': binding_rows,
            }
            owners_by_name[row.owner] = owner_row
        owner_row['operations'].append(row.operation)

    payload = {
        'schema': 1,
        'source': 'xisa/xi/ops.def',
        'consumers': {
            name: f'0x{bit:08x}' for name, bit in XI_SEMANTIC_CONSUMERS.items()
        },
        'owners': [owners_by_name[name] for name in sorted(owners_by_name)],
        'operations': operations,
    }
    canonical = json.dumps(payload, sort_keys=True, separators=(',', ':'),
                           ensure_ascii=False).encode('utf-8')
    fingerprint = hashlib.sha256(canonical).hexdigest()
    return {
        'schema': payload['schema'],
        'source': payload['source'],
        'canonical_fingerprint': fingerprint,
        'consumers': payload['consumers'],
        'owners': payload['owners'],
        'operations': payload['operations'],
    }


def generate_semantic_owner_ids_header(explicit_owners: list[XiObservableOwnerDef],
                                       rows: list[XiObservableOperation]) -> str:
    registry = build_semantic_owner_registry(rows)
    row_by_operation = {row.operation: row for row in rows}
    explicit_rows = [(owner, row_by_operation[owner.operations[0]])
                     for owner in explicit_owners]

    lines = [
        '/* AUTO-GENERATED by xisagen - DO NOT EDIT */',
        '/* Source: xisa/xi/ops.def */',
        '',
        '#ifndef XR_SEMANTIC_OWNER_IDS_GEN_H',
        '#define XR_SEMANTIC_OWNER_IDS_GEN_H',
        '',
        '/* Inline owner queries also appear in self-contained generated C. */',
        '#if defined(__GNUC__) || defined(__clang__)',
        '#define XR_SEMANTIC_OWNER_FUNCTION static inline __attribute__((unused))',
        '#else',
        '#define XR_SEMANTIC_OWNER_FUNCTION static inline',
        '#endif',

        '',
        '#include <stdbool.h>',
        '#include <stddef.h>',
        '#include <stdint.h>',
        '',
    ]
    for consumer, bit in XI_SEMANTIC_CONSUMERS.items():
        lines.append(f'#define XR_SEM_CONSUMER_{_xi_c_ident(consumer)} {_c_u32(bit)}')
    lines.extend([
        '',
        f'#define XR_SEMANTIC_OWNER_REGISTRY_FINGERPRINT "{registry["canonical_fingerprint"]}"',
        '',
    ])
    for owner in explicit_owners:
        row = row_by_operation[owner.operations[0]]
        ident = _xi_c_ident(owner.name)
        lines.append(f'#define XR_SEM_OWNER_ID_{ident}_HI {_c_u64(row.owner_id_hi)}')
        lines.append(f'#define XR_SEM_OWNER_ID_{ident}_LO {_c_u64(row.owner_id_lo)}')
        lines.append(f'#define XR_SEM_OWNER_ID_{ident}_CONSUMERS {_c_u32(row.consumer_bits)}')
    lines.extend([
        '',
        'XR_SEMANTIC_OWNER_FUNCTION uint32_t xr_semantic_owner_consumer_bits(uint64_t owner_id_hi,',
        '                                                        uint64_t owner_id_lo) {',
    ])
    for owner, row in explicit_rows:
        ident = _xi_c_ident(owner.name)
        lines.extend([
            f'    if (owner_id_hi == XR_SEM_OWNER_ID_{ident}_HI &&',
            f'        owner_id_lo == XR_SEM_OWNER_ID_{ident}_LO)',
            f'        return XR_SEM_OWNER_ID_{ident}_CONSUMERS;',
        ])
    lines.extend([
        '    return 0;',
        '}',
        '',
        'XR_SEMANTIC_OWNER_FUNCTION bool xr_semantic_owner_has_consumer(uint64_t owner_id_hi,',
        '                                                   uint64_t owner_id_lo,',
        '                                                   uint32_t consumer_bit) {',
        '    uint32_t bits = xr_semantic_owner_consumer_bits(owner_id_hi, owner_id_lo);',
        '    return bits != 0 && consumer_bit != 0 && (bits & consumer_bit) != 0;',
        '}',
        '',
        'XR_SEMANTIC_OWNER_FUNCTION const char *xr_semantic_owner_cgen_adapter(uint64_t owner_id_hi,',
        '                                                           uint64_t owner_id_lo) {',
    ])
    for owner, row in explicit_rows:
        if not row.cgen_adapter:
            continue
        ident = _xi_c_ident(owner.name)
        lines.extend([
            f'    if (owner_id_hi == XR_SEM_OWNER_ID_{ident}_HI &&',
            f'        owner_id_lo == XR_SEM_OWNER_ID_{ident}_LO)',
            f'        return {_c_string_literal(row.cgen_adapter)};',
        ])
    lines.extend([
        '    return NULL;',
        '}',
        '',
        '#endif  /* XR_SEMANTIC_OWNER_IDS_GEN_H */',
        '',
    ])
    return '\n'.join(lines)


def cmd_semantic_ops(args: list[str]):
    if len(args) != 2:
        die("usage: xisagen.py semantic-ops <ops.def> <output-root>")
    source = read_file(args[0])
    ops = parse_xi_ops_def(source, args[0])
    if not ops:
        die(f"no Xi ops parsed from {args[0]}")
    owners = parse_xi_semantic_owners(source, ops, args[0])
    explicit_owners, observable_rows = parse_xi_observable_owners(
        source, ops, owners, args[0])
    output_root = args[1]
    outputs = {
        'src/shared/xr_semantic_owner_ids_gen.h':
            generate_semantic_owner_ids_header(explicit_owners, observable_rows),
    }
    for relative, content in outputs.items():
        output = os.path.join(output_root, *relative.split('/'))
        write_file(output, content)
        print(f"xisagen: generated {output}", file=sys.stderr)
    print(f"xisagen: generated {len(ops)} target-neutral semantic op contracts",
          file=sys.stderr)


def main() -> None:
    if len(sys.argv) < 2 or sys.argv[1] != "semantic-ops":
        die("usage: xisagen.py semantic-ops <ops.def> <output-root>")
    cmd_semantic_ops(sys.argv[2:])


if __name__ == "__main__":
    main()
