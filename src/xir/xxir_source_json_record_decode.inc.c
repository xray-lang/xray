/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Match exact JSON arms and construct concrete records through ordinary HIR. */
typedef struct SourceJsonDecodeEdge {
    struct SourceJsonDecodeEdge *next;
    uint32_t branch;
} SourceJsonDecodeEdge;

typedef struct SourceJsonDecodeRecord {
    XrXirType object;
    SourceValue reject;
    bool explicit_policy;
    SourceJsonDecodeEdge *failures;
} SourceJsonDecodeRecord;

static bool source_json_decode_test(SourceContext *ctx, SourceValue condition, SourceJsonDecodeRecord *decode) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (!body->block_count && !begin_block(ctx)) return false;
    SourceJsonDecodeEdge *edge = source_alloc(ctx, 1, sizeof(*edge));
    if (!edge) return false;
    *edge = (SourceJsonDecodeEdge){decode->failures,body->count};
    decode->failures = edge;
    return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_BRANCH,.type=XR_XIR_UNIT,
        .args={condition.id},.targets={body->block_count,0}}, NULL) && begin_block(ctx);
}

static bool source_json_decode_count(SourceContext *ctx, SourceJsonDecodeRecord *decode,
    SourceValue object, uint32_t count) {
    SourceGuard strict;
    if (decode->explicit_policy && !source_guard_open(ctx, decode->reject, false, &strict)) return false;
    SourceValue length, expected, equal;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_HASH_LEN,.type=XR_XIR_I64,
            .args={object.id}}, &length) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=count}, &expected) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_EQ_INT,.type=XR_XIR_BOOL,
            .args={length.id,expected.id}}, &equal) ||
        !source_json_decode_test(ctx, equal, decode)) return false;
    return !decode->explicit_policy || source_guard_close(ctx, &strict);
}

static bool source_json_decode_value(SourceContext *ctx, AstNode *node, SourceJsonDecodeRecord *decode,
    XrXirType type, SourceValue input, unsigned depth, SourceValue *output);

static bool source_json_decode_fields(SourceContext *ctx, AstNode *node, SourceJsonDecodeRecord *decode,
    XrXirType type, SourceValue object, unsigned depth, SourceValue *output) {
    XrHirNominalShape shape = {0};
    XrHirNominalInfo info = {0};
    if (!source_hir_nominal_shape(ctx, node, type, &shape, &info) ||
        !source_json_decode_count(ctx, decode, object, info.count)) return false;
    SourceValue *fields = info.count ? source_alloc(ctx, info.count, sizeof(*fields)) : NULL;
    if (info.count && !fields) return false;
    for (uint32_t i = 0; i < info.count; ++i) {
        XrHirNominalField field;
        XrXirConstantKey name;
        SourceValue key, present, member;
        if (!source_request_poll(ctx, node) || !source_hir_nominal_field(ctx, node, shape, i, &field) ||
            !source_collection_key_copy(ctx, (XrXirConstantKey){.kind=XR_XIR_KEY_STRING,.string=field.name}, &name) ||
            !source_string_literal(ctx, node, name.string.bytes, name.string.length, &key) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_HASH_CONTAINS,.type=XR_XIR_BOOL,
                .args={object.id,key.id}}, &present) ||
            !source_json_decode_test(ctx, present, decode) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_MAP_INDEX,.type=XR_XIR_JSON_VALUE,
                .args={object.id,key.id}}, &member) ||
            !source_json_decode_value(ctx, node, decode, field.type, member, depth - 1, &fields[i]))
            return false;
    }
    return source_hir_nominal_construct(ctx, node, &(SourceNominalEmission){type,0,fields,info.count}, output);
}

static bool source_json_decode_value(SourceContext *ctx, AstNode *node, SourceJsonDecodeRecord *decode,
    XrXirType type, SourceValue input, unsigned depth, SourceValue *output) {
    if (!depth) return source_fail(ctx, node, XR_XIR_BUDGET, "JSON record decoding schema depth exhausted");
    if (type == XR_XIR_JSON_VALUE || xr_xir_type_is_array(&ctx->types, type))
        return source_fail(ctx, node, XR_XIR_UNSUPPORTED, "JSON record field has no admitted value decoder");
    const bool record = xr_xir_type_is_struct(&ctx->types, type);
    const XrXirType payload = record ? decode->object : type;
    const XrXirJsonArm arm = xr_xir_json_inject_arm(&ctx->types, payload);
    if (arm == XR_XIR_JSON_ARM_COUNT)
        return source_fail(ctx, node, XR_XIR_UNSUPPORTED, "JSON record field has no admitted value decoder");
    SourceValue matches, value;
    if (!source_json_test_arm(ctx, input, arm, &matches) ||
        !source_json_decode_test(ctx, matches, decode) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ENUM_GET,.type=payload,
            .args={input.id},.immediate=arm}, &value)) return false;
    if (record) return source_json_decode_fields(ctx, node, decode, type, value, depth, output);
    *output = value;
    return true;
}

static bool source_json_decode_record(SourceContext *ctx, AstNode *node, XrXirType type, SourceValue input,
    const SourceValue *policy, SourceValue *output) {
    XrXirDeclarations declarations;
    XrXirModule module = source_module_view(ctx, &declarations);
    XrXirProofContext proof = {&module,{XR_XIR_CONTEXT_FUNCTION,ctx->function,0}};
    XrXirStatus eligible = xr_xir_compile_type_markers_prove(&ctx->compile, &proof, type,
        XR_XIR_CONSTRAINT_JSON_DECODABLE);
    if (eligible != XR_XIR_OK)
        return source_fail(ctx, node, eligible, "JSON record does not satisfy JSON.Decodable");
    SourceJsonDecodeRecord decode = {0};
    XrXirType optional;
    if (!source_json_object_type(ctx, &decode.object) || !source_nullable_type(ctx, type, &optional) ||
        !source_json_carrier(ctx, node, &input)) return false;
    if (policy) {
        /* The governed UnknownFields enum assigns Reject ordinal zero. */
        SourceValue tag, reject;
        decode.explicit_policy = true;
        if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ENUM_TAG,.type=XR_XIR_I64,
                .args={policy->id}}, &tag) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64}, &reject) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_EQ_INT,.type=XR_XIR_BOOL,
                .args={tag.id,reject.id}}, &decode.reject)) return false;
    }
    SourceValue record, present, missing;
    if (!source_json_decode_value(ctx, node, &decode, type, input, 128, &record) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_SOME,.type=optional,
            .args={record.id}}, &present)) return false;
    SourceFunction *body = &ctx->bodies[ctx->function];
    uint32_t present_block = body->current_block.identity, present_jump = body->count;
    uint32_t missing_block = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT}, NULL) ||
        !begin_block(ctx) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_NONE,.type=optional}, &missing))
        return false;
    uint32_t missing_jump = body->count, join = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT}, NULL) || !begin_block(ctx))
        return false;
    for (SourceJsonDecodeEdge *edge = decode.failures; edge; edge = edge->next) {
        if (!source_request_poll(ctx, node)) return false;
        body->recipes[edge->branch].instruction.targets[1] = missing_block;
    }
    body->recipes[present_jump].instruction.targets[0] = join;
    body->recipes[missing_jump].instruction.targets[0] = join;
    SourceValue inputs[] = {{.type=XR_XIR_UNIT,.id=present_block}, present,
        {.type=XR_XIR_UNIT,.id=missing_block}, missing};
    return source_recipe_group(ctx, (XrXirInstruction){.op=XR_XIR_PHI,.type=optional}, inputs, 4, output);
}

static SourceName *source_json_record_match_reader(SourceContext *ctx, AstNode *node, XrXirType error) {
    SourceName *check = source_json_declaration(ctx, ctx->json_require_module, "jsonRequireRecordMatch");
    if (check && check->kind == SOURCE_FUNCTION && source_declaration_exported(ctx, check)) {
        const uint32_t index = check->index;
        const XrXirFunction *function = &ctx->functions[index];
        const XrXirDefaultBinding *defaulted = NULL;
        if (function->parameter_count == 1 && function->parameters[0] == XR_XIR_BOOL &&
            function->result == XR_XIR_UNIT && function->error_type == error &&
            !function->consume_parameter_count && !function->escaping_parameter_count &&
            !ctx->generics[index].parameter_count &&
            !(ctx->identities[index].promises & (XR_XIR_FUNCTION_GENERATOR | XR_XIR_FUNCTION_REST))) {
            if (!source_default_binding_get(ctx, node, index, 0, &defaulted)) return NULL;
            if (!defaulted) return check;
        }
    }
    source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON.require needs its exported record match check");
    return NULL;
}

static bool source_json_require_record(SourceContext *ctx, AstNode *node, XrXirType target, XrXirType error,
    SourceName *reader, SourceValue *value) {
    SourceName *check = source_json_record_match_reader(ctx, node, error);
    SourceValue raw, decoded, matched, result;
    if (!check || !source_function_call(ctx, node, reader, reader, (SourceExpectedType){0}, &raw) ||
        !source_json_decode_record(ctx, node, target, raw, NULL, &decoded) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_IS_SOME,.type=XR_XIR_BOOL,
            .args={decoded.id}}, &matched) ||
        !source_json_record_call(ctx, node, check->index, &matched, 1, &result, NULL)) return false;
    return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_UNWRAP,.type=target,
        .args={decoded.id}}, value);
}
