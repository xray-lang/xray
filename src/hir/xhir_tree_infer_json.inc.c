/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_json.inc.c - Functions of the JSON namespace
 *
 * KEY CONCEPT:
 *   A row names the parameters in order, the result and the errors. The type a
 *   document is read into is the written type argument, or else it comes from
 *   the place of the result. What writes a document is a function of the
 *   library, and a call of it is like any other.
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
    HIR_JSON_POLICY,       /* JSON.UnknownFields */
    HIR_JSON_PLACE,        /* the value or object that is changed */
    HIR_JSON_ROOT,         /* the value or object that is read */
    HIR_JSON_TARGET,       /* the type that is read, T */
    HIR_JSON_MAYBE_TARGET, /* T? */
    HIR_JSON_REST_TARGET,  /* JSON.WithRest<T> */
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
    {"parse", {HIR_JSON_STRING, HIR_JSON_POLICY}, HIR_JSON_TARGET, "ParseError", {"text", "unknown"}},
    {"parseWithRest", {HIR_JSON_STRING, HIR_JSON_POLICY}, HIR_JSON_REST_TARGET, "ParseError",
        {"text", "nestedUnknownFields"}},
    {"decode", {HIR_JSON_VALUE, HIR_JSON_POLICY}, HIR_JSON_MAYBE_TARGET, NULL, {"value", "unknown"}},
    {"decodeObject", {HIR_JSON_OBJECT, HIR_JSON_POLICY}, HIR_JSON_MAYBE_TARGET, NULL, {"value", "unknown"}},
    {"asArray", {HIR_JSON_VALUE}, HIR_JSON_MAYBE_ARRAY, NULL, {"value"}},
    {"asObject", {HIR_JSON_VALUE}, HIR_JSON_MAYBE_OBJECT, NULL, {"value"}},
    {"containsPath", {HIR_JSON_ROOT, HIR_JSON_PATH}, HIR_JSON_BOOL, NULL, {"root", "path"}},
    {"get", {HIR_JSON_ROOT, HIR_JSON_PATH}, HIR_JSON_MAYBE_TARGET, NULL, {"root", "path"}},
    {"require", {HIR_JSON_ROOT, HIR_JSON_PATH}, HIR_JSON_TARGET, "PathError", {"root", "path"}},
    {"set", {HIR_JSON_PLACE, HIR_JSON_PATH, HIR_JSON_VALUE, HIR_JSON_BOOL}, HIR_JSON_UNIT, "PathError",
        {"root", "path", "value", "createParents"}},
    {"remove", {HIR_JSON_PLACE, HIR_JSON_PATH}, HIR_JSON_BOOL, "PathError", {"root", "path"}},
};

/* The members that the library writes in the language. */
static const struct { const char *name; XrHirLibrary function; } json_written[] = {
    {"value", XR_HIR_LIBRARY_JSON_VALUE}, {"stringify", XR_HIR_LIBRARY_JSON_TEXT}, {"merge", XR_HIR_LIBRARY_JSON_MERGE},
};

static const HirJsonFunction *json_function(HirTyper *t, XrHirTextId name) {
    for (size_t i = 0; i < sizeof(json_functions) / sizeof(*json_functions); ++i)
        if (names(t, name, json_functions[i].name))
            return &json_functions[i];
    return NULL;
}

/* Whether the function stands for one of each type it reads or writes. */
static bool json_is_generic(HirTyper *t, XrHirTextId name) {
    const HirJsonFunction *function = json_function(t, name);
    if (!function)
        return names(t, name, "stringify") || names(t, name, "merge");
    return function->result == HIR_JSON_TARGET || function->result == HIR_JSON_MAYBE_TARGET ||
        function->result == HIR_JSON_REST_TARGET;
}

/* What a library module declares for a name of the JSON namespace. */
static XrHirDefId json_definition(HirTyper *t, const char *name) {
    return library_definition(t, xr_hir_tree_name_find(t->tree, 0, xr_hir_tree_intern(t->tree, "JSON", 4)), name);
}

static XrHirTypeId json_type(HirTyper *t, const char *name, const XrHirTypeId *arguments, uint32_t count) {
    XrHirDefId found = json_definition(t, name);
    return found ? nominal_type(t, found, arguments, count) : 0;
}

/* A reader of a type that only the caller knows goes through the parser. */
static void need_parser(HirTyper *t, XrHirTextId name, XrHirTypeId target) {
    if ((!target || target == HIR_FREE || xr_xir_type_span(&t->tree->pool, xr_hir_type_of(target))) &&
        (names(t, name, "decode") || names(t, name, "decodeObject") || names(t, name, "get") ||
            names(t, name, "require")))
        (void)json_definition(t, "parse");
}

static XrHirTypeId json_term(HirTyper *t, HirJsonTerm term, XrHirTypeId target) {
    switch (term) {
    case HIR_JSON_UNIT: return scalar(XR_XIR_UNIT);
    case HIR_JSON_BOOL: return scalar(XR_XIR_BOOL);
    case HIR_JSON_I64: return scalar(XR_XIR_I64);
    case HIR_JSON_STRING: return scalar(XR_XIR_STRING);
    case HIR_JSON_VALUE: return scalar(XR_XIR_JSON_VALUE);
    case HIR_JSON_OBJECT: return json_object(t);
    case HIR_JSON_PATH: return json_path(t);
    case HIR_JSON_POLICY: return json_type(t, "UnknownFields", NULL, 0);
    case HIR_JSON_PLACE: return HIR_FREE;
    case HIR_JSON_TARGET: return target;
    case HIR_JSON_MAYBE_TARGET: return xr_hir_pool_optional(t->tree, target);
    case HIR_JSON_REST_TARGET: return target ? json_type(t, "WithRest", &target, 1) : 0;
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

/* The T a result in this place stands for. */
static XrHirTypeId json_target(HirTyper *t, HirJsonTerm result, XrHirTypeId wanted) {
    if (wanted == HIR_FREE || !wanted)
        return 0;
    if (result == HIR_JSON_TARGET)
        return wanted;
    if (result == HIR_JSON_MAYBE_TARGET)
        return xr_hir_pool_is(t->tree, wanted, XR_XIR_TYPE_NULLABLE) ? xr_hir_pool_element(t->tree, wanted) : 0;
    const XrXirTypeNode *rest = xr_hir_pool_node(t->tree, wanted);
    return result == HIR_JSON_REST_TARGET && rest && rest->kind == XR_XIR_TYPE_NOMINAL &&
        rest->nominal.argument_count == 1 ? xr_hir_type_id(rest->nominal.arguments[0]) : 0;
}

/* How many arguments a call must give: a policy and `createParents` have a
 * default. */
static uint32_t json_required(HirTyper *t, XrHirTextId name, uint32_t count) {
    static const char *const shorter[] = {"parse", "parseWithRest", "decode", "decodeObject", "set"};
    for (size_t i = 0; i < sizeof(shorter) / sizeof(*shorter); ++i)
        if (names(t, name, shorter[i]))
            return count - 1;
    return count;
}

/* A reader of one fixed type can be passed around like any other function. */
static XrHirTypeId json_value(HirTyper *t, XrHirTextId name) {
    const HirJsonFunction *function = json_function(t, name);
    if (!function || function->parameters[1] || json_is_generic(t, name) ||
        (function->parameters[0] != HIR_JSON_STRING && function->parameters[0] != HIR_JSON_VALUE) ||
        function->result == HIR_JSON_MAYBE_ARRAY || function->result == HIR_JSON_MAYBE_OBJECT)
        return 0;
    XrHirTypeId result = json_term(t, (HirJsonTerm)function->result, 0);
    XrHirTypeId error = function->error ? json_type(t, function->error, NULL, 0) : scalar(XR_XIR_NEVER);
    XrXirCallableParameter parameter = {
        .type = xr_hir_type_of(json_term(t, (HirJsonTerm)function->parameters[0], 0)), .mode = XR_PARAM_READ};
    return !result || !error ? 0 : xr_hir_pool_add(t->tree, (XrXirTypeNode){.kind = XR_XIR_TYPE_CALLABLE,
        .element = xr_hir_type_of(error), .result = xr_hir_type_of(result), .parameters = &parameter,
        .parameter_count = 1, .flags = XR_XIR_CALLABLE_ROOT_UNRESOLVED});
}

/* The argument that the function encodes, or zero. */
static XrHirId encoded_argument(HirTyper *t, XrHirId node) {
    const XrHirCall call = HIR_ROWS(CALLS, XrHirCall)[node_at(t, node)->data - 1];
    for (uint32_t i = 1; i < node_at(t, node)->count; ++i) {
        const XrHirTextId label = HIR_ROWS(ARGUMENTS, XrHirArgument)[call.first_argument + i - 1].label;
        if (label ? names(t, label, "value") : i == 1)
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
    const XrHirId value = library == XR_HIR_LIBRARY_JSON_MERGE ? 0 : encoded_argument(t, node);
    const XrHirTypeId place = value ? encoded_place(t, node_at(t, value)->kind) : HIR_FREE;
    if (place != HIR_FREE && !HIR_ROWS(CALLS, XrHirCall)[node_at(t, node)->data - 1].arguments)
        binder.with[0] = place;
    return call_declared(t, node, found, &binder, wanted);
}

static XrHirTypeId call_json(HirTyper *t, XrHirId node, XrHirTextId name, XrHirTypeId wanted) {
    for (size_t i = 0; i < sizeof(json_written) / sizeof(*json_written); ++i)
        if (names(t, name, json_written[i].name))
            return call_json_written(t, node, json_written[i].function, wanted);
    const HirJsonFunction *function = json_function(t, name);
    if (!function) {
        infer_arguments(t, node, 0);
        return 0;
    }
    XrHirTypeId json = scalar(XR_XIR_JSON_VALUE), written[HIR_BINDER_LIMIT];
    uint32_t count = type_arguments(t, HIR_ROWS(CALLS, XrHirCall)[node_at(t, node)->data - 1].arguments, written);
    XrHirTypeId target = count == 1 ? written[0] : json_target(t, (HirJsonTerm)function->result, wanted);
    need_parser(t, name, target);
    HirListed listed = {.count = 0};
    for (; listed.count < 4 && function->parameters[listed.count]; ++listed.count) {
        listed.names[listed.count] = function->labels[listed.count];
        listed.types[listed.count] = json_term(t, (HirJsonTerm)function->parameters[listed.count], target);
    }
    listed.required = json_required(t, name, listed.count);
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
    if (target)
        keep_types(t, node, &(HirBinder){{target}, 1});
    return gives(t, json_term(t, (HirJsonTerm)function->result, target),
        function->error ? json_type(t, function->error, NULL, 0) : scalar(XR_XIR_NEVER));
}
