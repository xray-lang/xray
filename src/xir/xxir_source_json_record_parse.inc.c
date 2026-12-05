/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Concrete struct decoders use ordinary field construction after checked token readers. */
static SourceName *source_json_record_reader(SourceContext *ctx, AstNode *node, XrXirType strings,
    XrXirType unknown) {
    SourceName *target = source_json_declaration(ctx, ctx->json_parse_module, "jsonParseRecordTokens");
    if (target && target->kind == SOURCE_FUNCTION && source_declaration_exported(ctx, target)) {
        const XrXirFunction *reader = &ctx->functions[target->index];
        const XrXirFunction *declaration = &ctx->functions[ctx->json_parse.caller];
        if (reader->parameter_count == 3 && reader->parameters[0] == XR_XIR_STRING &&
            reader->parameters[1] == strings && reader->parameters[2] == unknown && reader->result == strings &&
            reader->error_type == declaration->error_type && !reader->consume_parameter_count &&
            !reader->escaping_parameter_count && !ctx->generics[target->index].parameter_count &&
            !(ctx->identities[target->index].promises & (XR_XIR_FUNCTION_GENERATOR | XR_XIR_FUNCTION_REST)))
            return target;
    }
    source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON.parse requires its exported record scanner");
    return NULL;
}

static bool source_json_record_field_reader(SourceContext *ctx, AstNode *node, XrXirType type, uint32_t *reader) {
    switch (type) {
    case XR_XIR_STRING: *reader = ctx->json_parse.string_reader; return true;
    case XR_XIR_I64: *reader = ctx->json_parse.integer_reader; return true;
    case XR_XIR_F64: *reader = ctx->json_parse.float_reader; return true;
    case XR_XIR_BOOL: *reader = ctx->json_parse.bool_reader; return true;
    default:
        return source_fail(ctx, node, XR_XIR_UNSUPPORTED, "JSON record field has no admitted typed decoder");
    }
}

static bool source_json_record_call(SourceContext *ctx, AstNode *node, uint32_t function,
    SourceValue *arguments, uint32_t count, SourceValue *value, XrHirBodySignature *signature) {
    const XrXirFunction declaration = ctx->functions[function];
    SourceCallPlan plan = {.family=SOURCE_CALL_FUNCTION,.function_parameters=declaration.parameters,
        .result=declaration.result,.values=arguments};
    plan.declaration.function = function;
    if (!source_hir_call_prepare(ctx, node, &plan, count)) return false;
    for (uint32_t p = 0; p < count; ++p) {
        XrHirCallUseInput access = {.kind=XR_HIR_CALL_ACCESS,.formal=p,.argument=p,.access=XR_CALL_ARG_PLAIN};
        if (!source_hir_call_use(ctx, node, &plan, access, NULL, NULL)) return false;
    }
    if (!source_hir_call_commit(ctx, node, &plan, arguments, count, count) ||
        !source_hir_call_group(ctx, plan.signature, (XrXirInstruction){.op=XR_XIR_CALL,
            .type=declaration.result,.immediate=function}, arguments, value)) return false;
    if (signature) *signature = plan.signature;
    return true;
}

static bool source_json_parse_record(SourceContext *ctx, AstNode *node,
    const SourceDirectArguments *call, SourceValue *value) {
    XrHirNominalShape shape = {0};
    XrHirNominalInfo info = {0};
    if (call->count != 2) return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON record reader lost its arguments");
    if (!source_hir_nominal_shape(ctx, node, call->result, &shape, &info)) return false;

    XrXirType strings;
    if (!source_array_element_type(ctx, XR_XIR_STRING, &strings) || !source_native_array_declaration(ctx)) return false;
    const SourceName *reader = source_json_record_reader(ctx, node, strings, call->values[1].type);
    if (!reader) return false;
    SourceValue *fields = info.count ? source_alloc(ctx, info.count, sizeof(*fields)) : NULL;
    XrHirCollectionEntry *entries = info.count ? source_alloc(ctx, info.count, sizeof(*entries)) : NULL;
    uint32_t *readers = info.count ? source_alloc(ctx, info.count, sizeof(*readers)) : NULL;
    if (info.count && (!fields || !entries || !readers)) return false;
    for (uint32_t i = 0; i < info.count; ++i) {
        XrHirNominalField field;
        XrXirConstantKey name;
        if (!source_request_poll(ctx, node) || !source_hir_nominal_field(ctx, node, shape, i, &field) ||
            !source_json_record_field_reader(ctx, node, field.type, &readers[i]) ||
            !source_collection_key_copy(ctx, (XrXirConstantKey){.kind=XR_XIR_KEY_STRING,.string=field.name}, &name) ||
            !source_string_literal(ctx, node, name.string.bytes, name.string.length, &fields[i])) return false;
        entries[i] = (XrHirCollectionEntry){.value=XR_XIR_STRING};
    }

    XrHirCollectionInput literal = {.kind=XR_HIR_COLLECTION_ARRAY,.expected=strings,.has_expected=true,
        .entries=entries,.count=info.count};
    SourceValue keys, tokens;
    if (!source_collection_construct(ctx, node, &literal, strings, fields, info.count, 0, &keys))
        return false;
    SourceValue scan_arguments[] = {call->values[0], keys, call->values[1]};
    XrHirBodySignature scan_signature = {0};
    if (!source_json_record_call(ctx, node, reader->index, scan_arguments, 3, &tokens, &scan_signature)) return false;
    XrXirStatus status = xr_hir_body_json_record_arguments(ctx->typed_body, call->signature, scan_signature, ctx->request);
    if (status != XR_XIR_OK) return source_fail(ctx, node, status, "JSON record scanner lost its bound arguments");

    for (uint32_t i = 0; i < info.count; ++i) {
        SourceValue index, token;
        if (!source_request_poll(ctx, node) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=i}, &index) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_GET,.type=XR_XIR_STRING,
                .args={tokens.id,index.id}}, &token) ||
            !source_json_record_call(ctx, node, readers[i], &token, 1, &fields[i], NULL)) return false;
    }
    return source_hir_nominal_construct(ctx, node, &(SourceNominalEmission){call->result,0,fields,info.count}, value);
}
