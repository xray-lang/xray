/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_json.inc.c - Functions of the JSON namespace
 *
 * KEY CONCEPT:
 *   Each member is a function of the library, and a call of it is like any
 *   other. A row says where the function is and what else the call needs.
 */
enum {
    HIR_JSON_GENERIC = 1,     /* the call says which type it is for */
    HIR_JSON_ENCODES = 2,     /* a literal to encode holds JSON values */
    HIR_JSON_FOLLOWS = 4,     /* a path starts at an object as well as at a value */
    HIR_JSON_EDITS = 8,       /* the function edits the root where it is */
    HIR_JSON_KEEPS_REST = 16, /* it needs the names that a type takes */
};

static const struct HirJsonMember {
    const char *name, *file, *function;
    uint32_t flags;
    XrHirLibrary reads; /* what the function calls for each type, or the count */
} json_members[] = {
#define XR_JSON_PLAIN(name, file, function) {name, "json/" file ".xr", function, 0, XR_HIR_LIBRARY_COUNT}
    XR_JSON_PLAIN("kindOf", "inspection", "jsonKindOf"),
    XR_JSON_PLAIN("isNull", "inspection", "jsonIsNull"),
    XR_JSON_PLAIN("isBool", "inspection", "jsonIsBool"),
    XR_JSON_PLAIN("isInt", "inspection", "jsonIsInt"),
    XR_JSON_PLAIN("isFloat", "inspection", "jsonIsFloat"),
    XR_JSON_PLAIN("isString", "inspection", "jsonIsString"),
    XR_JSON_PLAIN("isArray", "inspection", "jsonIsArray"),
    XR_JSON_PLAIN("isObject", "inspection", "jsonIsObject"),
    XR_JSON_PLAIN("asArray", "value", "jsonAsArray"),
    XR_JSON_PLAIN("asObject", "value", "jsonAsObject"),
    XR_JSON_PLAIN("isValid", "syntax", "jsonValid"),
    XR_JSON_PLAIN("parseValue", "dynamic-document", "jsonParseDynamicValue"),
    XR_JSON_PLAIN("parseObject", "dynamic-document", "jsonParseDynamicObject"),
#undef XR_JSON_PLAIN
    {"containsPath", "json/dynamic-document.xr", "jsonContainsPath", HIR_JSON_FOLLOWS, XR_HIR_LIBRARY_COUNT},
    {"set", "json/path-editing.xr", "jsonSetPath", HIR_JSON_FOLLOWS | HIR_JSON_EDITS, XR_HIR_LIBRARY_COUNT},
    {"remove", "json/path-editing.xr", "jsonRemovePath", HIR_JSON_FOLLOWS | HIR_JSON_EDITS, XR_HIR_LIBRARY_COUNT},
    {"value", "json/typed-encoding.xr", "jsonValue", HIR_JSON_ENCODES, XR_HIR_LIBRARY_COUNT},
    {"stringify", "json/dynamic-encoding.xr", "jsonText", HIR_JSON_GENERIC | HIR_JSON_ENCODES, XR_HIR_LIBRARY_COUNT},
    {"merge", "json/merge-rest.xr", "jsonMerge", HIR_JSON_GENERIC, XR_HIR_LIBRARY_COUNT},
    {"parse", "json/text-reading.xr", "jsonParse", HIR_JSON_GENERIC, XR_HIR_LIBRARY_JSON_FROM_TEXT},
    {"parseWithRest", "json/text-reading.xr", "jsonParseWithRest", HIR_JSON_GENERIC | HIR_JSON_KEEPS_REST,
        XR_HIR_LIBRARY_JSON_FROM_TEXT},
    {"decode", "json/value-reading.xr", "jsonDecode", HIR_JSON_GENERIC, XR_HIR_LIBRARY_JSON_FROM_VALUE},
    {"decodeObject", "json/value-reading.xr", "jsonDecodeObject", HIR_JSON_GENERIC, XR_HIR_LIBRARY_JSON_FROM_VALUE},
    {"get", "json/value-reading.xr", "jsonGet", HIR_JSON_GENERIC | HIR_JSON_FOLLOWS, XR_HIR_LIBRARY_JSON_FROM_VALUE},
    {"require", "json/value-reading.xr", "jsonRequire", HIR_JSON_GENERIC | HIR_JSON_FOLLOWS,
        XR_HIR_LIBRARY_JSON_FROM_VALUE},
};

static const struct HirJsonMember *json_member(HirTyper *t, XrHirTextId name) {
    for (size_t i = 0; i < sizeof(json_members) / sizeof(*json_members); ++i)
        if (names(t, name, json_members[i].name))
            return &json_members[i];
    return NULL;
}

static void offer_json(HirTyper *t) {
    for (size_t i = 0; i < sizeof(json_members) / sizeof(*json_members) && healthy(t); ++i)
        offer_text(t, json_members[i].name, library_file(t, json_members[i].file, json_members[i].function), false);
}

/* Whether the member stands for one function of each type it reads or writes. */
static bool json_is_generic(HirTyper *t, XrHirTextId name) {
    const struct HirJsonMember *member = json_member(t, name);
    return member && member->flags & HIR_JSON_GENERIC;
}

/* A literal to encode holds JSON values. Anything else says its own type. */
static XrHirTypeId encoded_place(HirTyper *t, uint32_t kind) {
    return kind == XR_HIR_NODE_NULL ? scalar(XR_XIR_JSON_VALUE) : kind == XR_HIR_NODE_MAP ? json_object(t) :
        kind == XR_HIR_NODE_ARRAY ? array_of(t, scalar(XR_XIR_JSON_VALUE)) : HIR_FREE;
}

/* The function that a member runs. */
static XrHirDefId json_target(HirTyper *t, XrHirId callee, const struct HirJsonMember *member) {
    const XrHirDefId found = library_file(t, member->file, member->function);
    if (found)
        member_row(t, callee)->target = found;
    return found;
}

/* A member of one fixed type can be passed around like any other function. */
static XrHirTypeId json_value(HirTyper *t, XrHirId node) {
    const struct HirJsonMember *member = json_member(t, member_row(t, node)->name);
    if (!member || member->flags & (HIR_JSON_GENERIC | HIR_JSON_EDITS) || !strcmp(member->name, "value"))
        return 0;
    const XrHirDefId found = json_target(t, node, member);
    return found ? function_type(t, found) : 0;
}

/* The argument for the first parameter, which has this name, or zero. */
static XrHirId first_argument(HirTyper *t, XrHirId node, const char *name) {
    const XrHirCall call = HIR_ROWS(CALLS, XrHirCall)[node_at(t, node)->data - 1];
    for (uint32_t i = 1; i < node_at(t, node)->count; ++i) {
        const XrHirTextId label = HIR_ROWS(ARGUMENTS, XrHirArgument)[call.first_argument + i - 1].label;
        if (label ? names(t, label, name) : i == 1)
            return child_of(t, node, i);
    }
    return 0;
}

/* An edit takes a reference to its root, which no caller has to write. */
static void lend_json_root(HirTyper *t, XrHirId node) {
    const XrHirId callee = child_of(t, node, 0);
    const XrHirMemberName *name = member_row(t, callee);
    const XrHirDefId space = name && node_at(t, callee)->count ? named_builtin(t, child_of(t, callee, 0)) : 0;
    const struct HirJsonMember *member = space && names(t, def_at(t, space)->name, "JSON") ?
        json_member(t, name->name) : NULL;
    if (!member || !(member->flags & HIR_JSON_EDITS))
        return;
    const uint32_t first = HIR_ROWS(CALLS, XrHirCall)[node_at(t, node)->data - 1].first_argument;
    const XrHirId root = first_argument(t, node, "root");
    for (uint32_t a = 0; root && a + 1 < node_at(t, node)->count; ++a) {
        XrHirArgument *argument = &HIR_ROWS(ARGUMENTS, XrHirArgument)[first + a];
        if (child_of(t, node, a + 1) == root && node_at(t, root)->kind != XR_HIR_NODE_SPREAD &&
            argument->access == XR_CALL_ARG_PLAIN)
            argument->access = XR_CALL_ARG_LENT;
    }
}

static XrHirTypeId call_json(HirTyper *t, XrHirId node, XrHirTextId name, XrHirTypeId wanted) {
    const struct HirJsonMember *member = json_member(t, name);
    if (member && member->reads != XR_HIR_LIBRARY_COUNT)
        (void)library_function(t, member->reads);
    const XrHirDefId found = member ? json_target(t, child_of(t, node, 0), member) : 0;
    if (!found) {
        infer_arguments(t, node, 0);
        return 0;
    }
    if (member->flags & HIR_JSON_KEEPS_REST)
        t->keeps_rest = true;
    HirBinder binder = binder_for(t, found);
    const XrHirId value = member->flags & HIR_JSON_ENCODES ? first_argument(t, node, "value") : 0;
    const XrHirTypeId place = value ? encoded_place(t, node_at(t, value)->kind) : HIR_FREE;
    if (place != HIR_FREE && !HIR_ROWS(CALLS, XrHirCall)[node_at(t, node)->data - 1].arguments)
        binder.with[0] = place;
    const XrHirId outer = t->path_root;
    const XrHirId root = member->flags & HIR_JSON_FOLLOWS ? first_argument(t, node, "root") : 0;
    t->path_root = root;
    const XrHirTypeId result = call_declared(t, node, found, &binder, wanted);
    t->path_root = outer;
    /* An object that stands in a place of its own type has its own editor. */
    if (member->flags & HIR_JSON_EDITS && root && node_at(t, root)->type == json_object(t))
        member_row(t, child_of(t, node, 0))->target = library_file(t, member->file,
            names(t, name, "remove") ? "jsonRemoveObjectPath" : "jsonSetObjectPath");
    return result;
}
