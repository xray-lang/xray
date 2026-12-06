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

typedef struct SourceJsonRecordDecoder {
    XrXirType strings;
    uint32_t scanner, rest_scanner, rest_materializer;
    uint32_t string_reader, int_reader, float_reader, bool_reader;
    SourceValue unknown;
} SourceJsonRecordDecoder;

typedef struct SourceJsonRecordInput {
    XrXirType type;
    SourceValue text;
    unsigned depth;
    XrHirBodySignature bound;
    SourceValue *rest;
} SourceJsonRecordInput;

static bool source_json_record_field_reader(SourceContext *ctx, AstNode *node,
    const SourceJsonRecordDecoder *decoder, XrXirType type, uint32_t *reader) {
    switch (type) {
    case XR_XIR_STRING: *reader = decoder->string_reader; return true;
    case XR_XIR_I64: *reader = decoder->int_reader; return true;
    case XR_XIR_F64: *reader = decoder->float_reader; return true;
    case XR_XIR_BOOL: *reader = decoder->bool_reader; return true;
    default:
        return source_fail(ctx, node, XR_XIR_UNSUPPORTED, "JSON record field has no admitted typed decoder");
    }
}

typedef struct SourceJsonFieldDecoder {
    XrXirType type;
    uint32_t reader;
} SourceJsonFieldDecoder;

static bool source_json_parse_record_value(SourceContext *ctx, AstNode *node, const SourceJsonRecordDecoder *decoder,
    const SourceJsonRecordInput *input, SourceValue *value) {
    XrXirType type = input->type;
    if (!input->depth)
        return source_fail(ctx, node, XR_XIR_BUDGET, "JSON record decoding schema depth exhausted");
    XrHirNominalShape shape = {0};
    XrHirNominalInfo info = {0};
    if (!source_hir_nominal_shape(ctx, node, type, &shape, &info)) return false;
    SourceValue *fields = info.count ? source_alloc(ctx, info.count, sizeof(*fields)) : NULL;
    XrHirCollectionEntry *entries = info.count ? source_alloc(ctx, info.count, sizeof(*entries)) : NULL;
    SourceJsonFieldDecoder *members = info.count ? source_alloc(ctx, info.count, sizeof(*members)) : NULL;
    if (info.count && (!fields || !entries || !members)) return false;
    for (uint32_t i = 0; i < info.count; ++i) {
        XrHirNominalField field;
        XrXirConstantKey name;
        if (!source_request_poll(ctx, node) || !source_hir_nominal_field(ctx, node, shape, i, &field)) return false;
        members[i] = (SourceJsonFieldDecoder){field.type, UINT32_MAX};
        if (!xr_xir_type_is_struct(&ctx->types, field.type) &&
            !source_json_record_field_reader(ctx, node, decoder, field.type, &members[i].reader)) return false;
        if (!source_collection_key_copy(ctx, (XrXirConstantKey){.kind=XR_XIR_KEY_STRING,.string=field.name}, &name) ||
            !source_string_literal(ctx, node, name.string.bytes, name.string.length, &fields[i])) return false;
        entries[i] = (XrHirCollectionEntry){.value=XR_XIR_STRING};
    }

    XrHirCollectionInput literal = {.kind=XR_HIR_COLLECTION_ARRAY,.expected=decoder->strings,.has_expected=true,
        .entries=entries,.count=info.count};
    SourceValue keys, tokens;
    if (!source_collection_construct(ctx, node, &literal, decoder->strings, fields, info.count, 0, &keys))
        return false;
    SourceValue scan_arguments[] = {input->text, keys, decoder->unknown};
    XrHirBodySignature scan_signature = {0};
    uint32_t scanner = input->rest ? decoder->rest_scanner : decoder->scanner;
    if (!source_json_record_call(ctx, node, scanner, scan_arguments, input->rest ? 2u : 3u,
            &tokens, &scan_signature)) return false;
    if (input->bound.owner) {
        XrXirStatus status = xr_hir_body_json_record_arguments(ctx->typed_body, input->bound, scan_signature, ctx->request);
        if (status != XR_XIR_OK) return source_fail(ctx, node, status, "JSON record scanner lost its bound arguments");
    }

    for (uint32_t i = 0; i < info.count; ++i) {
        SourceValue index, token;
        if (!source_request_poll(ctx, node) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=i}, &index) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_GET,.type=XR_XIR_STRING,
                .args={tokens.id,index.id}}, &token)) return false;
        if (members[i].reader == UINT32_MAX) {
            const SourceJsonRecordInput child = {.type=members[i].type,.text=token,.depth=input->depth - 1};
            if (!source_json_parse_record_value(ctx, node, decoder, &child, &fields[i])) return false;
        } else if (!source_json_record_call(ctx, node, members[i].reader, &token, 1, &fields[i], NULL)) return false;
    }
    if (input->rest) {
        SourceValue first;
        if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,
                .immediate=info.count}, &first)) return false;
        SourceValue materialize[] = {tokens, first};
        if (!source_json_record_call(ctx, node, decoder->rest_materializer, materialize, 2, input->rest, NULL))
            return false;
    }
    return source_hir_nominal_construct(ctx, node, &(SourceNominalEmission){type,0,fields,info.count}, value);
}

static bool source_json_parse_record(SourceContext *ctx, AstNode *node,
    const SourceDirectArguments *call, SourceValue *value) {
    if (call->count != 2) return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON record reader lost its arguments");
    XrXirType strings;
    if (!source_array_element_type(ctx, XR_XIR_STRING, &strings) || !source_native_array_declaration(ctx)) return false;
    const SourceName *reader = source_json_record_reader(ctx, node, strings, call->values[1].type);
    if (!reader) return false;
    SourceJsonRecordDecoder decoder = {.strings=strings,.scanner=reader->index,.unknown=call->values[1],
        .string_reader=ctx->json_parse.string_reader,.int_reader=ctx->json_parse.integer_reader,
        .float_reader=ctx->json_parse.float_reader,.bool_reader=ctx->json_parse.bool_reader};
    const SourceJsonRecordInput input = {.type=call->result,.text=call->values[0],.depth=128,.bound=call->signature};
    return source_json_parse_record_value(ctx, node, &decoder, &input, value);
}
