/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_json_refusal.inc.c - Why a value has no JSON form
 *
 * KEY CONCEPT:
 *   The constraint proof only answers yes or no. This looks for the first part
 *   of a refused type that a reader has to change. It decides nothing.
 */
typedef struct SourceJsonRefusal {
    uint32_t steps; /* parts that can still be looked at */
    bool decoding;
} SourceJsonRefusal;

static SourceName *source_tree_name(SourceContext *ctx, XrHirDefId id);

/* Why a document cannot make an object of the class. */
static const char *source_json_class_refusal(SourceContext *ctx, const XrXirTypeDescription *described) {
    static const char *const reasons[] = {
        [XR_HIR_MAKING_NOT_PLAIN] = "JSON class decoding requires a concrete @derive(JSON) class without a base class",
        [XR_HIR_MAKING_NO_INIT] = "JSON class decoding requires an accessible public explicit constructor",
        [XR_HIR_MAKING_INIT_KIND] =
            "JSON class constructor must take ordinary READ parameters and cannot throw or suspend",
        [XR_HIR_MAKING_NAMES] = "JSON class constructor parameters must match the declared field names",
        [XR_HIR_MAKING_FIELDS] = "JSON class constructor requires exact public fields without declaration defaults",
    };
    /* The program tree numbers the declarations in an order of its own. */
    const SourceName *name = ctx->nominal_sources[described->instance->declaration];
    const XrHirTreeView *tree = &ctx->tree->view;
    uint32_t row = 0;
    while (row < tree->pool->nominals->count && source_tree_name(ctx, tree->nominals[row]) != name) ++row;
    const uint32_t making = row < tree->pool->nominals->count ?
        tree->definitions[tree->nominals[row] - 1].making : XR_HIR_MAKING_UNKNOWN;
    return making < sizeof(reasons) / sizeof(*reasons) ? reasons[making] : NULL;
}

static const char *source_json_refusal(SourceContext *ctx, XrXirType type, SourceJsonRefusal *search) {
    const XrXirTypeNode *node = xr_xir_type_node(&ctx->types, type);
    if (type == XR_XIR_RUNE && search->decoding) return "a rune is written as a string and is read as one";
    if (type == XR_XIR_U64 && !search->decoding) return "no number of a JSON document holds every u64";
    if (xr_xir_type_is_parameter(type)) {
        const uint32_t at = (uint32_t)type - XR_XIR_TYPE_PARAMETER_BASE;
        const XrXirGeneric *own = &ctx->generics[ctx->function];
        return at < own->parameter_count && own->constraints &&
            !(own->constraints[at].markers & (search->decoding ? XR_XIR_CONSTRAINT_JSON_DECODABLE :
                XR_XIR_CONSTRAINT_JSON_ENCODABLE)) ? (search->decoding ?
            "the type parameter needs the bound JSON.Decodable" :
            "the type parameter needs the bound JSON.Encodable") : NULL;
    }
    if (!node || !search->steps) return NULL;
    --search->steps;
    const char *reason = NULL;
    XrXirTypeDescription whole;
    switch (node->kind) {
    case XR_XIR_TYPE_NULLABLE: case XR_XIR_TYPE_ARRAY:
        return source_json_refusal(ctx, node->element, search);
    case XR_XIR_TYPE_SET:
        return search->decoding ? "a Set has no JSON form; decode an Array of its elements" :
            "a Set has no JSON form; encode an Array of its elements";
    case XR_XIR_TYPE_MAP:
        return node->element != XR_XIR_STRING ?
            "the keys of a JSON object are strings" : source_json_refusal(ctx, node->result, search);
    case XR_XIR_TYPE_TUPLE: case XR_XIR_TYPE_DATA_UNION:
        if (search->decoding) return "a document does not say which type of a tuple or a union it holds";
        for (uint32_t i = 0; !reason && i < node->parameter_count; ++i)
            reason = source_json_refusal(ctx, node->parameters[i].type, search);
        return reason;
    case XR_XIR_TYPE_CALLABLE:
        return "a function has no JSON form";
    case XR_XIR_TYPE_NOMINAL:
        break;
    default:
        return NULL;
    }
    if (xr_xir_compile_type_description(&ctx->compile, &ctx->types, type, &whole) != XR_XIR_OK) return NULL;
    const uint32_t flags = whole.definition ? whole.definition->flags : whole.identity->flags;
    if (whole.nominal_kind == XR_XIR_NOMINAL_ENUM)
        return whole.field_count ? "an enum with payloads has no JSON form" : NULL;
    if (whole.nominal_kind == XR_XIR_NOMINAL_CLASS && !(flags & XR_XIR_NOMINAL_DERIVE_JSON))
        return search->decoding ? "JSON class decoding requires a concrete @derive(JSON) class without a base class" :
            "JSON encoding of a class requires @derive(JSON)";
    if (search->decoding) {
        if (whole.nominal_kind == XR_XIR_NOMINAL_CLASS && !(flags & XR_XIR_NOMINAL_JSON_DECODABLE))
            return source_json_class_refusal(ctx, &whole);
        if (whole.nominal_kind == XR_XIR_NOMINAL_STRUCT && flags & XR_XIR_NOMINAL_MODULE_LITERAL)
            return "JSON decoding does not run the constructor of a struct";
    }
    for (uint32_t i = 0; !reason && i < whole.field_count; ++i) {
        XrXirFieldDescription field;
        if (xr_xir_compile_description_field(&ctx->compile, &whole, i, &field) != XR_XIR_OK) return NULL;
        const XirJsonFieldAccess access = xir_json_encoding_field(search->decoding ? 0 : flags, field.flags);
        if (access == XIR_JSON_FIELD_DENY)
            reason = search->decoding ? "JSON decoding does not write private fields" :
                "JSON encoding of private fields requires @derive(JSON)";
        else if (access == XIR_JSON_FIELD_INCLUDE && field.resolved)
            reason = source_json_refusal(ctx, field.type, search);
    }
    /* A field whose type the arguments decide is refused for one of them. */
    for (uint32_t i = 0; !reason && i < whole.instance->argument_count; ++i)
        reason = source_json_refusal(ctx, whole.instance->arguments[i], search);
    return reason;
}

static bool source_obligation_holds(SourceContext *ctx, const XrXirProofContext *proof, XrXirType type, uint32_t markers);
static bool source_obligation_use_holds(SourceContext *ctx, const XrXirProofContext *proof, XrXirType type);
static bool source_obligation_message(SourceContext *ctx, const XrXirProofContext *proof, XrXirType type,
    uint32_t markers, const char *lead, char *message, size_t capacity);
#define SOURCE_ARGUMENT_REFUSED "E0358: this type argument does not satisfy the constraint of its parameter"
/* The type argument in this place is not one that the declaration takes. */
static bool source_constraint_failure(SourceContext *ctx, SourceNode *node, XrXirDeclarationContext callee,
    uint32_t parameter, XrXirType type, XrXirStatus status) {
    static const char refused[] = SOURCE_ARGUMENT_REFUSED;
    const XrXirConstraint *constraints = callee.kind == XR_XIR_CONTEXT_FUNCTION ?
        ctx->generics[callee.declaration].constraints : callee.kind == XR_XIR_CONTEXT_NOMINAL ?
        ctx->nominals.declarations[callee.declaration].constraints : callee.kind == XR_XIR_CONTEXT_INTERFACE_METHOD ?
        ctx->interfaces.declarations[callee.declaration].methods[callee.member].constraints : NULL;
    const uint32_t markers = constraints ? constraints[parameter].markers : 0;
    SourceJsonRefusal search = {256, !(markers & XR_XIR_CONSTRAINT_JSON_ENCODABLE)};
    XrXirDeclarations declarations;
    XrXirModule view = source_module_view(ctx, &declarations);
    XrXirProofContext proof = {&view, {XR_XIR_CONTEXT_FUNCTION, ctx->function, 0}};
    char text[sizeof(ctx->diagnostic.message)];
    if (markers & XR_XIR_CONSTRAINT_CLASS && !source_obligation_holds(ctx, &proof, type, XR_XIR_CONSTRAINT_CLASS) &&
        source_obligation_message(ctx, &proof, type, XR_XIR_CONSTRAINT_CLASS, refused, text, sizeof(text)))
        return source_fail(ctx, node, status, text);
    /* The argument can be a type that this function may not write at all. */
    const bool copies = !(markers & XR_XIR_CONSTRAINT_COPYABLE) ||
        source_obligation_holds(ctx, &proof, type, XR_XIR_CONSTRAINT_COPYABLE);
    if ((!copies && source_obligation_message(ctx, &proof, type, XR_XIR_CONSTRAINT_COPYABLE, refused, text, sizeof(text))) ||
        (copies && !source_obligation_use_holds(ctx, &proof, type) &&
            source_obligation_message(ctx, &proof, type, 0, NULL, text, sizeof(text))))
        return source_fail(ctx, node, status, text);
    if (status == XR_XIR_BAD_TYPE && (markers & XR_XIR_CONSTRAINT_HASHABLE) &&
        callee.kind == XR_XIR_CONTEXT_FUNCTION && ctx->bodies[callee.declaration].node &&
        source_item(ctx, ctx->bodies[callee.declaration].node) == XR_HIR_DEF_FUNCTION &&
        (source_definition(ctx, ctx->bodies[callee.declaration].node)->flags & XR_HIR_DEF_HASH_FIELDS) &&
        !source_obligation_holds(ctx, &proof, type, XR_XIR_CONSTRAINT_HASHABLE)) {
        SourceNode *callee_node = source_is_call(ctx, node) ? source_call_expr_form(ctx, node).callee : node;
        SourceNode *site = source_is_member(ctx, callee_node) ? source_member_access_form(ctx, callee_node).object : node;
        return source_fail_types(ctx, site, status, SOURCE_ARGUMENT_REFUSED ". This call requires 'Hashable'",
            type, NULL, type);
    }
    if (status == XR_XIR_BAD_TYPE && (markers & XR_XIR_CONSTRAINT_COMPARABLE) &&
        !source_obligation_holds(ctx, &proof, type, XR_XIR_CONSTRAINT_COMPARABLE))
        return source_fail_types(ctx, node, status, SOURCE_ARGUMENT_REFUSED ". This comparison requires 'Comparable'",
            type, NULL, type);
    if (status == XR_XIR_BAD_TYPE && (source_is(node, XR_HIR_NODE_BINARY) || source_is(node, XR_HIR_NODE_UNARY)) &&
        node->row.operator_call && (markers & XR_XIR_CONSTRAINT_EQUAL) &&
        !source_obligation_holds(ctx, &proof, type, XR_XIR_CONSTRAINT_EQUAL)) {
        const bool comparison = source_operator(node) >= XR_HIR_EQUAL && source_operator(node) <= XR_HIR_GREATER_EQUAL;
        return source_fail_types(ctx, node, status, comparison ? SOURCE_ARGUMENT_REFUSED ". This comparison requires 'Equal'" :
            SOURCE_ARGUMENT_REFUSED ". This operator requires 'Equal'", type, NULL, type);
    }
    const char *reason = markers & (XR_XIR_CONSTRAINT_JSON_ENCODABLE | XR_XIR_CONSTRAINT_JSON_DECODABLE) ?
        source_json_refusal(ctx, type, &search) : NULL;
    if (!reason) return source_fail(ctx, node, status, refused);
    char message[192];
    source_format(ctx, message, sizeof(message), "%s: %s", refused, reason);
    return source_fail(ctx, node, status, message);
}
