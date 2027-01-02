/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_types.inc.c - Written types with their names resolved
 *
 * KEY CONCEPT:
 *   A written type is kept as written. Aliases are not expanded and nothing
 *   is inferred, so a later pass and an editor see the same spelling.
 */
static XrHirSyntaxId type_syntax(HirBuilder *b, const XrTypeRef *type);

static XrHirTypeSyntax *type_at(HirBuilder *b, XrHirSyntaxId type) {
    XR_DCHECK(type && type <= row_count(b, XR_HIR_TABLE_TYPES), "a written type has a row");
    return (XrHirTypeSyntax *)b->tree->tables[XR_HIR_TABLE_TYPES].rows + type - 1;
}

static XrHirSyntaxId open_type(HirBuilder *b, XrHirSyntaxKind kind) {
    XrHirTypeSyntax *row = xr_hir_tree_append(b->tree, XR_HIR_TABLE_TYPES, 1);
    if (!row)
        return 0;
    row->kind = kind;
    return row_count(b, XR_HIR_TABLE_TYPES);
}

static XrHirSyntaxId close_type(HirBuilder *b, XrHirSyntaxId type, uint32_t mark) {
    uint32_t count = b->pending_count - mark, first = row_count(b, XR_HIR_TABLE_LINKS);
    uint32_t *links = count ? xr_hir_tree_append(b->tree, XR_HIR_TABLE_LINKS, count) : NULL;
    if (links && type) {
        memcpy(links, b->pending + mark, count * sizeof(*links));
        type_at(b, type)->first = first;
        type_at(b, type)->count = count;
    }
    b->pending_count = mark;
    return type;
}

static XrHirSyntaxId type_list(HirBuilder *b, XrTypeRef *const *types, int count) {
    if (count <= 0 || !types)
        return 0;
    XrHirSyntaxId list = open_type(b, XR_HIR_SYNTAX_LIST);
    uint32_t mark = children_begin(b);
    for (int i = 0; i < count && healthy(b); ++i)
        add_child(b, type_syntax(b, types[i]));
    return close_type(b, list, mark);
}

/* `T`, `module.T`, `JSON.Value` or `Regex.Match`. The last name decides what
 * the type is. */
static XrHirDefId find_type(HirBuilder *b, const char *name) {
    const char *dot = name ? strchr(name, '.') : NULL;
    if (!dot)
        return find_name(b, text_of(b, name), true);
    XrHirDefId owner = subject_of(b, find_name(b, xr_hir_tree_intern(b->tree, name, (size_t)(dot - name)), false));
    uint32_t kind = def_at(b, owner)->kind;
    if (kind == XR_HIR_DEF_BUILTIN_NAMESPACE)
        return find_in_space(b, owner, text_of(b, dot + 1));
    if (is_ambient_class(b, owner)) {
        if (is_wanted(b, text_of(b, dot + 1)) && def_at(b, owner)->name == text_of(b, "Regex"))
            offer_one(b, text_of(b, "Match"), find_type(b, "Regex.Match"), true, XR_HIR_OFFER_MEMBER);
        return xr_hir_tree_library(b->tree, b->module, owner, text_of(b, dot + 1), true);
    }
    return kind == XR_HIR_DEF_MODULE ? find_export(b, owner, text_of(b, dot + 1), true) : 0;
}

/* A name that the parser keeps in two parts, spelled `module.name`. */
static void set_type_name(HirBuilder *b, XrHirSyntaxId type, const char *module, const char *name) {
    XrHirTextId qualifier = text_of(b, module), text = module ? 0 : text_of(b, name);
    size_t prefix = module ? strlen(module) : 0, length = prefix + 1 + strlen(name);
    char *bytes = NULL;
    uint32_t capacity = 0;
    if (module && length < UINT32_MAX &&
        xr_hir_tree_reserve(b->tree, (void **)&bytes, &capacity, (uint32_t)length + 1, 1)) {
        memcpy(bytes, module, prefix);
        bytes[prefix] = '.';
        memcpy(bytes + prefix + 1, name, length - prefix - 1);
        text = xr_hir_tree_intern(b->tree, bytes, length);
        xr_compile_resources_free(bytes);
    }
    if (!healthy(b))
        return;
    type_at(b, type)->name = text;
    type_at(b, type)->qualifier = qualifier;
}

/* NAME has its own place, and so has the MODULE that can be written before it. */
static void spell_type(HirBuilder *b, XrHirTextId module, XrHirSpan before, XrHirTextId name, XrHirSpan at, bool type) {
    const XrHirDefId owner = module ? subject_of(b, find_name(b, module, false)) : 0;
    if (module && !owner)
        spell(b, 0, module, false, before);
    else
        spell(b, owner, name, type, at);
}

/* The name starts at BEFORE, and its last part is AT. */
static void name_type(HirBuilder *b, XrHirSyntaxId type, const char *name, XrHirSpan before, XrHirSpan at) {
    XrHirDefId target = find_type(b, name);
    XrHirTextId text = text_of(b, name);
    if (!healthy(b) || !type)
        return;
    type_at(b, type)->name = text;
    type_at(b, type)->target = target;
    if (!target) {
        const char *dot = strchr(name, '.');
        unresolved(b, 0, type, XR_HIR_POISON_UNKNOWN_NAME, text, at);
        spell_type(b, dot ? xr_hir_tree_intern(b->tree, name, (size_t)(dot - name)) : 0, before,
            text_of(b, dot ? dot + 1 : name), at, true);
    }
}

static void function_type(HirBuilder *b, XrHirSyntaxId type, const XrTypeRef *syntax) {
    uint32_t parameters = syntax->nchildren > 0 ? (uint32_t)syntax->nchildren - 1 : 0;
    uint32_t first = row_count(b, XR_HIR_TABLE_ARGUMENTS);
    for (uint32_t i = 0; i < parameters && healthy(b); ++i) {
        XrHirTextId label = syntax->function_param_names ? text_of(b, syntax->function_param_names[i]) : 0;
        XrHirArgument *row = xr_hir_tree_append(b->tree, XR_HIR_TABLE_ARGUMENTS, 1);
        if (row)
            *row = (XrHirArgument){.access = syntax->function_param_modes ?
                (uint32_t)syntax->function_param_modes[i] : XR_PARAM_READ, .label = label};
    }
    if (!healthy(b) || !type)
        return;
    XrHirTypeSyntax *row = type_at(b, type);
    row->first_parameter = first;
    row->detail = syntax->callable_thread;
    row->flags |= (syntax->may_suspend ? XR_HIR_SYNTAX_SUSPENDS : 0u) |
        (syntax->through_alias ? XR_HIR_SYNTAX_ALIASED : 0u) |
        (syntax->function_rest ? XR_HIR_SYNTAX_REST_LAST : 0u) |
        (syntax->borrow_origin_syntax || syntax->borrow_origin_count ? XR_HIR_SYNTAX_LENDS : 0u);
}

static XrHirSyntaxKind type_kind(const XrTypeRef *type) {
    switch ((XrTypeRefKind)type->kind) {
    case XR_TREF_SCALAR: return XR_HIR_SYNTAX_SCALAR;
    case XR_TREF_STRING: return XR_HIR_SYNTAX_STRING;
    case XR_TREF_BOOL: return XR_HIR_SYNTAX_BOOL;
    case XR_TREF_RUNE: return XR_HIR_SYNTAX_RUNE;
    case XR_TREF_UNIT: return XR_HIR_SYNTAX_UNIT;
    case XR_TREF_NULL: return XR_HIR_SYNTAX_NULL;
    case XR_TREF_NAMED: case XR_TREF_GENERIC: case XR_TREF_TYPE_PARAM: return XR_HIR_SYNTAX_NAMED;
    case XR_TREF_OPTIONAL: return XR_HIR_SYNTAX_OPTIONAL;
    case XR_TREF_UNION: return XR_HIR_SYNTAX_UNION;
    case XR_TREF_FUNCTION: return XR_HIR_SYNTAX_FUNCTION;
    case XR_TREF_TUPLE: return XR_HIR_SYNTAX_TUPLE;
    case XR_TREF_FIXED_ARRAY: return XR_HIR_SYNTAX_FIXED_ARRAY;
    case XR_TREF_ERROR: break;
    }
    return XR_HIR_SYNTAX_POISON;
}

static XrHirSpan type_name_span(const XrTypeRef *type) {
    const XrTypeNameSpan *at = &type->name_span;
    return (XrHirSpan){(uint32_t)at->line, (uint32_t)at->column, (uint32_t)at->line, (uint32_t)(at->column + at->length)};
}

/* An alias and its arguments give way to what they stand for. This keeps the
 * names that the source has there. */
static void mention_types(HirBuilder *b, const XrTypeRef *type) {
    if (!type || !healthy(b))
        return;
    if (++b->depth > HIR_DEPTH_LIMIT)
        fail(b, XR_COMPILE_RESOURCE_OVERFLOW);
    if (type->written)
        type = type->written;
    if (type->name && type->name_span.line) {
        XrHirDefId target = find_type(b, type->name);
        XrHirTextId name = text_of(b, type->name);
        XrHirSyntaxId id = open_type(b, XR_HIR_SYNTAX_MENTION);
        if (healthy(b) && id) {
            XrHirTypeSyntax *row = type_at(b, id);
            row->target = target;
            row->name = name;
            row->range = type_name_span(type);
            row->line = (uint32_t)type->name_span.line;
            row->column = (uint32_t)type->name_span.column;
        }
    }
    for (int i = 0; i < type->nchildren; ++i)
        mention_types(b, type->children ? type->children[i] : NULL);
    mention_types(b, type->throws_clause.type);
    --b->depth;
}

static XrHirSyntaxId type_syntax(HirBuilder *b, const XrTypeRef *type) {
    if (!type || !healthy(b))
        return 0;
    if (++b->depth > HIR_DEPTH_LIMIT)
        fail(b, XR_COMPILE_RESOURCE_OVERFLOW);
    XrHirSyntaxId id = open_type(b, type_kind(type));
    if (id) {
        XrHirTypeSyntax *row = type_at(b, id);
        row->detail = type->kind == XR_TREF_FIXED_ARRAY ? (uint32_t)type->fixed_length : type->scalar_rep;
        row->line = type->line > 0 ? (uint32_t)type->line : 0;
        row->column = type->column > 0 ? (uint32_t)type->column : 0;
        /* `(escaping fn())?` is the one place where the word stands inside a type. */
        row->flags = type->parameter_escaping || (type->kind == XR_TREF_OPTIONAL && type->nchildren > 0 &&
            type->children[0] && type->children[0]->parameter_escaping) ? XR_HIR_SYNTAX_ESCAPING : 0;
        row->throws_line = type->throws_clause.line > 0 ? (uint32_t)type->throws_clause.line : 0;
        row->throws_column = type->throws_clause.column > 0 ? (uint32_t)type->throws_clause.column : 0;
        row->range = type->name_span.line ? type_name_span(type) :
            (XrHirSpan){(uint32_t)type->line, (uint32_t)type->column, 0, 0};
        XrHirSpan before = {row->line, row->column, 0, 0}, at = row->range;
        if (type->kind == XR_TREF_NAMED || type->kind == XR_TREF_GENERIC || type->kind == XR_TREF_TYPE_PARAM)
            name_type(b, id, type->name, before, at);
        if (type->kind == XR_TREF_FUNCTION)
            function_type(b, id, type);
    }
    uint32_t mark = children_begin(b);
    for (int i = 0; i < type->nchildren && healthy(b); ++i)
        add_child(b, type_syntax(b, type->children ? type->children[i] : NULL));
    if (type->kind == XR_TREF_FUNCTION)
        add_child(b, type_syntax(b, type->throws_clause.type));
    close_type(b, id, mark);
    XrHirId length = build(b, type->fixed_length_expr);
    if (healthy(b) && id)
        type_at(b, id)->length = length;
    if (type->written && b->input->describe)
        mention_types(b, type->written);
    --b->depth;
    return id;
}
