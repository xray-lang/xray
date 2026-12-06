/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Bind direct JSON class decoding to an ordinary explicit constructor. */
typedef struct SourceJsonDecodeClass {
    XrXirType type;
    uint32_t constructor;
    const uint32_t *parameters;
} SourceJsonDecodeClass;

struct SourceJsonClassSchema {
    struct SourceJsonClassSchema *next;
    SourceJsonDecodeClass plan;
};

typedef struct SourceJsonPendingRecord {
    XrXirType type;
    uint32_t count;
    SourceValue *fields;
    struct SourceJsonPendingRecord **children;
    const SourceJsonDecodeClass *class_plan;
    const uint32_t *defaults;
} SourceJsonPendingRecord;

typedef struct SourceJsonClassReceiver {
    SourceContext *ctx;
    AstNode *node;
    const XrXirProofContext *proof;
    SourceJsonClassSchema *classes;
} SourceJsonClassReceiver;

static bool source_initialization_prepare(SourceContext *, uint32_t);

/* A closed class has no ordinary generic Decodable witness. Its source parse
 * expansion can share the real scalar default only when the verified body is
 * the context-independent public UnknownFields.Reject value. */
static bool source_json_class_parse_default(SourceContext *ctx, AstNode *node, uint32_t parser) {
    const XrXirDefaultBinding *binding = NULL;
    if (!source_default_binding_get(ctx, node, parser, 1, &binding)) return false;
    if (!binding || binding->function >= ctx->function_count)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON class parser lost its policy default");
    uint32_t helper = binding->function;
    if (!ctx->bodies[helper].checked_library && !source_initialization_prepare(ctx, helper)) return false;
    const XrXirFunction *declaration = &ctx->functions[parser];
    const XrXirFunction *function = &ctx->functions[helper];
    if (function->parameter_count || declaration->parameter_count != 2 ||
        function->result != declaration->parameters[1] || function->block_count != 1 ||
        !function->blocks || function->blocks[0].first || function->blocks[0].count != 2 ||
        function->instruction_count != 2 || !function->instructions || function->operand_count)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON class parser requires its constant Reject default");
    const XrXirInstruction *code = function->instructions;
    if (code[0].op != XR_XIR_ENUM_NEW || code[0].type != function->result || code[0].immediate ||
        code[0].args[0] || code[0].args[1] || code[1].op != XR_XIR_RETURN ||
        code[1].type != XR_XIR_UNIT || code[1].args[0] || code[1].args[1])
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON class parser requires its constant Reject default");
    return true;
}

static bool source_json_receive_constructor(SourceContext *ctx, AstNode *node, XrXirType type,
    const XrXirProofContext *proof, SourceJsonDecodeClass *plan) {
    XrHirNominalShape shape = {0};
    XrHirNominalInfo info = {0};
    XrXirStatus visibility = xr_xir_compile_type_access(&ctx->compile, proof->module, ctx->function, type);
    if (visibility != XR_XIR_OK)
        return source_fail(ctx, node, visibility, "JSON class decoding requires an accessible nominal type");
    if (!source_hir_nominal_shape(ctx, node, type, &shape, &info)) return false;
    const XrXirNominalDeclaration *declaration = &ctx->nominals.declarations[info.declaration];
    if (!(info.flags & XR_XIR_NOMINAL_DERIVE_JSON) || info.kind != XR_XIR_NOMINAL_CLASS ||
        info.argument_count || declaration->parameter_count || declaration->parent || declaration->native.native_id)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON class decoding requires a concrete @derive(JSON) class without a base class");
    const XrHirNominalDefaults defaults = source_hir_nominal_defaults(ctx, info.declaration);
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    uint32_t index = defaults.constructor;
    if (!index || index >= ctx->function_count)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON class decoding requires an explicit constructor");
    const XrXirFunction function = ctx->functions[index];
    const XrXirFunctionIdentity identity = ctx->identities[index];
    if (identity.nominal_owner != info.declaration + 1 || identity.module != info.module ||
        identity.method_kind != XR_XIR_CONSTRUCTOR || identity.member_access != XR_XIR_MEMBER_PUBLIC ||
        (info.module != ctx->module && !identity.exported) ||
        function.name_length != 4 || !source_span_same(ctx, node, function.name, "init", 4))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON class decoding requires an accessible public explicit constructor");
    if (function.result != type || function.error_type != XR_XIR_NEVER ||
        function.consume_parameter_count || function.escaping_parameter_count ||
        ctx->generics[index].parameter_count || !(identity.promises & XR_XIR_FUNCTION_NO_SUSPEND) ||
        (identity.promises & (XR_XIR_FUNCTION_GENERATOR | XR_XIR_FUNCTION_REST)))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON class constructor must take ordinary READ parameters and cannot throw or suspend");
    if (function.parameter_count != info.count || (info.count && !function.parameters) ||
        defaults.count != info.count || (info.count && !defaults.fields))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON class constructor parameters must match the declared fields");

    XrHirSignatureInput signature = {.family=XR_HIR_CALL_CONSTRUCTOR,.function=index,.count=info.count};
    XrHirCallDeclarationNames names = {0};
    XrXirStatus status = source_hir_call_names(ctx, &signature, &names);
    if (status != XR_XIR_OK)
        return source_fail(ctx, node, status, "JSON class decoding requires the declared constructor parameter names");
    if (names.count != info.count || (info.count && !names.parameters))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON class decoding requires the declared constructor parameter names");
    /* One-to-one mapping from declaration field order to constructor order.
     * The name receiver supplies the same authority for source and Checked imports. */
    uint32_t *parameters = info.count ? source_alloc(ctx, info.count, sizeof(*parameters)) : NULL;
    if (info.count && !parameters) return false;
    for (uint32_t p = 0; p < info.count; ++p) {
        uint32_t field;
        const char *reason = NULL;
        XrHirNominalField member;
        const XrXirDefaultBinding *binding = NULL;
        if (!source_request_poll(ctx, node)) return false;
        status = xr_hir_body_nominal_find(ctx->typed_body, shape, names.parameters[p], ctx->request, &field, &reason);
        if (status != XR_XIR_OK)
            return source_fail(ctx, node, status, "JSON class constructor parameters must match the declared field names");
        if (field >= info.count)
            return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON class constructor field is outside its exact nominal shape");
        if (!source_hir_nominal_field(ctx, node, shape, field, &member) ||
            !source_default_binding_get(ctx, node, index, p, &binding)) return false;
        if (parameters[field] || function.parameters[p] != member.type || binding || defaults.fields[field] ||
            (member.flags & (XR_XIR_FIELD_PRIVATE | XR_XIR_FIELD_PROTECTED)))
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON class constructor requires exact public fields without declaration defaults");
        parameters[field] = p + 1;
    }
    *plan = (SourceJsonDecodeClass){type,index,parameters};
    return true;
}

static XrXirStatus source_json_receive_class(void *owner, XrXirType type) {
    SourceJsonClassReceiver *receiver = owner;
    SourceContext *ctx = receiver->ctx;
    XrXirTypes types = ctx->types;
    SourceJsonClassSchema *schema = source_alloc(ctx, 1, sizeof(*schema));
    if (!schema || !source_json_receive_constructor(ctx, receiver->node, type, receiver->proof, &schema->plan))
        return ctx->diagnostic.status;
    if (types.nodes != ctx->types.nodes || types.count != ctx->types.count ||
        types.nominals != ctx->types.nominals) {
        source_fail(ctx, receiver->node, XR_XIR_BAD_STRUCTURE, "JSON class schema changed its proof type domain");
        return XR_XIR_BAD_STRUCTURE;
    }
    schema->next = receiver->classes;
    receiver->classes = schema;
    return XR_XIR_OK;
}

static bool source_json_concrete_schema(SourceContext *ctx, AstNode *node, XrXirType type,
    const XrXirProofContext *proof, SourceJsonClassSchema **classes) {
    SourceJsonClassReceiver receiver = {.ctx=ctx,.node=node,.proof=proof};
    XrXirStatus status = xir_compile_json_source_schema(&ctx->compile, proof, type,
        source_json_receive_class, &receiver, ctx->request);
    if (status != XR_XIR_OK)
        return source_fail(ctx, node, status, "JSON record does not satisfy JSON.Decodable");
    *classes = receiver.classes;
    return true;
}

static const SourceJsonDecodeClass *source_json_find_class(const SourceJsonClassSchema *classes, XrXirType type) {
    for (const SourceJsonClassSchema *schema = classes; schema; schema = schema->next)
        if (schema->plan.type == type) return &schema->plan;
    return NULL;
}

static bool source_json_decode_class_call(SourceContext *ctx, AstNode *node, SourceJsonDecodeClass plan,
    const SourceValue *fields, uint32_t count, SourceValue *output) {
    SourceValue *arguments = count ? source_alloc(ctx, count, sizeof(*arguments)) : NULL;
    if (count && !arguments) return false;
    SourceCallPlan call = {.family=SOURCE_CALL_CONSTRUCTOR,.declaration={.function=plan.constructor},
        .function_parameters=ctx->functions[plan.constructor].parameters};
    if (!source_hir_call_prepare(ctx, node, &call, count)) return false;
    for (uint32_t f = 0; f < count; ++f) {
        uint32_t parameter = plan.parameters[f] - 1;
        XrHirCallUseInput access = {.kind=XR_HIR_CALL_ACCESS,.formal=parameter,.argument=parameter,.access=XR_CALL_ARG_PLAIN};
        arguments[parameter] = fields[f];
        if (!source_request_poll(ctx, node) || !source_hir_call_use(ctx, node, &call, access, NULL, NULL))
            return false;
    }
    return source_constructor_emit(ctx, node,
        &(SourceConstructorEmission){plan.type,plan.constructor,count,arguments,call.signature}, output);
}

static bool source_json_decode_default_member(SourceContext *, AstNode *, XrXirType, uint32_t, SourceValue *);

/* Only the input's success block may turn staged fields into class instances. */
static bool source_json_finish_record(SourceContext *ctx, AstNode *node,
    const SourceJsonPendingRecord *record, SourceValue *output) {
    for (uint32_t f = 0; f < record->count; ++f) {
        if (!source_request_poll(ctx, node)) return false;
        if (record->children[f] && !source_json_finish_record(ctx, node, record->children[f], &record->fields[f]))
            return false;
    }
    for (uint32_t f = 0; record->defaults && f < record->count; ++f) {
        if (!source_request_poll(ctx, node) ||
            (record->defaults[f] && !source_json_decode_default_member(ctx, node, record->type, f, &record->fields[f])))
            return false;
    }
    if (record->class_plan)
        return source_json_decode_class_call(ctx, node, *record->class_plan, record->fields, record->count, output);
    return source_hir_nominal_construct(ctx, node,
        &(SourceNominalEmission){record->type,0,record->fields,record->count}, output);
}
