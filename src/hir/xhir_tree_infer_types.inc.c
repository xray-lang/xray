/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_types.inc.c - Types the source states
 *
 * KEY CONCEPT:
 *   A type parameter is known by its position among all the parameters its
 *   declaration sees, the outermost owner first. A written type that cannot be
 *   formed, a missing argument or an unknown name, is not known.
 */

/* ---- Type parameters ---- */

static uint32_t own_parameters(HirTyper *t, XrHirDefId owner) {
    return signature_of(t, owner)->type_parameter_count;
}

/* How many parameters of its owners a declaration sees. */
static uint32_t outer_parameters(HirTyper *t, XrHirDefId definition) {
    uint32_t count = 0;
    for (XrHirDefId at = def_at(t, definition)->parent; at; at = def_at(t, at)->parent)
        count += own_parameters(t, at);
    return count;
}

static XrHirTypeId parameter_type(HirTyper *t, XrHirDefId parameter) {
    if (def_at(t, parameter)->kind != XR_HIR_DEF_TYPE_PARAMETER)
        return 0;
    XrHirDefId owner = def_at(t, parameter)->parent;
    uint32_t at = outer_parameters(t, owner) + parameter - signature_of(t, owner)->first_type_parameter;
    return at < XR_XIR_TYPE_PARAMETER_LIMIT - XR_XIR_TYPE_PARAMETER_BASE ?
        scalar((XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + at)) : 0;
}

/* Everything outside `definition` stands for itself; its own are not known. */
static HirBinder binder_for(HirTyper *t, XrHirDefId definition) {
    HirBinder binder = {{0}, 0};
    uint32_t outer = outer_parameters(t, definition), own = own_parameters(t, definition);
    for (uint32_t i = 0; i < outer + own && i < HIR_BINDER_LIMIT; ++i)
        binder.with[binder.count++] = i < outer ? scalar((XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + i)) : 0;
    return binder;
}

static XrHirTypeId substitute_with(HirTyper *t, XrHirTypeId type, const HirBinder *binder) {
    return xr_hir_pool_substitute(t->tree, type, binder->with, binder->count);
}

/* Several errors side by side are one error where a parameter stands for an
 * error, and a value of one of several types everywhere else. */
static XrHirTypeId as_error(HirTyper *t, XrHirTypeId type) {
    const XrXirTypeNode *node = xr_hir_pool_node(t->tree, type);
    XrXirType members[HIR_BINDER_LIMIT] = {0};
    if (!node || node->kind != XR_XIR_TYPE_DATA_UNION || node->parameter_count > HIR_BINDER_LIMIT)
        return type;
    uint32_t count = node->parameter_count;
    for (uint32_t i = 0; i < count; ++i)
        members[i] = node->parameters[i].type;
    return xr_hir_pool_union(t->tree, XR_XIR_TYPE_UNION, members, count);
}

static XrHirTypeId argument_of(HirTyper *t, XrHirDefId owner, uint32_t parameter, XrHirTypeId type) {
    if (!xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_DATA_UNION))
        return type;
    XrHirSyntaxId bounds = def_at(t, signature_of(t, owner)->first_type_parameter + parameter)->type;
    for (uint32_t i = 0; bounds && i < syntax_at(t, bounds)->count; ++i)
        if (names(t, syntax_at(t, HIR_ROWS(LINKS, uint32_t)[syntax_at(t, bounds)->first + i])->name, "Error"))
            return as_error(t, type);
    return type;
}

/* ---- Nominal types ---- */

static XrHirTypeId nominal_type(HirTyper *t, XrHirDefId definition, const XrHirTypeId *arguments, uint32_t count) {
    uint32_t kind = def_at(t, definition)->kind;
    if ((kind != XR_HIR_DEF_CLASS && kind != XR_HIR_DEF_STRUCT && kind != XR_HIR_DEF_ENUM) ||
        count != own_parameters(t, definition) || count > HIR_BINDER_LIMIT)
        return 0;
    XrXirType types[HIR_BINDER_LIMIT] = {0};
    HirBinder binder = {.count = count};
    for (uint32_t i = 0; i < count; ++i) {
        binder.with[i] = argument_of(t, definition, i, arguments[i]);
        if (!binder.with[i])
            return 0;
        types[i] = xr_hir_type_of(binder.with[i]);
    }
    if (count)
        binds_coded(t, definition, &binder);
    return xr_hir_pool_nominal(t->tree, definition, kind == XR_HIR_DEF_CLASS ? XR_XIR_NOMINAL_CLASS :
        kind == XR_HIR_DEF_STRUCT ? XR_XIR_NOMINAL_STRUCT : XR_XIR_NOMINAL_ENUM, types, count);
}

/* A declaration as its own members see it. */
static XrHirTypeId self_type(HirTyper *t, XrHirDefId definition) {
    XrHirTypeId arguments[HIR_BINDER_LIMIT];
    uint32_t outer = outer_parameters(t, definition), count = own_parameters(t, definition);
    for (uint32_t i = 0; i < count && i < HIR_BINDER_LIMIT; ++i)
        arguments[i] = scalar((XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + outer + i));
    return nominal_type(t, definition, arguments, count);
}

static bool is_nominal_kind(uint32_t kind) {
    return kind == XR_HIR_DEF_CLASS || kind == XR_HIR_DEF_STRUCT || kind == XR_HIR_DEF_ENUM;
}

/* A type that a library module declares for every program. */
static XrHirTypeId prelude_type(HirTyper *t, const char *name, const XrHirTypeId *arguments, uint32_t count) {
    XrHirDefId found = library_definition(t, name);
    return found ? nominal_type(t, found, arguments, count) : 0;
}

/* Whether a value has the type that the language and a library name `Range`.
 * No value has it while nothing has brought the library in. */
static bool is_range(HirTyper *t, XrHirTypeId type) {
    XrHirDefId named = xr_hir_tree_name_find(t->tree, 0, xr_hir_tree_intern(t->tree, "Range", 5));
    XrHirDefId declared = subject_of(t, named);
    return declared && declared != named && xr_hir_pool_definition(t->tree, type) == declared;
}

/* What a range of this type counts through, or zero when it is no range. */
static XrHirTypeId range_element(HirTyper *t, XrHirTypeId type) {
    const XrXirTypeNode *node = type != HIR_FREE && is_range(t, type) ? xr_hir_pool_node(t->tree, type) : NULL;
    return node && node->nominal.argument_count == 1 ? xr_hir_type_id(node->nominal.arguments[0]) : 0;
}

static XrHirTypeId json_object(HirTyper *t) {
    return xr_hir_pool_pair(t->tree, XR_XIR_TYPE_MAP, scalar(XR_XIR_STRING), scalar(XR_XIR_JSON_VALUE));
}

static XrHirTypeId json_path(HirTyper *t) {
    const XrXirType steps[] = {XR_XIR_STRING, XR_XIR_I64};
    return xr_hir_pool_of(t->tree, XR_XIR_TYPE_ARRAY, xr_hir_pool_union(t->tree, XR_XIR_TYPE_DATA_UNION, steps, 2));
}

/* ---- Built-in types ---- */

static XrHirTypeId written_scalar(uint32_t detail) {
    switch (detail) {
    case XR_NATIVE_I8: return scalar(XR_XIR_I8);
    case XR_NATIVE_I16: return scalar(XR_XIR_I16);
    case XR_NATIVE_I32: return scalar(XR_XIR_I32);
    case XR_NATIVE_I64: return scalar(XR_XIR_I64);
    case XR_NATIVE_U8: return scalar(XR_XIR_U8);
    case XR_NATIVE_U16: return scalar(XR_XIR_U16);
    case XR_NATIVE_U32: return scalar(XR_XIR_U32);
    case XR_NATIVE_U64: return scalar(XR_XIR_U64);
    case XR_NATIVE_F32: return scalar(XR_XIR_F32);
    case XR_NATIVE_F64: return scalar(XR_XIR_F64);
    default: return 0;
    }
}

static const struct { const char *name; XrXirTypeKind kind; uint32_t least, most, flags; } generic_types[] = {
    {"Array", XR_XIR_TYPE_ARRAY, 1, 1, 0}, {"Atomic", XR_XIR_TYPE_ATOMIC, 1, 1, 0},
    {"Set", XR_XIR_TYPE_SET, 1, 1, 0}, {"Slice", XR_XIR_TYPE_SLICE, 1, 1, 0},
    {"MutSlice", XR_XIR_TYPE_MUT_SLICE, 1, 1, 0}, {"Ptr", XR_XIR_TYPE_PTR, 1, 1, 0},
    {"MutPtr", XR_XIR_TYPE_MUT_PTR, 1, 1, 0}, {"Sender", XR_XIR_TYPE_SENDER, 1, 1, 0},
    {"Receiver", XR_XIR_TYPE_RECEIVER, 1, 1, 0}, {"Map", XR_XIR_TYPE_MAP, 2, 2, 0},
    {"Task", XR_XIR_TYPE_TASK, 1, 2, 0}, {"Iterator", XR_XIR_TYPE_ITERATOR, 1, 2, 0},
    {"Thread", XR_XIR_TYPE_TASK, 1, 1, XR_XIR_TASK_THREAD},
};

static XrHirTypeId pair_type(HirTyper *t, XrHirTypeId first, XrHirTypeId second) {
    if (!first || !second)
        return 0;
    XrXirCallableParameter fields[] = {{.type = xr_hir_type_of(first)}, {.type = xr_hir_type_of(second)}};
    return xr_hir_pool_add(t->tree, (XrXirTypeNode){.kind = XR_XIR_TYPE_TUPLE, .parameters = fields,
        .parameter_count = 2});
}

/* A type whose body the host owns. Only the library that uses it names it. */
static XrHirTypeId storage_type(HirTyper *t, XrHirDefId native) {
    uint32_t count = 0;
    const XrInternalStorageType *rows = xr_internal_storage_table(&count);
    for (uint32_t i = 0; i < count; ++i)
        if (names(t, def_at(t, native)->name, rows[i].name))
            return rows[i].carrier == XR_INTERNAL_STORAGE_BUFFER ? scalar(XR_XIR_BUFFER_STORAGE) :
                xr_hir_pool_nominal(t->tree, native, XR_XIR_NOMINAL_CLASS, NULL, 0);
    return 0;
}

static XrHirTypeId number_type(HirTyper *t, XrHirTextId name) {
    static const struct { const char *name; uint8_t type; } numbers[] = {
        {"i64", XR_XIR_I64}, {"i8", XR_XIR_I8}, {"i16", XR_XIR_I16}, {"i32", XR_XIR_I32}, {"u8", XR_XIR_U8},
        {"u16", XR_XIR_U16}, {"u32", XR_XIR_U32}, {"u64", XR_XIR_U64}, {"f32", XR_XIR_F32}, {"f64", XR_XIR_F64},
    };
    for (size_t i = 0; i < sizeof(numbers) / sizeof(*numbers); ++i)
        if (names(t, name, numbers[i].name))
            return scalar((XrXirType)numbers[i].type);
    return 0;
}

static XrHirTypeId builtin_type(HirTyper *t, const XrHirDefinition *definition, const XrHirTypeId *arguments,
    uint32_t count) {
    XrHirTextId name = definition->name;
    if (!count) {
        if (definition->parent)
            return names(t, name, "Value") ? scalar(XR_XIR_JSON_VALUE) : names(t, name, "Object") ? json_object(t) :
                names(t, name, "Path") ? json_path(t) : 0;
        return names(t, name, "Error") ? scalar(XR_XIR_ERROR) : names(t, name, "bool") ? scalar(XR_XIR_BOOL) :
            names(t, name, "string") ? scalar(XR_XIR_STRING) : names(t, name, "rune") ? scalar(XR_XIR_RUNE) :
            names(t, name, "Never") ? scalar(XR_XIR_NEVER) : number_type(t, name);
    }
    if (names(t, name, "CFn")) {
        const XrXirTypeNode *node = xr_hir_pool_node(t->tree, arguments[0]);
        if (count != 1 || !node || node->kind != XR_XIR_TYPE_CALLABLE)
            return 0;
        XrXirTypeNode foreign = *node;
        foreign.flags = (foreign.flags & ~(uint32_t)XR_XIR_CALLABLE_WAIT) | XR_XIR_CALLABLE_C_ABI | XR_XIR_CALLABLE_NO_SUSPEND;
        return xr_hir_pool_add(t->tree, foreign);
    }
    /* No value is a channel: making one gives both of its ends. */
    if (count == 1 && names(t, name, "Channel")) {
        XrHirTypeId sender = xr_hir_pool_of(t->tree, XR_XIR_TYPE_SENDER, arguments[0]);
        XrHirTypeId receiver = xr_hir_pool_of(t->tree, XR_XIR_TYPE_RECEIVER, arguments[0]);
        return pair_type(t, sender, receiver);
    }
    for (size_t i = 0; i < sizeof(generic_types) / sizeof(*generic_types); ++i) {
        if (count < generic_types[i].least || count > generic_types[i].most || !names(t, name, generic_types[i].name))
            continue;
        uint32_t kind = generic_types[i].kind;
        XrHirTypeId second = kind == XR_XIR_TYPE_TASK || kind == XR_XIR_TYPE_ITERATOR ?
            scalar(XR_XIR_NEVER) : scalar(XR_XIR_UNIT);
        if (count == 2)
            second = kind == XR_XIR_TYPE_MAP ? arguments[1] : as_error(t, arguments[1]);
        return arguments[0] && second ? xr_hir_pool_add(t->tree, (XrXirTypeNode){.kind = generic_types[i].kind,
            .element = xr_hir_type_of(arguments[0]), .result = xr_hir_type_of(second),
            .flags = generic_types[i].flags}) : 0;
    }
    return 0;
}

/* ---- Written types ---- */

/* `null` as an argument is the empty type: Task<null> gives no value. */
static XrHirTypeId type_argument(HirTyper *t, XrHirSyntaxId syntax) {
    return syntax && syntax_at(t, syntax)->kind == XR_HIR_SYNTAX_NULL ? scalar(XR_XIR_UNIT) : written_type(t, syntax);
}

static uint32_t type_arguments(HirTyper *t, XrHirSyntaxId list, XrHirTypeId *types) {
    if (!list)
        return 0;
    uint32_t count = syntax_at(t, list)->count;
    for (uint32_t i = 0; i < count && i < HIR_BINDER_LIMIT; ++i)
        types[i] = type_argument(t, HIR_ROWS(LINKS, uint32_t)[syntax_at(t, list)->first + i]);
    return count <= HIR_BINDER_LIMIT ? count : 0;
}

/* The type a name with these arguments stands for. */
static XrHirTypeId applied_type(HirTyper *t, XrHirDefId target, const XrHirTypeId *arguments, uint32_t count) {
    /* An alias of a plain name has a target, but it may add arguments. */
    while (def_at(t, target)->kind != XR_HIR_DEF_ALIAS && def_at(t, target)->target)
        target = def_at(t, target)->target;
    const XrHirDefinition *row = def_at(t, target);
    if (row->kind == XR_HIR_DEF_TYPE_PARAMETER)
        return count ? 0 : parameter_type(t, target);
    if (is_nominal_kind(row->kind))
        return nominal_type(t, target, arguments, count);
    if (row->kind == XR_HIR_DEF_BUILTIN_TYPE)
        return builtin_type(t, row, arguments, count);
    if (row->kind == XR_HIR_DEF_NATIVE)
        return count ? 0 : storage_type(t, target);
    if (row->kind != XR_HIR_DEF_ALIAS || !row->type || own_parameters(t, target) != count)
        return 0;
    HirBinder binder = binder_for(t, target);
    for (uint32_t i = 0; i < count && binder.count >= count; ++i)
        binder.with[binder.count - count + i] = arguments[i];
    XrHirTypeId type = written_type(t, row->type);
    return count ? substitute_with(t, type, &binder) : type;
}

/* The errors a clause lets out. Without a clause there is none. */
static XrHirTypeId error_type(HirTyper *t, XrHirSyntaxId syntax) {
    if (!syntax)
        return scalar(XR_XIR_NEVER);
    if (syntax_at(t, syntax)->kind != XR_HIR_SYNTAX_UNION)
        return written_type(t, syntax);
    XrXirType members[HIR_BINDER_LIMIT] = {0};
    uint32_t count = syntax_at(t, syntax)->count;
    for (uint32_t i = 0; i < count && i < HIR_BINDER_LIMIT; ++i) {
        XrHirTypeId member = written_type(t, HIR_ROWS(LINKS, uint32_t)[syntax_at(t, syntax)->first + i]);
        if (!member)
            return 0;
        members[i] = xr_hir_type_of(member);
    }
    return count <= HIR_BINDER_LIMIT ? xr_hir_pool_union(t->tree, XR_XIR_TYPE_UNION, members, count) : 0;
}

/* One parameter of a function type. A place parameter holds a cell. */
static bool callable_parameter(HirTyper *t, XrHirTypeId type, uint32_t mode, bool escaping,
    XrXirCallableParameter *output) {
    if (mode == XR_PARAM_REF)
        type = xr_hir_pool_of(t->tree, XR_XIR_TYPE_CELL, type);
    if (!type)
        return false;
    *output = (XrXirCallableParameter){.type = xr_hir_type_of(type), .mode = mode, .escaping = escaping};
    return true;
}

static XrHirTypeId written_function(HirTyper *t, XrHirSyntaxId syntax) {
    XrHirTypeSyntax row = *syntax_at(t, syntax);
    uint32_t count = row.count >= 2 ? row.count - 2 : 0; /* parameters, result, error */
    XrXirCallableParameter parameters[HIR_BINDER_LIMIT];
    if (row.count < 2 || count > HIR_BINDER_LIMIT)
        return 0;
    for (uint32_t i = 0; i < count; ++i) {
        XrHirSyntaxId parameter = HIR_ROWS(LINKS, uint32_t)[row.first + i];
        XrHirTypeId type = parameter ? written_type(t, parameter) : 0;
        if (row.flags & XR_HIR_SYNTAX_REST_LAST && i + 1 == count)
            type = xr_hir_pool_of(t->tree, XR_XIR_TYPE_ARRAY, type);
        if (!type || !callable_parameter(t, type, HIR_ROWS(ARGUMENTS, XrHirArgument)[row.first_parameter + i].access,
                syntax_at(t, parameter)->flags & XR_HIR_SYNTAX_ESCAPING, &parameters[i]))
            return 0;
    }
    XrHirSyntaxId result_syntax = HIR_ROWS(LINKS, uint32_t)[row.first + count];
    XrHirTypeId result = result_syntax ? written_type(t, result_syntax) : scalar(XR_XIR_UNIT);
    XrHirTypeId error = error_type(t, HIR_ROWS(LINKS, uint32_t)[row.first + count + 1]);
    if (!result || !error)
        return 0;
    static const uint32_t threads[] = {
        [XR_CALLABLE_THREAD_MAIN] = XR_XIR_CALLABLE_MAIN,
        [XR_CALLABLE_THREAD_SENDABLE] = XR_XIR_CALLABLE_SENDABLE,
        [XR_CALLABLE_THREAD_PINNED] = XR_XIR_CALLABLE_PINNED,
    };
    uint32_t flags = (row.detail < sizeof(threads) / sizeof(*threads) ? threads[row.detail] : 0) |
        (row.flags & XR_HIR_SYNTAX_SUSPENDS ? XR_XIR_CALLABLE_SUSPENDS : XR_XIR_CALLABLE_NO_SUSPEND) |
        (row.flags & XR_HIR_SYNTAX_REST_LAST ? XR_XIR_CALLABLE_REST : 0u);
    return xr_hir_pool_add(t->tree, (XrXirTypeNode){.kind = XR_XIR_TYPE_CALLABLE, .element = xr_hir_type_of(error),
        .result = xr_hir_type_of(result), .parameters = parameters, .parameter_count = count, .flags = flags});
}

/* Members side by side: a union, with null as the optional of the rest, or
 * the fields of a tuple. */
static XrHirTypeId written_members(HirTyper *t, XrHirSyntaxId syntax) {
    XrHirTypeSyntax row = *syntax_at(t, syntax);
    if (row.kind == XR_HIR_SYNTAX_TUPLE && row.count > HIR_BINDER_LIMIT) {
        XrXirCallableParameter *fields = NULL;
        fail(t, xr_compile_resources_calloc(t->tree->resources, row.count, sizeof(*fields), (void **)&fields));
        if (!fields) return 0;
        XrHirTypeId result = 0;
        uint32_t i = 0;
        for (; i < row.count && healthy(t); ++i) {
            const XrHirSyntaxId member = HIR_ROWS(LINKS, uint32_t)[row.first + i];
            const XrHirTypeId type = member ? written_type(t, member) : 0;
            if (!type) break;
            fields[i].type = xr_hir_type_of(type);
        }
        if (i == row.count)
            result = xr_hir_pool_add(t->tree, (XrXirTypeNode){.kind = XR_XIR_TYPE_TUPLE,
                .parameters = fields, .parameter_count = row.count});
        xr_compile_resources_free(fields);
        return result;
    }
    XrXirType members[HIR_BINDER_LIMIT] = {0};
    uint32_t count = 0;
    bool nullable = false;
    if (row.count > HIR_BINDER_LIMIT)
        return 0;
    for (uint32_t i = 0; i < row.count; ++i) {
        XrHirSyntaxId member = HIR_ROWS(LINKS, uint32_t)[row.first + i];
        if (row.kind == XR_HIR_SYNTAX_UNION && member && syntax_at(t, member)->kind == XR_HIR_SYNTAX_NULL) {
            nullable = true;
            continue;
        }
        XrHirTypeId type = written_type(t, member);
        if (!type)
            return 0;
        members[count++] = xr_hir_type_of(type);
    }
    if (row.kind == XR_HIR_SYNTAX_TUPLE) {
        XrXirCallableParameter fields[HIR_BINDER_LIMIT] = {{0}};
        for (uint32_t i = 0; i < count; ++i)
            fields[i].type = members[i];
        return count ? xr_hir_pool_add(t->tree, (XrXirTypeNode){.kind = XR_XIR_TYPE_TUPLE, .parameters = fields,
            .parameter_count = count}) : scalar(XR_XIR_UNIT);
    }
    XrHirTypeId type = count == 1 ? xr_hir_type_id(members[0]) :
        xr_hir_pool_union(t->tree, XR_XIR_TYPE_DATA_UNION, members, count);
    return nullable && !xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_NULLABLE) ?
        xr_hir_pool_optional(t->tree, type) : type;
}

static XrHirTypeId fixed_type(HirTyper *t, XrHirTypeId element, int64_t count) {
    return element && count > 0 && count <= UINT16_MAX ? xr_hir_pool_add(t->tree, (XrXirTypeNode){
        .kind = XR_XIR_TYPE_FIXED_ARRAY, .element = xr_hir_type_of(element), .parameter_count = (uint32_t)count}) : 0;
}

static XrHirTypeId written_fixed(HirTyper *t, const XrHirTypeSyntax *row) {
    HirInteger length = {0};
    XrHirTypeId element = row->count ? written_type(t, HIR_ROWS(LINKS, uint32_t)[row->first]) : 0;
    return element && fixed_integer(t, row->length, 0, 0, &length) ? fixed_type(t, element, length.value) : 0;
}

static XrHirTypeId read_written(HirTyper *t, XrHirSyntaxId syntax) {
    const XrHirTypeSyntax row = *syntax_at(t, syntax);
    switch ((XrHirSyntaxKind)row.kind) {
    case XR_HIR_SYNTAX_SCALAR: return written_scalar(row.detail);
    case XR_HIR_SYNTAX_STRING: return scalar(XR_XIR_STRING);
    case XR_HIR_SYNTAX_BOOL: return scalar(XR_XIR_BOOL);
    case XR_HIR_SYNTAX_RUNE: return scalar(XR_XIR_RUNE);
    case XR_HIR_SYNTAX_UNIT: return scalar(XR_XIR_UNIT);
    case XR_HIR_SYNTAX_KNOWN: return row.detail;
    case XR_HIR_SYNTAX_OPTIONAL:
        return xr_hir_pool_optional(t->tree, row.count ? written_type(t, HIR_ROWS(LINKS, uint32_t)[row.first]) : 0);
    case XR_HIR_SYNTAX_UNION: case XR_HIR_SYNTAX_TUPLE: return written_members(t, syntax);
    case XR_HIR_SYNTAX_FUNCTION: return written_function(t, syntax);
    case XR_HIR_SYNTAX_FIXED_ARRAY: return written_fixed(t, &row);
    case XR_HIR_SYNTAX_NAMED: {
        XrHirTypeId arguments[HIR_BINDER_LIMIT];
        uint32_t count = type_arguments(t, syntax, arguments);
        return row.target && count == row.count ? applied_type(t, row.target, arguments, count) : 0;
    }
    default: return 0;
    }
}

static XrHirTypeId written_type(HirTyper *t, XrHirSyntaxId syntax) {
    if (!syntax || !healthy(t))
        return 0;
    if (t->written[syntax])
        return t->written[syntax];
    if (++t->depth > HIR_INFER_DEPTH)
        fail(t, XR_COMPILE_RESOURCE_OVERFLOW);
    XrHirTypeId type = healthy(t) ? read_written(t, syntax) : 0;
    --t->depth;
    return t->written[syntax] = type;
}

/* ---- Declared types ---- */

static XrHirTypeId result_of(HirTyper *t, XrHirDefId callable) {
    XrHirSyntaxId result = signature_of(t, callable)->result;
    return result ? written_type(t, result) : scalar(XR_XIR_UNIT);
}

static XrHirTypeId error_of(HirTyper *t, XrHirDefId callable) {
    return error_type(t, signature_of(t, callable)->throws_type);
}

static XrHirDefId receiver_owner(HirTyper *t, XrHirDefId receiver) {
    return def_at(t, def_at(t, receiver)->parent)->parent;
}

static XrHirDefId find_member(HirTyper *t, XrHirDefId owner, XrHirTextId name);
static XrHirTypeId member_type(HirTyper *t, XrHirDefId member, XrHirTypeId receiver);
static XrHirTypeId closure_type(HirTyper *t, XrHirDefId callable, XrHirTypeId result, XrHirTypeId error);

/* A parameter of `init` without a written type takes that of the field it is
 * named after. */
static XrHirTypeId field_parameter(HirTyper *t, const XrHirDefinition *parameter) {
    XrHirDefId owner = def_at(t, parameter->parent)->parent, field = 0;
    if (def_at(t, parameter->parent)->kind == XR_HIR_DEF_CONSTRUCTOR)
        field = find_member(t, owner, parameter->name);
    return def_at(t, field)->kind == XR_HIR_DEF_FIELD ? member_type(t, field, self_type(t, owner)) : 0;
}

/* A callback parameter that ends with the call says nothing about waiting: the
 * body shows how it calls the function. Without a body, or for a function that
 * other tasks run or that is kept, the written type says it. */
static XrHirTypeId written_parameter(HirTyper *t, const XrHirDefinition *parameter) {
    const XrHirDefinition row = *parameter;
    const XrHirDefinition *function = def_at(t, row.parent);
    const bool body = !(function->flags & XR_HIR_DEF_EXTERN) && def_at(t, function->parent)->kind != XR_HIR_DEF_INTERFACE;
    XrHirTypeId type = written_type(t, row.type);
    if (row.flags & XR_HIR_DEF_REST)
        return xr_hir_pool_of(t->tree, XR_XIR_TYPE_ARRAY, type);
    const XrXirTypeNode *node = xr_xir_held_signature(&t->tree->pool, xr_hir_type_of(type));
    if (!body || row.mode == XR_PARAM_REF || !node ||
        node->flags & (XR_XIR_CALLABLE_SENDABLE | XR_XIR_CALLABLE_C_ABI) ||
        syntax_at(t, row.type)->flags & XR_HIR_SYNTAX_ESCAPING)
        return type;
    const bool nullable = xr_xir_type_is_nullable(&t->tree->pool, xr_hir_type_of(type));
    XrXirTypeNode open = *node;
    open.flags &= ~(uint32_t)XR_XIR_CALLABLE_WAIT;
    type = xr_hir_pool_add(t->tree, open);
    return type && nullable ? xr_hir_pool_of(t->tree, XR_XIR_TYPE_NULLABLE, type) : type;
}

/* A function that names the binding it is the value of: its header says what
 * it is before its body is read. */
static XrHirTypeId recursive_function(HirTyper *t, XrHirId binding) {
    XrHirId value = child_of(t, binding, 0);
    XrHirDefId function = node_at(t, value)->kind == XR_HIR_NODE_CLOSURE ? node_at(t, value)->data : 0;
    return function && signature_of(t, function)->result ?
        closure_type(t, function, result_of(t, function), error_of(t, function)) : 0;
}

/* What a value definition holds. A module binding without a written type
 * takes the type of its initial value, wherever that stands. */
static XrHirTypeId value_type(HirTyper *t, XrHirDefId definition) {
    definition = subject_of(t, definition);
    const XrHirDefinition *row = def_at(t, definition);
    if (row->value || !healthy(t))
        return row->value;
    if (t->states[definition] == HIR_STATE_DONE && row->kind == XR_HIR_DEF_BINDING)
        return recursive_function(t, row->node);
    if (t->states[definition] != HIR_STATE_NEW)
        return 0;
    t->states[definition] = HIR_STATE_WORKING;
    XrHirTypeId type = 0;
    if (row->kind == XR_HIR_DEF_RECEIVER)
        type = self_type(t, receiver_owner(t, definition));
    else if (row->type && row->kind == XR_HIR_DEF_PARAMETER)
        type = written_parameter(t, row);
    else if (row->type && (row->kind == XR_HIR_DEF_BINDING || row->kind == XR_HIR_DEF_FIELD ||
            row->kind == XR_HIR_DEF_PROPERTY))
        type = row->flags & XR_HIR_DEF_REST ?
            xr_hir_pool_of(t->tree, XR_XIR_TYPE_ARRAY, written_type(t, row->type)) : written_type(t, row->type);
    else if (row->kind == XR_HIR_DEF_VARIANT)
        type = self_type(t, row->parent);
    else if (row->kind == XR_HIR_DEF_BINDING && row->flags & XR_HIR_DEF_MODULE_LEVEL &&
            node_at(t, row->node)->kind == XR_HIR_NODE_BIND)
        type = visit_early(t, row->node);
    else if (row->kind == XR_HIR_DEF_PARAMETER)
        type = field_parameter(t, row);
    if (t->states[definition] == HIR_STATE_WORKING)
        t->states[definition] = HIR_STATE_NEW;
    if (type)
        def_at(t, definition)->value = type;
    return type;
}
