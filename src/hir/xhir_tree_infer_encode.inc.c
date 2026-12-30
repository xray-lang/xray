/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_encode.inc.c - The JSON form of the types of a program
 *
 * KEY CONCEPT:
 *   A type is encoded or decoded where it takes the place of a type parameter
 *   that must be. Such a type is only noted while a module is read. The
 *   functions are written once every module has been read, so no module comes
 *   in while a type is being formed. Reading what was written finds the types
 *   of the fields in the same way.
 */

/* ---- What has to be encoded or decoded ---- */

/* Whether one of these bounds says that a value has a JSON form, or that a
 * JSON form has a value. */
static bool asks_coding(HirTyper *t, XrHirSyntaxId bounds, bool decoded) {
    const XrHirTypeSyntax row = bounds ? *syntax_at(t, bounds) : (XrHirTypeSyntax){0};
    for (uint32_t i = 0; i < row.count; ++i) {
        const XrHirSyntaxId bound = HIR_ROWS(LINKS, uint32_t)[row.first + i];
        const XrHirDefId target = bound ? syntax_at(t, bound)->target : 0;
        if (target && def_at(t, target)->module == UINT32_MAX && names(t, def_at(t, target)->name,
                decoded ? "Decodable" : "Encodable"))
            return true;
    }
    return false;
}

/* The module whose declarations the one being read may name. */
static uint32_t reading_host(HirTyper *t) {
    const uint32_t host = t->tree->input.modules[t->here.module].host;
    return host ? host - 1 : t->here.module;
}

static void needs_coding(HirTyper *t, XrHirTypeId type, bool decoded) {
    if (!xr_hir_pool_node(t->tree, type) || !healthy(t))
        return;
    const HirCoded wanted = {.type = type, .host = reading_host(t), .decoded = decoded};
    for (uint32_t i = 0; i < t->coded_count; ++i)
        if (t->coded[i].type == type && t->coded[i].decoded == decoded)
            return;
    if (xr_hir_tree_reserve(t->tree, (void **)&t->coded, &t->coded_capacity, t->coded_count + 1, sizeof(*t->coded)))
        t->coded[t->coded_count++] = wanted;
}

static void binds_as(HirTyper *t, XrHirDefId definition, const HirBinder *binder, bool decoded) {
    for (XrHirDefId owner = definition; owner; owner = def_at(t, owner)->parent) {
        const uint32_t count = own_parameters(t, owner), base = count ? outer_parameters(t, owner) : 0;
        for (uint32_t i = 0; i < count && base + i < binder->count; ++i)
            if (asks_coding(t, def_at(t, signature_of(t, owner)->first_type_parameter + i)->type, decoded))
                needs_coding(t, binder->with[base + i], decoded);
    }
    const XrHirSyntaxId conditions = signature_of(t, definition)->conditions;
    const XrHirTypeSyntax list = conditions ? *syntax_at(t, conditions) : (XrHirTypeSyntax){0};
    for (uint32_t i = 0; i < list.count; ++i) {
        const XrHirSyntaxId condition = HIR_ROWS(LINKS, uint32_t)[list.first + i];
        const XrHirDefId parameter = condition ? syntax_at(t, condition)->target : 0;
        if (!parameter || !asks_coding(t, condition, decoded))
            continue;
        const XrHirDefId owner = def_at(t, parameter)->parent;
        const uint32_t at = outer_parameters(t, owner) + parameter - signature_of(t, owner)->first_type_parameter;
        if (at < binder->count)
            needs_coding(t, binder->with[at], decoded);
    }
}

/* These types take the place of the type parameters that `definition` sees. */
static void binds_coded(HirTyper *t, XrHirDefId definition, const HirBinder *binder) {
    binds_shown(t, binder);
    binds_comparisons(t, definition, binder);
    binds_as(t, definition, binder, false);
    binds_as(t, definition, binder, true);
}

/* ---- What the JSON form of a declaration asks of its type arguments ---- */

static uint32_t known_shape(HirTyper *t, XrHirDefId definition, bool decoded) {
    for (uint32_t i = 0; i < t->shape_count; ++i)
        if (t->shapes[i].definition == definition && t->shapes[i].decoded == decoded)
            return i;
    if (!xr_hir_tree_reserve(t->tree, (void **)&t->shapes, &t->shape_capacity, t->shape_count + 1, sizeof(*t->shapes)))
        return UINT32_MAX;
    t->shapes[t->shape_count] = (HirShape){.definition = definition, .decoded = decoded};
    return t->shape_count++;
}

/* Whether a value of the type, or a key of a map, has a JSON form as far as
 * the declarations say. `shape` collects what is left to the arguments. */
static bool has_form(HirTyper *t, HirShape *shape, XrHirTypeId type, bool key, uint32_t depth) {
    const uint32_t id = type ? (uint32_t)xr_hir_type_of(type) : UINT32_MAX;
    if (depth == HIR_CONSTANT_DEPTH || !type || !healthy(t))
        return false;
    if (xr_xir_type_is_parameter((XrXirType)id)) {
        const uint32_t at = id - XR_XIR_TYPE_PARAMETER_BASE;
        if (at < HIR_BINDER_LIMIT)
            *(key ? &shape->keys : &shape->values) |= 1u << at;
        return at < HIR_BINDER_LIMIT;
    }
    if (key || is_scalar(type, XR_XIR_STRING))
        return is_scalar(type, XR_XIR_STRING);
    /* The numbers of a document are i64 and f64. A reader finds out whether one
     * is a u64, and a rune is no JSON value. */
    if (is_scalar(type, XR_XIR_RUNE) || is_scalar(type, XR_XIR_U64))
        return shape->decoded == is_scalar(type, XR_XIR_U64);
    if (is_scalar(type, XR_XIR_BOOL) || is_scalar(type, XR_XIR_JSON_VALUE) || xr_xir_type_is_number((XrXirType)id))
        return true;
    const XrXirTypeNode *known = xr_hir_pool_node(t->tree, type);
    const XrXirTypeNode row = known ? *known : (XrXirTypeNode){.kind = XR_XIR_TYPE_CALLABLE};
    bool good = true;
    switch (row.kind) {
    case XR_XIR_TYPE_NULLABLE: case XR_XIR_TYPE_ARRAY:
        return has_form(t, shape, xr_hir_type_id(row.element), false, depth + 1);
    case XR_XIR_TYPE_MAP:
        return has_form(t, shape, xr_hir_type_id(row.element), true, depth + 1) &&
            has_form(t, shape, xr_hir_type_id(row.result), false, depth + 1);
    case XR_XIR_TYPE_TUPLE: case XR_XIR_TYPE_DATA_UNION:
        good = !shape->decoded;
        for (uint32_t i = 0; good && i < row.parameter_count; ++i)
            good = has_form(t, shape, xr_hir_type_id(row.parameters[i].type), false, depth + 1);
        return good;
    case XR_XIR_TYPE_NOMINAL: {
        const uint32_t at = known_shape(t, xr_hir_pool_definition(t->tree, type), shape->decoded);
        const HirShape inner = at == UINT32_MAX ? (HirShape){.refused = true} : t->shapes[at];
        good = !inner.refused;
        shape->runs |= inner.runs;
        for (uint32_t i = 0; good && i < row.nominal.argument_count && i < HIR_BINDER_LIMIT; ++i) {
            const XrHirTypeId argument = xr_hir_type_id(row.nominal.arguments[i]);
            good = (!(inner.values & 1u << i) || has_form(t, shape, argument, false, depth + 1)) &&
                (!(inner.keys & 1u << i) || has_form(t, shape, argument, true, depth + 1));
        }
        return good;
    }
    default:
        return false;
    }
}

/* The next stored field of a declaration, after `field` or from the start. */
static XrHirDefId next_field(HirTyper *t, XrHirDefId definition, XrHirDefId field) {
    XrHirDefId at = field ? def_at(t, field)->next : def_at(t, definition)->first;
    while (at && (def_at(t, at)->kind != XR_HIR_DEF_FIELD || def_at(t, at)->flags & XR_HIR_DEF_STATIC))
        at = def_at(t, at)->next;
    return at;
}

static bool is_hidden(HirTyper *t, XrHirDefId field) {
    return def_at(t, field)->flags & (XR_HIR_DEF_PRIVATE | XR_HIR_DEF_PROTECTED);
}

/* The declaration that a class extends, or zero. */
static XrHirDefId extended(HirTyper *t, XrHirDefId definition) {
    const XrHirSyntaxId base = signature_of(t, definition)->base;
    return base ? subject_of(t, syntax_at(t, base)->target) : 0;
}

static bool reads_declaration(HirTyper *t, HirShape *shape);

/* Read the fields of one declaration again. */
static void read_shape(HirTyper *t, uint32_t at) {
    HirShape shape = t->shapes[at];
    const XrHirDefId definition = shape.definition;
    const uint32_t kind = def_at(t, definition)->kind;
    const bool derives = def_at(t, definition)->flags & XR_HIR_DEF_DERIVES_JSON;
    if (kind == XR_HIR_DEF_ENUM) {
        for (XrHirDefId v = def_at(t, definition)->first; v; v = def_at(t, v)->next)
            shape.refused |= def_at(t, v)->kind == XR_HIR_DEF_VARIANT && next_field(t, v, 0);
    } else if (shape.decoded) {
        shape.refused = !reads_declaration(t, &shape);
    } else if (kind != XR_HIR_DEF_STRUCT && !(kind == XR_HIR_DEF_CLASS && derives)) {
        shape.refused = true;
    }
    uint32_t depth = 0;
    for (XrHirDefId owner = definition; owner && !shape.refused && kind != XR_HIR_DEF_ENUM;
            owner = extended(t, owner)) {
        shape.refused = ++depth == HIR_CONSTANT_DEPTH;
        for (XrHirDefId f = next_field(t, owner, 0); f && !shape.refused && healthy(t); f = next_field(t, owner, f))
            shape.refused = is_hidden(t, f) ? shape.decoded || !derives :
                !has_form(t, &shape, value_type(t, f), false, 0);
    }
    HirShape *kept = &t->shapes[at];
    t->shape_changed |= kept->values != shape.values || kept->keys != shape.keys || kept->refused != shape.refused ||
        kept->runs != shape.runs;
    *kept = shape;
}

/* Declarations can refer to each other, so read them until nothing is new. */
static HirShape shape_of(HirTyper *t, XrHirDefId definition, bool decoded) {
    const uint32_t known = t->shape_count, at = known_shape(t, definition, decoded);
    if (at == UINT32_MAX)
        return (HirShape){.refused = true};
    t->shape_changed = at >= known;
    while (t->shape_changed && healthy(t)) {
        t->shape_changed = false;
        for (uint32_t i = 0; i < t->shape_count && healthy(t); ++i)
            read_shape(t, i);
    }
    return healthy(t) ? t->shapes[at] : (HirShape){.refused = true};
}

/* ---- The functions ---- */

/* The text calls the function that encodes a value N0. */
static HirForm encoder_form(HirTyper *t, uint32_t host) {
    return (HirForm){.named = {t->tree->library[XR_HIR_LIBRARY_JSON_VALUE]}, .name_count = 1, .host = host + 1};
}

/* The function up to its body. `encoded` tells the type parameters of the
 * declaration that values have, or without one how many there are. */
static void put_encoder(HirTyper *t, HirForm *form, XrHirTypeId type, XrHirDefId definition, uint32_t encoded) {
    put(t, form, "@by_type(N0, ");
    put_type(t, form, type);
    put(t, form, ")\nnosuspend fn written");
    if (definition)
        put_parameters(t, form, definition, encoded);
    else
        for (uint32_t i = 0; i < encoded; ++i) {
            put(t, form, i ? ", P" : "<P");
            put_number(t, form, i);
            put(t, form, i + 1 < encoded ? ": JSON.Encodable" : ": JSON.Encodable>");
        }
    put(t, form, "(value: ");
    put_type(t, form, type);
    put(t, form, ") -> JSON.Value {\n");
}

/* Hand over what the function has made. */
static void put_made(HirTyper *t, HirForm *form, XrHirLibrary library) {
    const XrHirDefId function = library_function(t, library);
    form->refused |= !function;
    if (!function)
        return;
    put(t, form, "    return ");
    put_declaration(t, form, function);
    put(t, form, "(made)\n}\n");
}

/* What `before` and `after` spell, as a JSON value. A scalar is one where it
 * stands, which saves a call for each. */
static void put_encoded(HirTyper *t, HirForm *form, XrHirTypeId type, const char *before, const char *after) {
    const bool scalar_value = is_scalar(type, XR_XIR_I64) || is_scalar(type, XR_XIR_F64) ||
        is_scalar(type, XR_XIR_BOOL) || is_scalar(type, XR_XIR_STRING) || is_scalar(type, XR_XIR_JSON_VALUE);
    put(t, form, is_scalar(type, XR_XIR_JSON_VALUE) ? "copy " : scalar_value ? "" : "N0(");
    put(t, form, before);
    put(t, form, after);
    put(t, form, scalar_value ? "" : ")");
}

/* The fields of the class it extends come first. */
static void put_fields(HirTyper *t, HirForm *form, XrHirDefId definition) {
    if (extended(t, definition))
        put_fields(t, form, extended(t, definition));
    for (XrHirDefId f = next_field(t, definition, 0); f && healthy(t); f = next_field(t, definition, f)) {
        if (is_hidden(t, f))
            continue;
        const XrHirTextId name = def_at(t, f)->name;
        put(t, form, "        \"");
        put(t, form, text_at(t, name));
        put(t, form, "\": ");
        put_encoded(t, form, value_type(t, f), "value.", text_at(t, name));
        put(t, form, ",\n");
    }
}

/* A struct, a class or an enum. A generic one has one generic function. */
static void write_nominal(HirTyper *t, XrHirDefId definition) {
    if (t->forms[definition] & 1u << XR_HIR_LIBRARY_JSON_VALUE)
        return;
    t->forms[definition] |= 1u << XR_HIR_LIBRARY_JSON_VALUE;
    const HirShape shape = shape_of(t, definition, false);
    if (shape.refused)
        return; /* the place that encodes it is refused */
    HirForm form = encoder_form(t, def_at(t, definition)->module);
    form.strings = shape.keys;
    put_encoder(t, &form, self_type(t, definition), definition, shape.values);
    if (def_at(t, definition)->kind == XR_HIR_DEF_ENUM) {
        put(t, &form, "    return value.name\n}\n");
    } else {
        put(t, &form, "    const made: JSON.Object = {\n");
        put_fields(t, &form, definition);
        put(t, &form, "    }\n");
        put_made(t, &form, XR_HIR_LIBRARY_JSON_OBJECT);
    }
    close_form(t, &form);
}

/* All tuples with as many members share one function, which belongs to the
 * library. */
static void write_tuple(HirTyper *t, uint32_t count) {
    if (count > HIR_BINDER_LIMIT || t->tuples & UINT64_C(1) << count)
        return;
    t->tuples |= UINT64_C(1) << count;
    XrXirCallableParameter members[HIR_BINDER_LIMIT] = {{0}};
    for (uint32_t i = 0; i < count; ++i)
        members[i].type = (XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + i);
    const XrHirTypeId type = xr_hir_pool_add(t->tree, (XrXirTypeNode){.kind = XR_XIR_TYPE_TUPLE,
        .parameters = members, .parameter_count = count});
    HirForm form = encoder_form(t, def_at(t, t->tree->library[XR_HIR_LIBRARY_JSON_VALUE])->module);
    put_encoder(t, &form, type, 0, count);
    static const char *const parts[][3] = {{"    const made: Array<JSON.Value> = match (value) { (", "v", ") => "},
        {"[", "N0(v", "] }\n"}};
    for (uint32_t p = 0; p < 2; ++p) {
        put(t, &form, parts[p][0]);
        for (uint32_t i = 0; i < count; ++i) {
            put(t, &form, i ? ", " : "");
            put(t, &form, parts[p][1]);
            put_number(t, &form, i);
            put(t, &form, p ? ")" : "");
        }
        put(t, &form, parts[p][2]);
    }
    put_made(t, &form, XR_HIR_LIBRARY_JSON_ARRAY);
    close_form(t, &form);
}

/* The module that can name every member: that of a member that is not exported,
 * or else `host`. */
static uint32_t naming_host(HirTyper *t, XrHirTypeId type, uint32_t host, uint32_t depth) {
    const XrXirTypeNode *known = xr_hir_pool_node(t->tree, type);
    if (!known || depth == HIR_CONSTANT_DEPTH)
        return host;
    const XrXirTypeNode row = *known;
    const XrHirDefinition named = *def_at(t, xr_hir_pool_definition(t->tree, type));
    if (row.kind == XR_XIR_TYPE_NOMINAL && !(named.flags & XR_HIR_DEF_EXPORTED))
        return named.module;
    if (row.kind == XR_XIR_TYPE_NULLABLE || row.kind == XR_XIR_TYPE_ARRAY || row.kind == XR_XIR_TYPE_MAP)
        host = naming_host(t, xr_hir_type_id(row.element), host, depth + 1);
    if (row.kind == XR_XIR_TYPE_MAP)
        host = naming_host(t, xr_hir_type_id(row.result), host, depth + 1);
    for (uint32_t i = 0; i < row.parameter_count; ++i)
        host = naming_host(t, xr_hir_type_id(row.parameters[i].type), host, depth + 1);
    for (uint32_t i = 0; row.kind == XR_XIR_TYPE_NOMINAL && i < row.nominal.argument_count; ++i)
        host = naming_host(t, xr_hir_type_id(row.nominal.arguments[i]), host, depth + 1);
    return host;
}

/* No type parameter is a member of a union, so each union has its own function.
 * It is written once, also when the noted types are looked at again. */
static void write_union(HirTyper *t, XrHirTypeId type, uint32_t host) {
    HirShape none = {0};
    if (t->coded[t->coded_written].united || !has_form(t, &none, type, false, 0) || none.values || none.keys)
        return;
    t->coded[t->coded_written].united = true;
    HirForm form = encoder_form(t, naming_host(t, type, host, 0));
    put_encoder(t, &form, type, 0, 0);
    /* The type of a tuple cannot head an arm of `match`. With two members, the
     * value has the second type once it does not have the first. */
    const uint32_t count = xr_hir_pool_node(t->tree, type)->parameter_count;
    for (uint32_t i = 0; i < count && (count > 2 || !i) && healthy(t); ++i) {
        put(t, &form, "    if (value is ");
        put_type(t, &form, xr_hir_type_id(xr_hir_pool_node(t->tree, type)->parameters[i].type));
        put(t, &form, ") { return N0(value) }\n");
    }
    put(t, &form, count > 2 ? "    return null\n}\n" : "    return N0(value)\n}\n");
    close_form(t, &form);
}

static void write_encoder(HirTyper *t, XrHirTypeId type, uint32_t host) {
    const XrXirTypeNode row = *xr_hir_pool_node(t->tree, type);
    switch (row.kind) {
    case XR_XIR_TYPE_NULLABLE: case XR_XIR_TYPE_ARRAY: needs_coding(t, xr_hir_type_id(row.element), false); break;
    case XR_XIR_TYPE_MAP: needs_coding(t, xr_hir_type_id(row.result), false); break;
    case XR_XIR_TYPE_TUPLE: case XR_XIR_TYPE_DATA_UNION:
        for (uint32_t i = 0; i < row.parameter_count; ++i)
            needs_coding(t, xr_hir_type_id(xr_hir_pool_node(t->tree, type)->parameters[i].type), false);
        if (row.kind == XR_XIR_TYPE_TUPLE)
            write_tuple(t, row.parameter_count);
        else
            write_union(t, type, host);
        break;
    case XR_XIR_TYPE_NOMINAL:
        for (uint32_t i = 0; i < row.nominal.argument_count; ++i)
            needs_coding(t, xr_hir_type_id(xr_hir_pool_node(t->tree, type)->nominal.arguments[i]), false);
        write_nominal(t, xr_hir_pool_definition(t->tree, type));
        break;
    default: break;
    }
}
