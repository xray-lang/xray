/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_tree_facts_references.inc.c - Every name that the text writes, and what it means
 *
 * KEY CONCEPT:
 *   A reference has what the name means and what runs there. `Box(1)` names a
 *   class and runs its constructor. How a name is used follows from the node
 *   around it.
 */
/* ---- Where a node stands ---- */

/* A node comes before the nodes under it, so one pass from the front is enough. */
static void facts_place_nodes(SourceFacts *f) {
    for (uint32_t m = 0; m < f->view->module_count && facts_ok(f); ++m) {
        const XrHirModule *module = &f->view->modules[m];
        for (XrHirId n = module->first_node; n < module->first_node + module->node_count; ++n) {
            const XrHirNode *row = facts_node(f, n);
            /* The value that a field starts with runs for the type around it. */
            const XrHirDefId function = row->kind == XR_HIR_NODE_FUNCTION ? row->data :
                row->kind == XR_HIR_NODE_MEMBER ? facts_def(f, row->data)->parent : f->functions[n];
            for (uint32_t i = 0; i < row->count; ++i) {
                const XrHirId child = facts_written_child(f, n, i);
                f->parents[child] = n;
                f->slots[child] = i;
                f->functions[child] = function;
            }
            if (row->kind == XR_HIR_NODE_CLOSURE && row->data) f->closures[row->data] = row->type;
        }
    }
    f->parents[0] = f->slots[0] = f->functions[0] = 0;
}
static bool facts_is_callee(const SourceFacts *f, XrHirId node) {
    return facts_node(f, f->parents[node])->kind == XR_HIR_NODE_CALL && !f->slots[node];
}

/* ---- Rows ---- */

typedef struct FactName {
    XrXirSourceRange range;
    uint32_t declaration, target; /* zero for a target that is what the name means */
    XrXirSourceAccess access;
    const char *member;
    bool of_object;
} FactName;

static uint32_t facts_refer(SourceFacts *f, FactName name) {
    if (!name.declaration || !name.range.line) return 0;
    XrXirSourceReference *row = facts_row(f, &f->references, sizeof(*row));
    if (!row) return 0;
    *row = (XrXirSourceReference){.range = name.range, .declaration = name.declaration,
        .target = name.target ? name.target : name.declaration, .access = name.access, .member = name.member,
        .of_object = name.of_object};
    return f->references.count;
}
static void facts_mark(SourceFacts *f, XrXirSourceRange range, uint32_t declaration, XrXirSourceMarkerRole role) {
    XrXirSourceMarker *row = declaration && range.line ? facts_row(f, &f->markers, sizeof(*row)) : NULL;
    if (row) *row = (XrXirSourceMarker){range, declaration, role};
}
static void facts_mark_mode(SourceFacts *f, uint32_t module, XrHirSpan at, uint32_t mode, uint32_t declaration) {
    if (mode == XR_PARAM_REF) facts_mark(f, facts_name_at(module, at.line, at.column, 3), declaration, XR_XIR_SOURCE_MARKER_REF);
    if (mode == XR_PARAM_MOVE) facts_mark(f, facts_name_at(module, at.line, at.column, 4), declaration, XR_XIR_SOURCE_MARKER_MOVE);
}
/* A name that stands in the text and means nothing that is known. */
static void facts_note_unresolved(SourceFacts *f, XrXirSourceRange range, const char *name) {
    XrXirSourceUnresolved *row = range.line && name ? facts_row(f, &f->unresolved, sizeof(*row)) : NULL;
    if (row) *row = (XrXirSourceUnresolved){range, name};
}

/* ---- How a name is used ---- */

/* Whether the member that a FIELD names changes the object in front of it. */
static bool facts_changes_object(const SourceFacts *f, XrHirId field) {
    const XrHirMemberName *member = facts_member(f, facts_node(f, field)->member);
    if (!member) return false;
    const XrNativeTypeDeclaration *type = member->native_type ? xr_native_declaration_by_id(member->native_type) : NULL;
    if (type && member->native && member->native <= type->member_count)
        return type->members[member->native - 1].receiver == XR_NATIVE_RECEIVER_REF;
    const XrHirDefId receiver = facts_def(f, member->target)->kind == XR_HIR_DEF_METHOD ?
        facts_signature(f, member->target)->receiver : 0;
    return receiver && facts_def(f, receiver)->mode == XR_PARAM_REF;
}
/* A name stands for an object of a class, which has its parts elsewhere. */
static bool facts_holds_object(const SourceFacts *f, XrHirId node) {
    const XrHirTypeId type = facts_node(f, node)->type;
    const XrXirTypeNode *row = type ? xr_xir_type_node(f->view->pool, xr_hir_type_of(type)) : NULL;
    return row && row->kind == XR_XIR_TYPE_NOMINAL &&
        facts_def(f, f->view->nominals[row->nominal.declaration])->kind == XR_HIR_DEF_CLASS;
}
/* Whether a call may change the place that the argument names. */
static bool facts_lends_argument(const SourceFacts *f, XrHirId call, uint32_t slot) {
    const uint32_t row = facts_node(f, call)->data;
    return row && slot && xr_call_arg_access_lends(
        (XrCallArgAccess)f->view->arguments[f->view->calls[row - 1].first_argument + slot - 1].access);
}
/* What happens to the value behind a name. A change of a part changes it too. */
static XrXirSourceAccess facts_place_access(const SourceFacts *f, XrHirId node) {
    XrHirId part = node;
    const XrHirNode *around = facts_node(f, f->parents[part]);
    while ((around->kind == XR_HIR_NODE_FIELD || around->kind == XR_HIR_NODE_INDEX) && !f->slots[part]) {
        if (around->kind == XR_HIR_NODE_FIELD && facts_changes_object(f, f->parents[part])) return XR_XIR_SOURCE_READ_WRITE;
        if (facts_holds_object(f, part)) return XR_XIR_SOURCE_READ;
        part = f->parents[part];
        around = facts_node(f, f->parents[part]);
    }
    if (around->kind == XR_HIR_NODE_CALL && facts_lends_argument(f, f->parents[part], f->slots[part])) return XR_XIR_SOURCE_READ_WRITE;
    if (around->kind == XR_HIR_NODE_MOVE || (around->kind == XR_HIR_NODE_UPDATE && !f->slots[part])) return XR_XIR_SOURCE_READ_WRITE;
    if (around->kind != XR_HIR_NODE_ASSIGN || f->slots[part]) return XR_XIR_SOURCE_READ;
    return part == node ? XR_XIR_SOURCE_WRITE : XR_XIR_SOURCE_READ_WRITE;
}
/* The call that a name or the member after a dot is the callee of, or zero. */
static XrHirId facts_call_of(const SourceFacts *f, XrHirId node) {
    if (facts_node(f, f->parents[node])->kind == XR_HIR_NODE_SPECIALIZE && !f->slots[node]) node = f->parents[node];
    return facts_is_callee(f, node) ? f->parents[node] : 0;
}
/* `len(value)` runs the method that the type of the value has for it, or zero. */
static XrHirDefId facts_len_method(const SourceFacts *f, XrHirDefId called, XrHirId call) {
    const XrHirTypeId type = facts_node(f, facts_written_child(f, call, 1))->type;
    const XrXirTypeNode *row = type ? xr_xir_type_node(f->view->pool, xr_hir_type_of(type)) : NULL;
    const XrHirDefId owner = row && row->kind == XR_XIR_TYPE_NOMINAL ? f->view->nominals[row->nominal.declaration] : 0;
    const XrHirTextId name = facts_def(f, called)->name;
    if (!owner || strcmp(facts_text(f, name), "len")) return 0;
    for (XrHirDefId d = facts_def(f, owner)->first; d; d = facts_def(f, d)->next)
        if (facts_def(f, d)->kind == XR_HIR_DEF_METHOD && facts_def(f, d)->name == name) return d;
    return 0;
}
/* The access of a name that means `subject`, and what runs when that is a call. */
static XrXirSourceAccess facts_access(SourceFacts *f, XrHirId node, XrHirDefId subject, uint32_t *target) {
    const uint32_t kind = facts_def(f, subject)->kind;
    const XrHirId call = facts_call_of(f, node);
    const XrHirCall *row = call && facts_node(f, call)->data ? &f->view->calls[facts_node(f, call)->data - 1] : NULL;
    if (facts_is_type(kind)) {
        const bool makes = row && (row->form == XR_HIR_CALL_CONSTRUCT || row->callable);
        /* A class without a constructor gets one that runs that of its base. */
        const XrHirDefinition *made = facts_def(f, makes ? row->callable : 0);
        if (made->kind != XR_HIR_DEF_CONSTRUCTOR || made->parent == subject) {
            const uint32_t runs = facts_declaration(f, makes ? row->callable : 0);
            if (runs) *target = runs;
        }
        return makes ? XR_XIR_SOURCE_CALL : XR_XIR_SOURCE_TYPE_USE;
    }
    if (kind == XR_HIR_DEF_BUILTIN_TYPE && row) return XR_XIR_SOURCE_CALL;
    const uint32_t method = kind == XR_HIR_DEF_BUILTIN_FUNCTION && row ? facts_declaration(f, facts_len_method(f, subject, call)) : 0;
    if (method) *target = method;
    if (facts_is_callable(kind) || kind == XR_HIR_DEF_BUILTIN_FUNCTION)
        return row || facts_def(f, subject)->flags & XR_HIR_DEF_GETTER ? XR_XIR_SOURCE_CALL : XR_XIR_SOURCE_FUNCTION_VALUE;
    return facts_place_access(f, node);
}

/* ---- Names in expressions ---- */

static XrXirSourceRange facts_member_range(const SourceFacts *f, uint32_t module, const XrHirMemberName *member) {
    return facts_name_at(module, member->line, member->column, facts_text_length(f, member->name));
}
/* A plain name, or the last one of `module.name` and `Type.name`. */
static void facts_name_reference(SourceFacts *f, uint32_t module, XrHirId node) {
    const XrHirNode *row = facts_node(f, node);
    const XrHirMemberName *member = row->flags & XR_HIR_FLAG_MARKED ? NULL : facts_member(f, row->member);
    const XrHirSpan *span = &f->view->spans[node - 1];
    const uint32_t length = facts_text_length(f, facts_def(f, row->data)->name);
    if (!row->data) {
        if (member) facts_note_unresolved(f, facts_member_range(f, module, member), facts_text(f, member->name));
        return;
    }
    FactName name = {.range = member ? facts_member_range(f, module, member) :
        facts_name_at(module, span->line, span->column, length)};
    /* The compiler reads a value again under the position of what needs it. */
    if (!member && row->flags & XR_HIR_FLAG_SYNTHESIZED &&
        (span->end_line != span->line || span->end_column != span->column + length)) return;
    const XrHirDefId subject = facts_subject(f, row->data);
    const XrHirDefId meaning = facts_meaning(f, row->data);
    name.declaration = facts_declaration(f, member ? meaning : row->data);
    name.target = facts_declaration(f, meaning);
    name.access = facts_access(f, node, subject, &name.target);
    f->named[node] = facts_refer(f, name);
    if (row->flags & XR_HIR_FLAG_MARKED && row->member) {
        const XrHirMemberName *mark = facts_member(f, row->member);
        facts_mark(f, facts_name_at(module, mark->line, mark->column, 3), name.declaration, XR_XIR_SOURCE_MARKER_REF_PLACE);
    }
}
static void facts_this_reference(SourceFacts *f, uint32_t module, XrHirId node) {
    const XrHirNode *row = facts_node(f, node);
    const XrHirSpan *span = &f->view->spans[node - 1];
    const uint32_t receiver = facts_declaration(f, row->data);
    f->named[node] = facts_refer(f, (FactName){.range = facts_name_at(module, span->line, span->column, 4),
        .declaration = receiver, .access = facts_place_access(f, node)});
    if (row->flags & XR_HIR_FLAG_MARKED && row->member) {
        const XrHirMemberName *mark = facts_member(f, row->member);
        facts_mark(f, facts_name_at(module, mark->line, mark->column, 3), receiver, XR_XIR_SOURCE_MARKER_REF_PLACE);
    }
}
/* What every enum value has without a declaration, or NULL. */
static const char *facts_aspect_name(const char *name) {
    static const char *const aspects[] = {"name", "ordinal", "toString"};
    for (size_t i = 0; i < XR_COUNTOF(aspects); ++i)
        if (!strcmp(name, aspects[i])) return aspects[i];
    return NULL;
}
static const char *facts_aspect(const SourceFacts *f, XrHirId field, const XrHirMemberName *member, XrHirDefId *owner) {
    const XrHirTypeId type = facts_node(f, facts_child(f, field, 0))->type;
    const XrXirTypeNode *node = type ? xr_xir_type_node(f->view->pool, xr_hir_type_of(type)) : NULL;
    *owner = node && node->kind == XR_XIR_TYPE_NOMINAL ? f->view->nominals[node->nominal.declaration] : 0;
    if (facts_def(f, *owner)->kind != XR_HIR_DEF_ENUM) return NULL;
    return facts_aspect_name(facts_text(f, member->name));
}
/* `value.member` */
static void facts_field_reference(SourceFacts *f, uint32_t module, XrHirId node) {
    const XrHirMemberName *member = facts_member(f, facts_node(f, node)->member);
    if (!member) return;
    FactName name = {.range = facts_member_range(f, module, member)};
    const XrNativeTypeDeclaration *type = member->native_type ? xr_native_declaration_by_id(member->native_type) : NULL;
    XrHirDefId owner = 0;
    const char *aspect = NULL;
    if (member->target) {
        name.declaration = facts_declaration(f, member->target);
        name.access = facts_access(f, node, member->target, &name.target);
        /* A member of a built-in type can be a function with another name. */
        name.member = type || facts_def(f, member->target)->name != member->name ? facts_text(f, member->name) : NULL;
        name.of_object = type && !(member->native && member->native <= type->member_count &&
            type->members[member->native - 1].is_static);
    } else if (type && member->native && member->native <= type->member_count) {
        name.declaration = facts_builtin(f, (FactOrigin){.type = type, .member = &type->members[member->native - 1]});
        name.access = facts_call_of(f, node) ? XR_XIR_SOURCE_CALL : XR_XIR_SOURCE_READ;
    } else if ((aspect = facts_aspect(f, node, member, &owner)) != NULL) {
        name.declaration = facts_builtin(f, (FactOrigin){.definition = owner, .aspect = aspect});
        name.access = facts_call_of(f, node) ? XR_XIR_SOURCE_CALL : XR_XIR_SOURCE_READ;
    }
    f->named[node] = facts_refer(f, name);
    if (!f->named[node]) facts_note_unresolved(f, name.range, facts_text(f, member->name));
}
/* `super.method()` */
static void facts_super_reference(SourceFacts *f, uint32_t module, XrHirId node) {
    const XrHirMemberName *member = facts_member(f, facts_node(f, node)->member);
    const XrHirId call = facts_call_of(f, node);
    if (!member || !call || !facts_node(f, call)->data) return;
    f->named[node] = facts_refer(f, (FactName){.range = facts_member_range(f, module, member),
        .declaration = facts_declaration(f, f->view->calls[facts_node(f, call)->data - 1].callable), .access = XR_XIR_SOURCE_CALL});
}
/* An operator that a type declares is a call, and its name is the operator. */
static void facts_operator_reference(SourceFacts *f, uint32_t module, XrHirId node) {
    const XrHirNode *row = facts_node(f, node);
    const XrHirSpan *span = &f->view->spans[node - 1];
    const XrHirDefId method = row->operator_call ? f->view->calls[row->operator_call - 1].callable : 0;
    if (!facts_def(f, method)->operator_code) return;
    const uint32_t length = (row->flags & XR_HIR_FLAG_COMPOUND) || row->data == XR_HIR_EQUAL || row->data == XR_HIR_UNEQUAL ||
        row->data == XR_HIR_LESS_EQUAL || row->data == XR_HIR_GREATER_EQUAL ? 2 : 1;
    f->named[node] = facts_refer(f, (FactName){.range = facts_name_at(module, span->line, span->column, length),
        .declaration = facts_declaration(f, method), .access = XR_XIR_SOURCE_CALL});
}
/* The fields of `Point{x: 1}`, `Shape.Circle{r: 2}` and a pattern of these. */
static void facts_member_references(SourceFacts *f, uint32_t module, XrHirId node) {
    const XrHirNode *row = facts_node(f, node);
    const bool pattern = row->kind == XR_HIR_NODE_VARIANT_SHAPE;
    for (uint32_t i = 1; row->data && i < row->count && facts_ok(f); ++i) {
        const XrHirMemberName *member = facts_member(f, row->data + i - 1);
        const XrXirSourceRange range = facts_member_range(f, module, member);
        const uint32_t field = facts_declaration(f, member->target);
        if (!field) facts_note_unresolved(f, range, facts_text(f, member->name));
        (void)facts_refer(f, (FactName){.range = range, .declaration = field});
        const XrHirNode *value = facts_node(f, facts_child(f, node, i));
        const XrHirDefinition *binding = facts_def(f, pattern && value->kind == XR_HIR_NODE_NAME ? value->data : 0);
        if (!field || binding->range.line != member->line || binding->range.column != member->column) continue;
        /* One name both selects the field and declares the variable. */
        const uint32_t declared = facts_declaration(f, value->data);
        FACT_AT(f, declarations, XrXirTreeFactsDeclaration, declared)->target = field;
        facts_mark(f, range, declared, XR_XIR_SOURCE_MARKER_PATTERN_FIELD_BINDING);
    }
}
/* A name in a later alternative of a pattern gives the same variable its value. */
static void facts_pattern_name(SourceFacts *f, uint32_t module, XrHirId node) {
    const XrHirDefId binding = facts_node(f, node)->data;
    const XrHirSpan *span = &f->view->spans[node - 1], *declared = &facts_def(f, binding)->range;
    const uint32_t length = facts_text_length(f, facts_def(f, binding)->name);
    if (!binding || (span->line == declared->line && span->column == declared->column)) return;
    f->named[node] = facts_refer(f, (FactName){.range = facts_name_at(module, span->line, span->column, length),
        .declaration = facts_declaration(f, binding), .access = XR_XIR_SOURCE_WRITE});
}

/* ---- Names in statements and declarations ---- */

static void facts_import_references(SourceFacts *f, uint32_t module, const XrHirImport *row) {
    const uint32_t count = row->member_count ? row->member_count : 1;
    for (uint32_t i = 0; row->first_definition && i < count && facts_ok(f); ++i) {
        const XrHirDefId definition = row->first_definition + i;
        const XrHirDefinition *local = facts_def(f, definition);
        const uint32_t declared = facts_declaration(f, definition);
        const XrHirMemberName *member = row->member_count ? facts_member(f, row->first_member + i) : NULL;
        XrXirSourceRange range = facts_name_at(module, local->range.line, local->range.column, facts_text_length(f, local->name));
        if (member) {
            range = facts_member_range(f, module, member);
            const uint32_t target = facts_declaration(f, facts_meaning(f, definition));
            if (!target || target == declared) facts_note_unresolved(f, range, facts_text(f, member->name));
            else (void)facts_refer(f, (FactName){.range = range, .declaration = target, .access = XR_XIR_SOURCE_IMPORT_SELECTOR});
        } else {
            FACT_AT(f, declarations, XrXirTreeFactsDeclaration, declared)->kind = XR_XIR_SOURCE_MODULE;
        }
        if (local->flags & XR_HIR_DEF_RENAMED) continue;
        facts_mark(f, range, declared, XR_XIR_SOURCE_MARKER_IMPORT_BINDING);
        if (!range.line) facts_mark(f, (XrXirSourceRange){module, (int)row->end_line, (int)row->end_column, (int)row->end_line,
            (int)row->end_column}, declared, XR_XIR_SOURCE_MARKER_IMPORT_IMPLICIT);
    }
}
static void facts_node_references(SourceFacts *f, uint32_t module, XrHirId node) {
    const XrHirNode *row = facts_node(f, node);
    const XrHirSpan *span = &f->view->spans[node - 1];
    switch ((XrHirNodeKind)row->kind) {
    case XR_HIR_NODE_REFERENCE: facts_name_reference(f, module, node); break;
    case XR_HIR_NODE_THIS: facts_this_reference(f, module, node); break;
    case XR_HIR_NODE_FIELD: facts_field_reference(f, module, node); break;
    case XR_HIR_NODE_SUPER: facts_super_reference(f, module, node); break;
    case XR_HIR_NODE_UNARY: case XR_HIR_NODE_BINARY: facts_operator_reference(f, module, node); break;
    case XR_HIR_NODE_AGGREGATE: case XR_HIR_NODE_VARIANT: case XR_HIR_NODE_VARIANT_SHAPE:
        facts_member_references(f, module, node);
        break;
    case XR_HIR_NODE_NAME: facts_pattern_name(f, module, node); break;
    case XR_HIR_NODE_IMPORT: facts_import_references(f, module, &f->view->imports[row->data - 1]); break;
    case XR_HIR_NODE_PARAMETER:
        facts_mark_mode(f, module, *span, facts_def(f, row->data)->mode, facts_declaration(f, row->data));
        break;
    case XR_HIR_NODE_FUNCTION: {
        const XrHirDefinition *receiver = facts_def(f, facts_signature(f, row->data)->receiver);
        facts_mark_mode(f, module, receiver->range, receiver->mode, facts_declaration(f, row->data));
        break;
    }
    case XR_HIR_NODE_MOVE: {
        const XrHirNode *value = facts_node(f, facts_written_child(f, node, 0));
        if (value->kind == XR_HIR_NODE_REFERENCE || value->kind == XR_HIR_NODE_THIS)
            facts_mark(f, facts_name_at(module, span->line, span->column, 4), facts_declaration(f, value->data),
                XR_XIR_SOURCE_MARKER_MOVE_VALUE);
        break;
    }
    default: break;
    }
}

/* ---- Names of types ---- */

/* The import that a module name in front of a type means, or zero. */
static XrHirDefId facts_import_named(const SourceFacts *f, uint32_t module, const char *name, size_t length) {
    for (XrHirDefId d = facts_def(f, f->view->modules[module].definition)->first; d; d = facts_def(f, d)->next) {
        const XrHirDefinition *row = facts_def(f, d);
        if (row->kind == XR_HIR_DEF_IMPORT && !(row->flags & XR_HIR_DEF_FORWARD) &&
            facts_text_length(f, row->name) == length && !memcmp(facts_text(f, row->name), name, length)) return d;
    }
    return 0;
}
/* NAMED is the TYPE_NAME of an expression, or zero for a type that stands by itself. */
static uint32_t facts_type_reference(SourceFacts *f, uint32_t module, XrHirSyntaxId syntax, XrHirId named) {
    const XrHirTypeSyntax *row = &f->view->types[syntax - 1];
    const char *text = facts_text(f, row->name), *dot = text ? strchr(text, '.') : NULL;
    const uint32_t length = facts_text_length(f, row->name) - (dot ? (uint32_t)(dot + 1 - text) : 0);
    if ((row->kind != XR_HIR_SYNTAX_NAMED && row->kind != XR_HIR_SYNTAX_MENTION) ||
        (!named && !row->range.end_line)) return 0;
    const XrXirSourceRange range = facts_name_at(module, row->range.line, row->range.column, length);
    if (!row->target) {
        facts_note_unresolved(f, range, dot ? dot + 1 : text);
        return 0;
    }
    XrHirDefId from = dot ? facts_import_named(f, module, text, (size_t)(dot - text)) : 0;
    if (dot && !from) from = facts_def(f, row->target)->parent; /* `JSON.Value` */
    if (from && row->line)
        (void)facts_refer(f, (FactName){.range = facts_name_at(module, row->line, row->column, (uint32_t)(dot - text)),
            .declaration = facts_declaration(f, from)});
    const XrHirDefId meaning = facts_meaning(f, row->target);
    FactName name = {.range = range, .declaration = facts_declaration(f, dot ? meaning : row->target),
        .target = facts_declaration(f, meaning), .access = XR_XIR_SOURCE_TYPE_USE};
    const XrHirId call = named ? facts_call_of(f, named) : 0;
    if (call && facts_node(f, call)->data) {
        const XrHirDefId callable = f->view->calls[facts_node(f, call)->data - 1].callable;
        if (callable) name.target = facts_declaration(f, callable);
        name.access = XR_XIR_SOURCE_CALL;
    }
    return facts_refer(f, name);
}

/* Names that were sought by their spelling alone. Types have their own rows,
 * and a member waits for the type of its owner. */
static void facts_unknown_names(SourceFacts *f) {
    for (uint32_t i = 0; i < f->view->unresolved_count && facts_ok(f); ++i) {
        const XrHirUnresolved *row = &f->view->unresolved[i];
        if (row->syntax || !facts_has_text(f, row->module) ||
            (row->reason != XR_HIR_POISON_UNKNOWN_NAME && row->reason != XR_HIR_POISON_UNKNOWN_EXPORT)) continue;
        facts_note_unresolved(f, facts_name_at(row->module, row->line, row->column, facts_text_length(f, row->name)),
            facts_text(f, row->name));
    }
}
static void facts_references(SourceFacts *f) {
    facts_unknown_names(f);
    for (uint32_t m = 0; m < f->view->module_count && facts_ok(f); ++m) {
        const XrHirModule *module = &f->view->modules[m];
        if (!facts_has_text(f, m)) continue;
        for (XrHirId n = module->first_node; n < module->first_node + module->node_count && facts_ok(f); ++n) {
            if (facts_node(f, n)->kind == XR_HIR_NODE_TYPE_NAME && facts_node(f, n)->data) {
                f->expressed[facts_node(f, n)->data] = true;
                f->named[n] = facts_type_reference(f, m, facts_node(f, n)->data, n);
            } else {
                facts_node_references(f, m, n);
            }
        }
        for (XrHirSyntaxId t = module->first_type; t < module->first_type + module->type_count && facts_ok(f); ++t)
            if (!f->expressed[t]) (void)facts_type_reference(f, m, t, 0);
    }
}
