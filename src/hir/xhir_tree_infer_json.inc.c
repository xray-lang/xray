/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_json.inc.c - Functions of the JSON namespace
 *
 * KEY CONCEPT:
 *   A row names the parameters in order, the result and the errors. What reads
 *   or writes values of any type is a function of the library, and a call of it
 *   is like any other.
 */
typedef enum HirJsonTerm {
    HIR_JSON_NONE,
    HIR_JSON_UNIT,
    HIR_JSON_BOOL,
    HIR_JSON_I64,
    HIR_JSON_STRING,
    HIR_JSON_VALUE,
    HIR_JSON_OBJECT,
    HIR_JSON_PATH,
    HIR_JSON_PLACE,       /* the value or object that is changed */
    HIR_JSON_ROOT,        /* the value or object that is read */
    HIR_JSON_MAYBE_ARRAY,
    HIR_JSON_MAYBE_OBJECT
} HirJsonTerm;

typedef struct HirJsonFunction {
    const char *name;
    uint8_t parameters[4], result;
    const char *error; /* JSON type, or NULL */
    const char *labels[4];
} HirJsonFunction;

static const HirJsonFunction json_functions[] = {
    {"kindOf", {HIR_JSON_VALUE}, HIR_JSON_STRING, NULL, {"value"}},
    {"isNull", {HIR_JSON_VALUE}, HIR_JSON_BOOL, NULL, {"value"}},
    {"isBool", {HIR_JSON_VALUE}, HIR_JSON_BOOL, NULL, {"value"}},
    {"isInt", {HIR_JSON_VALUE}, HIR_JSON_BOOL, NULL, {"value"}},
    {"isFloat", {HIR_JSON_VALUE}, HIR_JSON_BOOL, NULL, {"value"}},
    {"isString", {HIR_JSON_VALUE}, HIR_JSON_BOOL, NULL, {"value"}},
    {"isArray", {HIR_JSON_VALUE}, HIR_JSON_BOOL, NULL, {"value"}},
    {"isObject", {HIR_JSON_VALUE}, HIR_JSON_BOOL, NULL, {"value"}},
    {"isValid", {HIR_JSON_STRING}, HIR_JSON_BOOL, NULL, {"text"}},
    {"parseValue", {HIR_JSON_STRING}, HIR_JSON_VALUE, "ParseError", {"text"}},
    {"parseObject", {HIR_JSON_STRING}, HIR_JSON_OBJECT, "ParseError", {"text"}},
    {"asArray", {HIR_JSON_VALUE}, HIR_JSON_MAYBE_ARRAY, NULL, {"value"}},
    {"asObject", {HIR_JSON_VALUE}, HIR_JSON_MAYBE_OBJECT, NULL, {"value"}},
    {"containsPath", {HIR_JSON_ROOT, HIR_JSON_PATH}, HIR_JSON_BOOL, NULL, {"root", "path"}},
    {"set", {HIR_JSON_PLACE, HIR_JSON_PATH, HIR_JSON_VALUE, HIR_JSON_BOOL}, HIR_JSON_UNIT, "PathError",
        {"root", "path", "value", "createParents"}},
    {"remove", {HIR_JSON_PLACE, HIR_JSON_PATH}, HIR_JSON_BOOL, "PathError", {"root", "path"}},
};

/* The members that the library writes in the language, and what those that
 * read a type have for each. */
static const struct { const char *name; XrHirLibrary function, reads; } json_written[] = {
    {"value", XR_HIR_LIBRARY_JSON_VALUE, XR_HIR_LIBRARY_COUNT},
    {"stringify", XR_HIR_LIBRARY_JSON_TEXT, XR_HIR_LIBRARY_COUNT},
    {"merge", XR_HIR_LIBRARY_JSON_MERGE, XR_HIR_LIBRARY_COUNT},
    {"parse", XR_HIR_LIBRARY_JSON_PARSE, XR_HIR_LIBRARY_JSON_FROM_TEXT},
    {"parseWithRest", XR_HIR_LIBRARY_JSON_PARSE_REST, XR_HIR_LIBRARY_JSON_FROM_TEXT},
    {"decode", XR_HIR_LIBRARY_JSON_DECODE, XR_HIR_LIBRARY_JSON_FROM_VALUE},
    {"decodeObject", XR_HIR_LIBRARY_JSON_DECODE_OBJECT, XR_HIR_LIBRARY_JSON_FROM_VALUE},
    {"get", XR_HIR_LIBRARY_JSON_GET, XR_HIR_LIBRARY_JSON_FROM_VALUE},
    {"require", XR_HIR_LIBRARY_JSON_REQUIRE, XR_HIR_LIBRARY_JSON_FROM_VALUE},
};

static const HirJsonFunction *json_function(HirTyper *t, XrHirTextId name) {
    for (size_t i = 0; i < sizeof(json_functions) / sizeof(*json_functions); ++i)
        if (names(t, name, json_functions[i].name))
            return &json_functions[i];
    return NULL;
}

/* Whether the function stands for one of each type it reads or writes. */
static bool json_is_generic(HirTyper *t, XrHirTextId name) {
    for (size_t i = 0; i < sizeof(json_written) / sizeof(*json_written); ++i)
        if (names(t, name, json_written[i].name) && json_written[i].function != XR_HIR_LIBRARY_JSON_VALUE)
            return true;
    return false;
}

/* What a library module declares for a name of the JSON namespace. */
static XrHirDefId json_definition(HirTyper *t, const char *name) {
    return library_definition(t, xr_hir_tree_name_find(t->tree, 0, xr_hir_tree_intern(t->tree, "JSON", 4)), name);
}

static XrHirTypeId json_type(HirTyper *t, const char *name, const XrHirTypeId *arguments, uint32_t count) {
    XrHirDefId found = json_definition(t, name);
    return found ? nominal_type(t, found, arguments, count) : 0;
}

static XrHirTypeId json_term(HirTyper *t, HirJsonTerm term) {
    switch (term) {
    case HIR_JSON_UNIT: return scalar(XR_XIR_UNIT);
    case HIR_JSON_BOOL: return scalar(XR_XIR_BOOL);
    case HIR_JSON_I64: return scalar(XR_XIR_I64);
    case HIR_JSON_STRING: return scalar(XR_XIR_STRING);
    case HIR_JSON_VALUE: return scalar(XR_XIR_JSON_VALUE);
    case HIR_JSON_OBJECT: return json_object(t);
    case HIR_JSON_PATH: return json_path(t);
    case HIR_JSON_PLACE: return HIR_FREE;
    case HIR_JSON_MAYBE_ARRAY: return xr_hir_pool_optional(t->tree, array_of(t, scalar(XR_XIR_JSON_VALUE)));
    case HIR_JSON_MAYBE_OBJECT: return xr_hir_pool_optional(t->tree, json_object(t));
    default: return 0;
    }
}

/* A literal to encode holds JSON values. Anything else says its own type. */
static XrHirTypeId encoded_place(HirTyper *t, uint32_t kind) {
    return kind == XR_HIR_NODE_NULL ? scalar(XR_XIR_JSON_VALUE) : kind == XR_HIR_NODE_MAP ? json_object(t) :
        kind == XR_HIR_NODE_ARRAY ? array_of(t, scalar(XR_XIR_JSON_VALUE)) : HIR_FREE;
}

/* A reader of one fixed type can be passed around like any other function. */
static XrHirTypeId json_value(HirTyper *t, XrHirTextId name) {
    const HirJsonFunction *function = json_function(t, name);
    if (!function || function->parameters[1] ||
        (function->parameters[0] != HIR_JSON_STRING && function->parameters[0] != HIR_JSON_VALUE) ||
        function->result == HIR_JSON_MAYBE_ARRAY || function->result == HIR_JSON_MAYBE_OBJECT)
        return 0;
    XrHirTypeId result = json_term(t, (HirJsonTerm)function->result);
    XrHirTypeId error = function->error ? json_type(t, function->error, NULL, 0) : scalar(XR_XIR_NEVER);
    XrXirCallableParameter parameter = {
        .type = xr_hir_type_of(json_term(t, (HirJsonTerm)function->parameters[0])), .mode = XR_PARAM_READ};
    return !result || !error ? 0 : xr_hir_pool_add(t->tree, (XrXirTypeNode){.kind = XR_XIR_TYPE_CALLABLE,
        .element = xr_hir_type_of(error), .result = xr_hir_type_of(result), .parameters = &parameter,
        .parameter_count = 1, .flags = XR_XIR_CALLABLE_ROOT_UNRESOLVED});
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

static XrHirTypeId call_json_written(HirTyper *t, XrHirId node, XrHirLibrary library, XrHirTypeId wanted) {
    const XrHirDefId found = library_function(t, library);
    if (!found) {
        infer_arguments(t, node, 0);
        return 0;
    }
    member_row(t, child_of(t, node, 0))->target = found;
    HirBinder binder = binder_for(t, found);
    const bool encodes = library == XR_HIR_LIBRARY_JSON_VALUE || library == XR_HIR_LIBRARY_JSON_TEXT;
    const bool follows = library == XR_HIR_LIBRARY_JSON_GET || library == XR_HIR_LIBRARY_JSON_REQUIRE;
    const XrHirId value = encodes ? first_argument(t, node, "value") : 0, outer = t->path_root;
    const XrHirTypeId place = value ? encoded_place(t, node_at(t, value)->kind) : HIR_FREE;
    if (place != HIR_FREE && !HIR_ROWS(CALLS, XrHirCall)[node_at(t, node)->data - 1].arguments)
        binder.with[0] = place;
    t->path_root = follows ? first_argument(t, node, "root") : 0;
    const XrHirTypeId result = call_declared(t, node, found, &binder, wanted);
    t->path_root = outer;
    return result;
}

static XrHirTypeId call_json(HirTyper *t, XrHirId node, XrHirTextId name, XrHirTypeId wanted) {
    for (size_t i = 0; i < sizeof(json_written) / sizeof(*json_written); ++i) {
        if (!names(t, name, json_written[i].name))
            continue;
        if (json_written[i].reads != XR_HIR_LIBRARY_COUNT)
            (void)library_function(t, json_written[i].reads);
        return call_json_written(t, node, json_written[i].function, wanted);
    }
    const HirJsonFunction *function = json_function(t, name);
    if (!function) {
        infer_arguments(t, node, 0);
        return 0;
    }
    const XrHirTypeId json = scalar(XR_XIR_JSON_VALUE);
    HirListed listed = {.count = 0};
    for (; listed.count < 4 && function->parameters[listed.count]; ++listed.count) {
        listed.names[listed.count] = function->labels[listed.count];
        listed.types[listed.count] = json_term(t, (HirJsonTerm)function->parameters[listed.count]);
    }
    listed.required = listed.count - (names(t, name, "set") ? 1 : 0); /* `createParents` has a default */
    HirPieces pieces = open_listed(t, node, &listed);
    for (uint32_t i = pieces.first; i < pieces.first + pieces.count && healthy(t); ++i) {
        const HirPiece piece = *piece_at(t, i);
        uint32_t kind = node_at(t, piece_node(t, i))->kind;
        HirJsonTerm term = piece.parameter ? (HirJsonTerm)function->parameters[piece.parameter - 1] : HIR_JSON_NONE;
        XrHirTypeId place = piece.formal, given;
        if (term == HIR_JSON_ROOT)
            place = kind == XR_HIR_NODE_MAP ? json_object(t) : kind == XR_HIR_NODE_NULL ? json : HIR_FREE;
        given = place_piece(t, &pieces, i, place);
        if (term == HIR_JSON_ROOT && given != json_object(t))
            (void)settle_piece(t, i, json);
    }
    close_pieces(t, &pieces);
    return gives(t, json_term(t, (HirJsonTerm)function->result),
        function->error ? json_type(t, function->error, NULL, 0) : scalar(XR_XIR_NEVER));
}
