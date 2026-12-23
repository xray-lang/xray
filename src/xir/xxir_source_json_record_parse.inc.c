/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Concrete nominal decoders construct through ordinary HIR after checked token readers. */
static const SourceName *source_json_record_array_scanner(SourceContext *, SourceNode *, XrXirType strings);
typedef struct SourceJsonNestedArrayReader {
    uint32_t scanner, scalar;
    XrXirType leaf;
    SourceValue bytes, index;
    bool indexed;
} SourceJsonNestedArrayReader;

static bool source_json_parse_nested_rows(SourceContext *, SourceNode *, SourceValue token, XrXirType type,
    const SourceJsonNestedArrayReader *, XrXirTypedBodySignature bound, unsigned depth, SourceValue *);

static SourceName *source_json_record_reader(SourceContext *ctx, SourceNode *node, XrXirType strings,
    XrXirType flags, XrXirType unknown) {
    XrXirDeclarations declarations;
    (void)source_module_view(ctx, &declarations);
    uint32_t owner = ctx->json_parse_module - 1;
    SourceName *target = ctx->json_parse_module && xr_xir_module_imports(&declarations, ctx->module, owner) ?
        find_name(ctx, ctx->names[owner], "jsonParseRecordTokens") : NULL;
    if (target && target->kind == SOURCE_FUNCTION && source_declaration_exported(ctx, target)) {
        const XrXirFunction *reader = &ctx->functions[target->index];
        const XrXirFunction *declaration = &ctx->functions[ctx->json_parse.caller];
        if (reader->parameter_count == 4 && reader->parameters[0] == XR_XIR_STRING &&
            reader->parameters[1] == strings && reader->parameters[2] == flags &&
            reader->parameters[3] == unknown && reader->result == strings &&
            reader->error_type == declaration->error_type && !reader->consume_parameter_count &&
            !reader->escaping_parameter_count && !ctx->generics[target->index].parameter_count &&
            !(ctx->identities[target->index].promises & (XR_XIR_FUNCTION_GENERATOR | XR_XIR_FUNCTION_REST)))
            return target;
    }
    source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON.parse requires its exported record scanner");
    return NULL;
}

static bool source_json_record_call(SourceContext *ctx, SourceNode *node, uint32_t function,
    SourceValue *arguments, uint32_t count, SourceValue *value, XrXirTypedBodySignature *signature) {
    const XrXirFunction declaration = ctx->functions[function];
    SourceCallPlan plan = {.family=SOURCE_CALL_FUNCTION,.function_parameters=declaration.parameters,
        .result=declaration.result,.values=arguments};
    plan.declaration.function = function;
    if (!source_hir_call_prepare(ctx, node, &plan, count)) return false;
    for (uint32_t p = 0; p < count; ++p) {
        XrXirTypedCallUseInput access = {.kind=XR_XIR_TYPED_CALL_ACCESS,.formal=p,.argument=p,.access=XR_CALL_ARG_PLAIN};
        if (!source_hir_call_use(ctx, node, &plan, access, NULL, NULL)) return false;
    }
    if (!source_hir_call_commit(ctx, node, &plan, arguments, count, count) ||
        !source_hir_call_group(ctx, plan.signature, (XrXirInstruction){.op=XR_XIR_CALL,
            .type=declaration.result,.immediate=function}, arguments, value)) return false;
    if (signature) *signature = plan.signature;
    return true;
}

typedef struct SourceJsonRestReader {
    const char *name;
    XrXirType parameters[6];
    uint32_t count;
    XrXirType result;
    uint32_t *selected;
} SourceJsonRestReader;

static bool source_json_rest_reader(SourceContext *ctx, SourceNode *node, const SourceJsonRestReader *recipe) {
    SourceName *target = source_json_declaration(ctx, ctx->json_rest_module, recipe->name);
    if (target && target->kind == SOURCE_FUNCTION && source_declaration_exported(ctx, target)) {
        uint32_t index = target->index;
        const XrXirFunction *function = &ctx->functions[index];
        if (function->parameter_count == recipe->count && function->result == recipe->result &&
            function->error_type == XR_XIR_NEVER && !function->consume_parameter_count &&
            !function->escaping_parameter_count && !ctx->generics[index].parameter_count &&
            !(ctx->identities[index].promises & (XR_XIR_FUNCTION_GENERATOR | XR_XIR_FUNCTION_REST))) {
            for (uint32_t p = 0; p < recipe->count; ++p) {
                const XrXirDefaultBinding *binding = NULL;
                if (!source_default_binding_get(ctx, node, index, p, &binding)) return false;
                if (binding || function->parameters[p] != recipe->parameters[p])
                    return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON rest reader has a different parameter");
            }
            *recipe->selected = index;
            return true;
        }
    }
    return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON.parseWithRest requires its exported readers");
}

typedef struct SourceJsonRecordDecoder {
    XrXirType strings, flags;
    uint32_t scanner, rest_scanner, rest_materializer;
    uint32_t string_reader, int_reader, float_reader, bool_reader, object_reader, value_reader, null_reader;
    uint32_t array_entries_reader, int_array_reader, string_array_reader, bool_array_reader;
    uint32_t float_array_reader, value_array_reader;
    uint32_t int_map_reader, string_map_reader, bool_map_reader, float_map_reader, record_map_entries_reader;
    SourceValue unknown, bytes, index;
    const SourceJsonClassSchema *classes;
    bool indexed, defer_structs, nested_arrays;
} SourceJsonRecordDecoder;

typedef struct SourceJsonRecordInput {
    XrXirType type;
    SourceValue token;
    unsigned depth;
    XrXirTypedBodySignature bound;
    SourceValue *rest;
    SourceJsonPendingRecord **deferred;
    XrXirTypedBodySignature collection_scanner;
    bool record_collection_fields;
} SourceJsonRecordInput;

static bool source_json_stage_child(const SourceContext *ctx, const SourceJsonRecordDecoder *decoder, XrXirType type) {
    return source_json_find_class(decoder->classes, type) ||
        (decoder->defer_structs && xr_xir_type_is_struct(&ctx->types, type));
}

static bool source_json_record_field_reader(SourceContext *ctx, SourceNode *node,
    const SourceJsonRecordDecoder *decoder, XrXirType type, uint32_t *reader) {
    if (!decoder->indexed) {
        XrXirStatus status = xir_json_codec_select_reader(&ctx->types, &ctx->json_parse, type, reader);
        return status == XR_XIR_OK || source_fail(ctx, node, status, "JSON record field has no admitted typed decoder");
    }
    if (type == XR_XIR_JSON_VALUE) {
        *reader = decoder->value_reader;
        return true;
    }
    if (xr_xir_json_object_type(&ctx->types, type)) {
        *reader = decoder->object_reader;
        return true;
    }
    if (type == decoder->flags && decoder->int_array_reader != UINT32_MAX) {
        *reader = decoder->int_array_reader;
        return true;
    }
    if (type == decoder->strings && decoder->string_array_reader != UINT32_MAX) {
        *reader = decoder->string_array_reader;
        return true;
    }
    XrXirType element = xr_xir_array_element(&ctx->types, type);
    if (element == XR_XIR_BOOL && decoder->bool_array_reader != UINT32_MAX) {
        *reader = decoder->bool_array_reader;
        return true;
    }
    if (element == XR_XIR_F64 && decoder->float_array_reader != UINT32_MAX) {
        *reader = decoder->float_array_reader;
        return true;
    }
    if (element == XR_XIR_JSON_VALUE && decoder->value_array_reader != UINT32_MAX) {
        *reader = decoder->value_array_reader;
        return true;
    }
    if (xr_xir_json_string_map_type(&ctx->types, type, XR_XIR_I64) && decoder->int_map_reader != UINT32_MAX) {
        *reader = decoder->int_map_reader;
        return true;
    }
    if (xr_xir_json_string_map_type(&ctx->types, type, XR_XIR_STRING) && decoder->string_map_reader != UINT32_MAX) {
        *reader = decoder->string_map_reader;
        return true;
    }
    if (xr_xir_json_string_map_type(&ctx->types, type, XR_XIR_BOOL) && decoder->bool_map_reader != UINT32_MAX) {
        *reader = decoder->bool_map_reader;
        return true;
    }
    if (xr_xir_json_string_map_type(&ctx->types, type, XR_XIR_F64) && decoder->float_map_reader != UINT32_MAX) {
        *reader = decoder->float_map_reader;
        return true;
    }
    const char *nullable_leaf = xir_json_rest_nullable_leaf_reader(xr_xir_nullable_element(&ctx->types, type));
    if (nullable_leaf)
        return source_json_rest_reader(ctx, node, &(SourceJsonRestReader){nullable_leaf,
            {decoder->bytes.type,decoder->index.type,XR_XIR_I64},3,type,reader});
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
    XrXirType type, payload, record_element, nested_scalar;
    uint32_t reader, index;
    bool has_default, record_collection_fields;
} SourceJsonFieldDecoder;

/* The row element is always a concrete struct. Indexed readers additionally
 * need the corresponding checked scanner for the field's entry format. */
static XrXirType source_json_collection_element(const XrXirTypes *types, XrXirType payload, bool include_arrays) {
    XrXirType element = xir_json_record_map_element(types, payload);
    return !element && include_arrays ? xir_json_record_array_element(types, payload) : element;
}

static bool source_json_parse_record_value(SourceContext *, SourceNode *, const SourceJsonRecordDecoder *,
    const SourceJsonRecordInput *, SourceValue *);
static bool source_json_parse_pending_collection(SourceContext *, SourceNode *, const SourceJsonRecordDecoder *,
    const SourceJsonFieldDecoder *, SourceValue, unsigned, SourceJsonPendingRecord **);
static bool source_json_parse_pending_indexed_collection(SourceContext *, SourceNode *, const SourceJsonRecordDecoder *,
    const SourceJsonFieldDecoder *, SourceValue, unsigned, SourceJsonPendingRecord **);

static bool source_json_parse_field_value(SourceContext *ctx, SourceNode *node, const SourceJsonRecordDecoder *decoder,
    const SourceJsonFieldDecoder *field, SourceValue token, unsigned depth, SourceValue *value,
    SourceJsonPendingRecord **deferred) {
    if (field->record_element)
        return decoder->indexed ? source_json_parse_pending_indexed_collection(ctx, node, decoder, field, token, depth, deferred) :
            source_json_parse_pending_collection(ctx, node, decoder, field, token, depth, deferred);
    if (field->nested_scalar) {
        XrXirType row_type = field->nested_scalar;
        uint32_t scalar_reader;
        if (!xr_xir_type_is_nullable(&ctx->types, row_type) &&
            !source_array_element_type(ctx, row_type, &row_type)) return false;
        if (!source_json_record_field_reader(ctx, node, decoder, row_type, &scalar_reader)) return false;
        const SourceJsonNestedArrayReader reader = {.scanner=field->reader,.scalar=scalar_reader,.leaf=field->nested_scalar,
            .bytes=decoder->bytes,.index=decoder->index,.indexed=decoder->indexed};
        return source_json_parse_nested_rows(ctx, node, token, field->payload, &reader,
            (XrXirTypedBodySignature){0}, depth, value);
    }
    if (field->reader != UINT32_MAX) {
        SourceValue arguments[] = {decoder->bytes, decoder->index, token};
        return source_json_record_call(ctx, node, field->reader, decoder->indexed ? arguments : &token,
            decoder->indexed ? 3u : 1u, value, NULL);
    }
    const SourceJsonRecordInput input = {.type=field->payload,.token=token,.depth=depth,.deferred=deferred,
        .record_collection_fields=field->record_collection_fields};
    return source_json_parse_record_value(ctx, node, decoder, &input, value);
}

static bool source_json_parse_field(SourceContext *ctx, SourceNode *node, const SourceJsonRecordDecoder *decoder,
    const SourceJsonFieldDecoder *field, SourceValue token, unsigned depth, SourceValue *value,
    SourceJsonPendingRecord **deferred) {
    if (field->type == field->payload)
        return source_json_parse_field_value(ctx, node, decoder, field, token, depth, value, deferred);

    SourceValue is_null;
    if (decoder->indexed && field->payload == XR_XIR_JSON_VALUE) {
        /* JSON null is a present payload. Only the missing index means None. */
        SourceValue zero;
        if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64}, &zero) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_LT_INT,.type=XR_XIR_BOOL,
                .args={token.id,zero.id}}, &is_null)) return false;
    } else if (decoder->indexed) {
        SourceValue arguments[] = {decoder->bytes, decoder->index, token};
        if (!source_json_record_call(ctx, node, decoder->null_reader, arguments, 3, &is_null, NULL))
            return false;
    } else {
        /* A Value field distinguishes an absent token from a present JSON null. */
        bool dynamic = field->payload == XR_XIR_JSON_VALUE;
        SourceValue null_token;
        if (!source_string_literal(ctx, node, dynamic ? "" : "null", dynamic ? 0 : 4, &null_token) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_EQUAL,.type=XR_XIR_BOOL,
                .args={token.id,null_token.id}}, &is_null)) return false;
    }

    SourceValue decoded;
    if (deferred && (field->record_element || source_json_stage_child(ctx, decoder, field->payload))) {
        SourceGuard guard;
        return source_guard_open(ctx, is_null, true, &guard) &&
            source_json_parse_field_value(ctx, node, decoder, field, token, depth, &decoded, deferred) &&
            source_json_stage_optional(ctx, node, guard, field->type, is_null, *deferred);
    }

    SourceValue empty, present;
    SourceFunction *body = &ctx->bodies[ctx->function];
    uint32_t branch = body->count, empty_block = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_BRANCH,.type=XR_XIR_UNIT,
            .args={is_null.id},.targets={empty_block,0}}, NULL) || !begin_block(ctx) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_NONE,.type=field->type}, &empty)) return false;
    uint32_t empty_jump = body->count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT}, NULL)) return false;

    uint32_t present_start = body->block_count;
    if (!begin_block(ctx) || !source_json_parse_field_value(ctx, node, decoder, field, token, depth, &decoded, NULL) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_SOME,.type=field->type,
            .args={decoded.id}}, &present)) return false;
    uint32_t present_block = body->current_block.identity, present_jump = body->count, join = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT}, NULL) || !begin_block(ctx))
        return false;
    body->recipes[branch].instruction.targets[1] = present_start;
    body->recipes[empty_jump].instruction.targets[0] = join;
    body->recipes[present_jump].instruction.targets[0] = join;
    SourceValue inputs[] = {{.type=XR_XIR_UNIT,.id=empty_block},empty,
        {.type=XR_XIR_UNIT,.id=present_block},present};
    return source_recipe_group(ctx, (XrXirInstruction){.op=XR_XIR_PHI,.type=field->type}, inputs, 4, value);
}

static bool source_json_parse_defaulted_field(SourceContext *ctx, SourceNode *node,
    const SourceJsonRecordDecoder *decoder, const SourceJsonRecordInput *record,
    const SourceJsonFieldDecoder *field, SourceValue token, SourceValue *value, SourceJsonPendingRecord **deferred) {
    SourceValue marker, missing, defaulted, provided;
    if (decoder->indexed) {
        if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64}, &marker) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_LT_INT,.type=XR_XIR_BOOL,
                .args={token.id,marker.id}}, &missing)) return false;
    } else if (!source_string_literal(ctx, node, "", 0, &marker) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_EQUAL,.type=XR_XIR_BOOL,
            .args={token.id,marker.id}}, &missing)) return false;

    SourceFunction *body = &ctx->bodies[ctx->function];
    if (deferred && field->type == field->payload && (field->record_element ||
        (decoder->defer_structs && xr_xir_type_is_struct(&ctx->types, field->payload)))) {
        XrXirType guarded;
        SourceGuard guard;
        if (!source_nullable_type(ctx, field->type, &guarded) || !source_guard_open(ctx, missing, true, &guard) ||
            !source_json_parse_field_value(ctx, node, decoder, field, token, record->depth - 1, &provided, deferred) ||
            !source_json_stage_optional(ctx, node, guard, guarded, missing, *deferred)) return false;
        (*deferred)->required_default = true;
        return true;
    }
    if (deferred && field->type != field->payload &&
        (field->record_element || source_json_stage_child(ctx, decoder, field->payload))) {
        /* The scanner preserves an omitted key for default selection. Normalize it
         * only for the nullable payload reader, which skips a JSON null. */
        if (!decoder->indexed) {
            SourceValue null_token;
            SourceGuard guard;
            if (!source_string_literal(ctx, node, "null", 4, &null_token)) return false;
            uint32_t omitted = body->current_block.identity;
            if (!source_guard_open(ctx, missing, true, &guard)) return false;
            uint32_t supplied = body->current_block.identity;
            if (!source_guard_close(ctx, &guard) ||
                !source_json_decode_phi(ctx, omitted, null_token, supplied, token, &token)) return false;
        }
        if (!source_json_parse_field(ctx, node, decoder, field, token, record->depth - 1, value, deferred))
            return false;
        (*deferred)->missing = missing;
        return true;
    }

    XrXirType staged = field->type;
    if (deferred && !source_nullable_type(ctx, field->type, &staged)) return false;
    uint32_t branch = body->count, default_start = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_BRANCH,.type=XR_XIR_UNIT,
            .args={missing.id},.targets={default_start,0}}, NULL) || !begin_block(ctx)) return false;
    if (deferred) {
        if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_NONE,.type=staged}, &defaulted))
            return false;
    } else if (!source_hir_nominal_helper(ctx, node, record->type, field->index, &defaulted, NULL)) return false;
    uint32_t default_block = body->current_block.identity, default_jump = body->count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT}, NULL)) return false;
    uint32_t provided_start = body->block_count;
    if (!begin_block(ctx) || !source_json_parse_field(ctx, node, decoder, field, token, record->depth - 1, &provided, NULL))
        return false;
    if (deferred && !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_SOME,.type=staged,
            .args={provided.id}}, &provided)) return false;
    uint32_t provided_block = body->current_block.identity, provided_jump = body->count, join = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT}, NULL) || !begin_block(ctx))
        return false;
    body->recipes[branch].instruction.targets[1] = provided_start;
    body->recipes[default_jump].instruction.targets[0] = join;
    body->recipes[provided_jump].instruction.targets[0] = join;
    return source_json_decode_phi(ctx, default_block, defaulted, provided_block, provided, value);
}

static bool source_json_scan_fields(SourceContext *ctx, SourceNode *node, const SourceJsonRecordDecoder *decoder,
    const SourceJsonRecordInput *input, SourceValue keys, SourceValue omission, SourceValue *tokens) {
    if (decoder->indexed) {
        if (input->rest) {
            SourceValue args[] = {decoder->bytes, decoder->index, keys, omission};
            return source_json_record_call(ctx, node, decoder->rest_scanner, args, 4, tokens, NULL);
        }
        SourceValue args[] = {decoder->bytes, decoder->index, input->token, keys, omission, decoder->unknown};
        return source_json_record_call(ctx, node, decoder->scanner, args, 6, tokens, NULL);
    }
    SourceValue args[] = {input->token, keys, omission, decoder->unknown};
    XrXirTypedBodySignature signature = {0};
    if (!source_json_record_call(ctx, node, decoder->scanner, args, 4, tokens, &signature)) return false;
    if (!input->bound.owner) return true;
    XrXirStatus status = input->collection_scanner.owner ? xr_xir_typed_body_json_record_collection_arguments(ctx->typed_body,
        input->bound, input->collection_scanner, signature, ctx->request) :
        xr_xir_typed_body_json_record_arguments(ctx->typed_body, input->bound, signature, input->type, ctx->request);
    return status == XR_XIR_OK || source_fail(ctx, node, status, "JSON record scanner lost its bound arguments");
}

static bool source_json_parse_record_value(SourceContext *ctx, SourceNode *node, const SourceJsonRecordDecoder *decoder,
    const SourceJsonRecordInput *input, SourceValue *value) {
    XrXirType type = input->type;
    if (!input->depth)
        return source_fail(ctx, node, XR_XIR_BUDGET, "JSON record decoding schema depth exhausted");
    const SourceJsonDecodeClass *class_plan = source_json_find_class(decoder->classes, type);
    if (!class_plan && xr_xir_type_is_class(&ctx->types, type))
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON class lost its constructor plan");
    if (class_plan && !input->deferred)
        return source_fail(ctx, node, XR_XIR_UNSUPPORTED, "JSON class decoding requires a staged field without a declaration default");
    XrXirTypedNominalShape shape = {0};
    XrXirTypedNominalInfo info = {0};
    if (!source_hir_nominal_shape(ctx, node, type, &shape, &info)) return false;
    XrXirTypedNominalDefaults defaults = source_hir_nominal_defaults(ctx, info.declaration);
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    if (defaults.count != info.count || (info.count && !defaults.fields))
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON record lost its field defaults");
    SourceValue *fields = info.count ? source_alloc(ctx, info.count, sizeof(*fields)) : NULL;
    XrXirTypedCollectionEntry *entries = info.count ? source_alloc(ctx, info.count, sizeof(*entries)) : NULL;
    SourceJsonFieldDecoder *members = info.count ? source_alloc(ctx, info.count, sizeof(*members)) : NULL;
    SourceJsonPendingRecord **children = input->deferred && info.count ?
        source_alloc(ctx, info.count, sizeof(*children)) : NULL;
    if (info.count && (!fields || !entries || !members || (input->deferred && !children))) return false;
    for (uint32_t i = 0; i < info.count; ++i) {
        XrXirTypedNominalField field;
        XrXirConstantKey name;
        if (!source_request_poll(ctx, node) || !source_hir_nominal_field(ctx, node, shape, i, &field)) return false;
        XrXirType payload = field.type;
        if (xr_xir_type_is_nullable(&ctx->types, field.type)) payload = xr_xir_nullable_element(&ctx->types, field.type);
        XrXirType element = input->record_collection_fields ?
            source_json_collection_element(&ctx->types, payload, true) : XR_XIR_UNIT;
        uint32_t field_reader = UINT32_MAX;
        if (element && decoder->indexed) {
            field_reader = xr_xir_type_is_array(&ctx->types, payload) ?
                decoder->array_entries_reader : decoder->record_map_entries_reader;
            if (field_reader == UINT32_MAX) element = XR_XIR_UNIT;
        }
        members[i] = (SourceJsonFieldDecoder){.type=field.type,.payload=payload,.record_element=element,
            .reader=field_reader,.index=i,.has_default=defaults.fields[i] != 0,
            .record_collection_fields=input->record_collection_fields &&
                xr_xir_type_is_struct(&ctx->types, payload)};
        XrXirType nested_scalar = decoder->nested_arrays && !class_plan ?
            xir_json_scalar_tree_leaf(&ctx->types, payload) : XR_XIR_UNIT;
        if (nested_scalar) {
            if (decoder->indexed) {
                members[i].reader = decoder->array_entries_reader;
            } else {
                const SourceName *scanner = source_json_record_array_scanner(ctx, node, decoder->strings);
                if (!scanner) return false;
                members[i].reader = scanner->index;
            }
            members[i].nested_scalar = nested_scalar;
        } else if (!element && !xr_xir_type_is_struct(&ctx->types, payload) && !xr_xir_type_is_class(&ctx->types, payload) &&
            !source_json_record_field_reader(ctx, node, decoder, payload, &members[i].reader)) return false;
        if (!source_collection_key_copy(ctx, (XrXirConstantKey){.kind=XR_XIR_KEY_STRING,.string=field.name}, &name) ||
            !source_string_literal(ctx, node, name.string.bytes, name.string.length, &fields[i])) return false;
        entries[i] = (XrXirTypedCollectionEntry){.value=XR_XIR_STRING};
    }

    XrXirTypedCollectionInput literal = {.kind=XR_XIR_TYPED_COLLECTION_ARRAY,.expected=decoder->strings,.has_expected=true,
        .entries=entries,.count=info.count};
    SourceValue keys, omission, tokens;
    if (!source_collection_construct(ctx, node, &literal, decoder->strings, fields, info.count, 0, &keys))
        return false;
    for (uint32_t i = 0; i < info.count; ++i) {
        /* 0 requires a field, 1 accepts omission as null, and 2 preserves absence. */
        int flag = members[i].type != members[i].payload;
        if (members[i].has_default || (flag && members[i].payload == XR_XIR_JSON_VALUE)) flag = 2;
        if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,
                .immediate=flag}, &fields[i])) return false;
        entries[i] = (XrXirTypedCollectionEntry){.value=XR_XIR_I64};
    }
    literal.expected = decoder->flags;
    if (!source_collection_construct(ctx, node, &literal, decoder->flags, fields, info.count, 0, &omission)) return false;
    if (!source_json_scan_fields(ctx, node, decoder, input, keys, omission, &tokens)) return false;
    XrXirType token_type = decoder->indexed ? XR_XIR_I64 : XR_XIR_STRING;

    for (uint32_t i = 0; i < info.count; ++i) {
        SourceValue index, token;
        if (!source_request_poll(ctx, node) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=i}, &index) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_GET,.type=token_type,
                .args={tokens.id,index.id}}, &token)) return false;
        SourceJsonPendingRecord **child = children ? &children[i] : NULL;
        if (members[i].has_default) {
            if (!source_json_parse_defaulted_field(ctx, node, decoder, input, &members[i], token, &fields[i], child))
                return false;
        } else if (!source_json_parse_field(ctx, node, decoder, &members[i], token, input->depth - 1, &fields[i],
                       child))
            return false;
    }
    if (input->rest) {
        SourceValue first;
        if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,
                .immediate=info.count}, &first)) return false;
        SourceValue materialize[] = {decoder->bytes, decoder->index, tokens, first};
        if (!source_json_record_call(ctx, node, decoder->rest_materializer, materialize, 4, input->rest, NULL))
            return false;
    }
    if (input->deferred) {
        SourceJsonPendingRecord *record = source_alloc(ctx, 1, sizeof(*record));
        if (!record) return false;
        *record = (SourceJsonPendingRecord){.type=type,.count=info.count,.fields=fields,.children=children,
            .class_plan=class_plan,.defaults=defaults.fields};
        *input->deferred = record;
        return true;
    }
    return source_hir_nominal_construct(ctx, node, &(SourceNominalEmission){type,0,fields,info.count}, value);
}

typedef struct SourceJsonCollectionSearch {
    uint8_t *seen;
    size_t capacity;
} SourceJsonCollectionSearch;

static bool source_json_mark_collection_search(SourceContext *ctx, SourceNode *node,
    SourceJsonCollectionSearch *search, size_t index) {
    if (index >= search->capacity) {
        /* Resolving a generic nominal field can extend the Source type table. */
        size_t capacity = ctx->types.count;
        if (search->capacity <= SIZE_MAX / 2 && capacity < search->capacity * 2)
            capacity = search->capacity * 2;
        uint8_t *seen = source_alloc(ctx, capacity, sizeof(*seen));
        if (!seen) return false;
        if (!source_copy_bytes(ctx, node, seen, search->seen, search->capacity)) {
            source_release_private(seen);
            return false;
        }
        if (search->seen) source_release_private(search->seen);
        *search = (SourceJsonCollectionSearch){seen,capacity};
    }
    search->seen[index] = 1;
    return true;
}

static bool source_json_find_record_collection(SourceContext *ctx, SourceNode *node, XrXirType type,
    unsigned depth, bool include_arrays, SourceJsonCollectionSearch *search, bool *found) {
    if (!xr_xir_type_is_struct(&ctx->types, type)) return true;
    size_t index = (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (index < search->capacity && search->seen[index]) return true;
    if (!depth) return source_fail(ctx, node, XR_XIR_BUDGET, "JSON record decoding schema depth exhausted");
    XrXirTypedNominalShape shape = {0};
    XrXirTypedNominalInfo info = {0};
    if (!source_json_mark_collection_search(ctx, node, search, index) ||
        !source_hir_nominal_shape(ctx, node, type, &shape, &info)) return false;
    for (uint32_t i = 0; i < info.count && !*found; ++i) {
        XrXirTypedNominalField field;
        if (!source_request_poll(ctx, node) || !source_hir_nominal_field(ctx, node, shape, i, &field)) return false;
        XrXirType payload = xr_xir_nullable_element(&ctx->types, field.type);
        if (!payload) payload = field.type;
        if (source_json_collection_element(&ctx->types, payload, include_arrays)) {
            *found = true;
            break;
        }
        if (!source_json_find_record_collection(ctx, node, payload, depth - 1, include_arrays, search, found))
            return false;
    }
    return true;
}

static bool source_json_has_record_collection(SourceContext *ctx, SourceNode *node, XrXirType type,
    bool include_arrays, bool *found) {
    /* Collection rows and class schemas have their own construction boundaries. */
    SourceJsonCollectionSearch search = {0};
    *found = false;
    bool ok = source_json_find_record_collection(ctx, node, type, 128, include_arrays, &search, found);
    if (search.seen) source_release_private(search.seen);
    return ok;
}

static bool source_json_read_record(SourceContext *ctx, SourceNode *node, const SourceDirectArguments *call,
    const SourceJsonClassSchema *classes, bool stage_structs, SourceValue *value) {
    if (call->count != 2) return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON record reader lost its arguments");
    XrXirType strings, flags;
    if (!source_array_element_type(ctx, XR_XIR_STRING, &strings) ||
        !source_array_element_type(ctx, XR_XIR_I64, &flags) || !source_native_array_declaration(ctx)) return false;
    const SourceName *reader = source_json_record_reader(ctx, node, strings, flags, call->values[1].type);
    bool nested_collections = false;
    if (!reader || !source_json_has_record_collection(ctx, node, call->result, true, &nested_collections)) return false;
    stage_structs |= nested_collections;
    SourceJsonRecordDecoder decoder = {.strings=strings,.flags=flags,.scanner=reader->index,
        .unknown=call->values[1],.classes=classes,.defer_structs=stage_structs,
        .nested_arrays=xr_xir_type_is_struct(&ctx->types, call->result)};
    SourceJsonPendingRecord *pending = NULL;
    const SourceJsonRecordInput input = {.type=call->result,.token=call->values[0],.depth=128,
        .bound=call->signature,.deferred=(classes || stage_structs) ? &pending : NULL,
        .record_collection_fields=nested_collections};
    return source_json_parse_record_value(ctx, node, &decoder, &input, value) &&
        (!pending || source_json_finish_record(ctx, node, pending, value));
}

static bool source_json_parse_record(SourceContext *ctx, SourceNode *node,
    const SourceDirectArguments *call, const SourceJsonClassSchema *classes, SourceValue *value) {
    return source_json_read_record(ctx, node, call, classes, false, value);
}

static bool source_json_parse_optional_record(SourceContext *ctx, SourceNode *node,
    const SourceDirectArguments *call, const SourceJsonClassSchema *classes, XrXirType payload,
    SourceValue *value) {
    if (call->count != 2 || !call->values)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON nullable record reader lost its arguments");
    const SourceName *predicate = source_json_declaration(ctx, ctx->json_parse_module, "jsonIsNullDocument");
    if (!predicate || predicate->kind != SOURCE_FUNCTION || !source_declaration_exported(ctx, predicate))
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON.parse requires its exported null document probe");
    const XrXirFunction *function = &ctx->functions[predicate->index];
    const XrXirFunctionIdentity *identity = &ctx->identities[predicate->index];
    if (identity->module + 1 != ctx->json_parse_module || identity->nominal_owner ||
        identity->native_callable || identity->capture_owner || 
        (identity->promises & (XR_XIR_FUNCTION_GENERATOR | XR_XIR_FUNCTION_REST)) ||
        ctx->generics[predicate->index].parameter_count || function->parameter_count != 1 ||
        !function->parameters || function->parameters[0] != XR_XIR_STRING || function->result != XR_XIR_BOOL ||
        function->error_type != XR_XIR_NEVER || function->consume_parameter_count || function->escaping_parameter_count)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON.parse requires its exact null document probe");

    SourceValue is_null, absent, decoded, present;
    if (!source_json_record_call(ctx, node, predicate->index, call->values, 1, &is_null, NULL) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_NONE,.type=call->result}, &absent))
        return false;
    SourceFunction *body = &ctx->bodies[ctx->function];
    uint32_t omitted = body->current_block.identity;
    SourceGuard guard;
    SourceDirectArguments inner = *call;
    inner.result = payload;
    if (!source_guard_open(ctx, is_null, true, &guard) ||
        !source_json_read_record(ctx, node, &inner, classes, xr_xir_type_is_struct(&ctx->types, payload), &decoded) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_SOME,.type=call->result,
            .args={decoded.id}}, &present)) return false;
    uint32_t supplied = body->current_block.identity;
    return source_guard_close(ctx, &guard) && source_json_decode_phi(ctx, omitted, absent, supplied, present, value);
}
