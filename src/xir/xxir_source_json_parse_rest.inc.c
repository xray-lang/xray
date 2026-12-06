/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Read a concrete record and preserve only unknown top-level members. */
typedef struct SourceJsonRestReader {
    const char *name;
    XrXirType parameters[6];
    uint32_t count;
    XrXirType result;
    uint32_t *selected;
} SourceJsonRestReader;

static bool source_json_rest_reader(SourceContext *ctx, AstNode *node, const SourceJsonRestReader *recipe) {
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

static bool source_json_rest_arguments(SourceContext *ctx, AstNode *node, XrXirType policy, SourceValue *arguments) {
    const CallExprNode *call = &node->as.call_expr;
    if (call->arg_count < 1 || call->arg_count > 2 || !call->arguments)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON.parseWithRest requires text and an optional nested field policy");
    bool bound[2] = {0}, named = false;
    for (int i = 0; i < call->arg_count; ++i) {
        AstNode *argument = call->arguments[i];
        if (!argument || argument->type == AST_SPREAD_EXPR ||
            (call->arg_accesses && call->arg_accesses[i] != XR_CALL_ARG_PLAIN))
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON.parseWithRest requires READ arguments");
        const char *label = call->arg_labels ? call->arg_labels[i].name : NULL;
        unsigned parameter = (unsigned)i;
        if (label) {
            named = true;
            if (source_text_same(ctx, node, label, "text")) parameter = 0;
            else if (source_text_same(ctx, node, label, "nestedUnknownFields")) parameter = 1;
            else return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON.parseWithRest has no parameter with this label");
        } else if (named) {
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "positional argument follows a named argument");
        }
        if (bound[parameter])
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON.parseWithRest has multiple arguments for one parameter");
        bound[parameter] = true;
        const SourceExpectedType expected = {.present=true,.type=parameter == 0 ? XR_XIR_STRING : policy};
        XrHirConversion conversion;
        SourceValue *actual = &arguments[parameter];
        if (!source_plan_expression(ctx, argument, expected, actual) ||
            !source_conversion_plan(ctx, argument, actual->type, expected, &conversion) ||
            !source_conversion_emit(ctx, &conversion, actual)) return false;
    }
    if (!bound[0]) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON.parseWithRest requires a text argument");
    /* Reject is the first member of the governed UnknownFields enum. */
    return bound[1] || source_recipe_group(ctx, (XrXirInstruction){.op=XR_XIR_ENUM_NEW,
        .type=policy}, NULL, 0, &arguments[1]);
}

static bool source_json_rest_type(SourceContext *ctx, AstNode *node, SourceExpectedType context,
    uint32_t owner, XrXirType *record, XrXirType *result) {
    const CallExprNode *call = &node->as.call_expr;
    if (call->type_arg_count > 1 || (call->type_arg_count && (!call->type_args || !call->type_args[0])))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON.parseWithRest expects one type argument");
    if (call->type_arg_count) {
        XrXirType *argument = source_alloc(ctx, 1, sizeof(*argument));
        if (!argument || !source_type(ctx, call->type_args[0], argument)) return false;
        *record = *argument;
        return source_intern_type(ctx, (XrXirTypeNode){.kind=XR_XIR_TYPE_NOMINAL,
            .nominal={.declaration=owner,.arguments=argument,.argument_count=1}}, result);
    }
    const XrXirTypeNode *shape = context.present ? xr_xir_type_node(&ctx->types, context.type) : NULL;
    if (!shape || shape->kind != XR_XIR_TYPE_NOMINAL || shape->nominal.declaration != owner ||
        shape->nominal.argument_count != 1 || !shape->nominal.arguments)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON.parseWithRest requires a type argument or WithRest result context");
    *record = shape->nominal.arguments[0];
    *result = context.type;
    return true;
}

static bool source_json_parse_rest_value(SourceContext *ctx, AstNode *node, XrXirType record, XrXirType result,
    const SourceValue arguments[2], const SourceJsonClassSchema *classes, SourceValue *value) {
    XrXirType strings, flags, bytes, bools, floats, values, object, int_map, string_map, bool_map, float_map;
    if (!source_array_element_type(ctx, XR_XIR_STRING, &strings) ||
        !source_array_element_type(ctx, XR_XIR_I64, &flags) ||
        !source_array_element_type(ctx, XR_XIR_BOOL, &bools) || !source_array_element_type(ctx, XR_XIR_F64, &floats) ||
        !source_array_element_type(ctx, XR_XIR_U8, &bytes) || !source_array_element_type(ctx, XR_XIR_JSON_VALUE, &values) ||
        !source_native_array_declaration(ctx) ||
        !source_json_object_type(ctx, &object) ||
        !source_intern_type(ctx, (XrXirTypeNode){.kind=XR_XIR_TYPE_MAP,.element=XR_XIR_STRING,.result=XR_XIR_I64},
            &int_map) ||
        !source_intern_type(ctx, (XrXirTypeNode){.kind=XR_XIR_TYPE_MAP,.element=XR_XIR_STRING,.result=XR_XIR_STRING},
            &string_map) ||
        !source_intern_type(ctx, (XrXirTypeNode){.kind=XR_XIR_TYPE_MAP,.element=XR_XIR_STRING,.result=XR_XIR_BOOL},
            &bool_map) ||
        !source_intern_type(ctx, (XrXirTypeNode){.kind=XR_XIR_TYPE_MAP,.element=XR_XIR_STRING,.result=XR_XIR_F64},
            &float_map)) return false;
    XrXirType policy = arguments[1].type;
    SourceJsonRecordDecoder decoder = {.strings=strings,.flags=flags,.indexed=true,
        .array_entries_reader=UINT32_MAX,.record_map_entries_reader=UINT32_MAX,
        .int_array_reader=UINT32_MAX,.string_array_reader=UINT32_MAX,.bool_array_reader=UINT32_MAX,
        .float_array_reader=UINT32_MAX,.value_array_reader=UINT32_MAX,
        .int_map_reader=UINT32_MAX,.string_map_reader=UINT32_MAX,.bool_map_reader=UINT32_MAX,
        .float_map_reader=UINT32_MAX,.classes=classes,.defer_structs=true};
    uint32_t index_reader;
    const SourceJsonRestReader readers[] = {
        {"jsonParseRestIndex",{bytes},1,flags,&index_reader},
        {"jsonParseWithRestTokens",{bytes,flags,strings,flags},4,flags,&decoder.rest_scanner},
        {"jsonParseRestNestedTokens",{bytes,flags,XR_XIR_I64,strings,flags,policy},6,flags,&decoder.scanner},
        {"jsonMaterializeRest",{bytes,flags,flags,XR_XIR_I64},4,object,&decoder.rest_materializer},
        {"jsonParseRestNull",{bytes,flags,XR_XIR_I64},3,XR_XIR_BOOL,&decoder.null_reader},
        {"jsonParseRestString",{bytes,flags,XR_XIR_I64},3,XR_XIR_STRING,&decoder.string_reader},
        {"jsonParseRestInt",{bytes,flags,XR_XIR_I64},3,XR_XIR_I64,&decoder.int_reader},
        {"jsonParseRestFloat",{bytes,flags,XR_XIR_I64},3,XR_XIR_F64,&decoder.float_reader},
        {"jsonParseRestBool",{bytes,flags,XR_XIR_I64},3,XR_XIR_BOOL,&decoder.bool_reader},
        {"jsonParseRestObject",{bytes,flags,XR_XIR_I64},3,object,&decoder.object_reader},
        {"jsonParseRestValue",{bytes,flags,XR_XIR_I64},3,XR_XIR_JSON_VALUE,&decoder.value_reader},
    };
    for (size_t i = 0; i < sizeof(readers) / sizeof(*readers); ++i)
        if (!source_json_rest_reader(ctx, node, &readers[i])) return false;
    const SourceJsonRestReader optional_readers[] = {
        {"jsonParseRestArrayEntries",{bytes,flags,XR_XIR_I64},3,flags,&decoder.array_entries_reader},
        {"jsonParseRestIntArray",{bytes,flags,XR_XIR_I64},3,flags,&decoder.int_array_reader},
        {"jsonParseRestStringArray",{bytes,flags,XR_XIR_I64},3,strings,&decoder.string_array_reader},
        {"jsonParseRestBoolArray",{bytes,flags,XR_XIR_I64},3,bools,&decoder.bool_array_reader},
        {"jsonParseRestFloatArray",{bytes,flags,XR_XIR_I64},3,floats,&decoder.float_array_reader},
        {"jsonParseRestValueArray",{bytes,flags,XR_XIR_I64},3,values,&decoder.value_array_reader},
        {"jsonParseRestIntegerMap",{bytes,flags,XR_XIR_I64},3,int_map,&decoder.int_map_reader},
        {"jsonParseRestStringMap",{bytes,flags,XR_XIR_I64},3,string_map,&decoder.string_map_reader},
        {"jsonParseRestBoolMap",{bytes,flags,XR_XIR_I64},3,bool_map,&decoder.bool_map_reader},
        {"jsonParseRestFloatMap",{bytes,flags,XR_XIR_I64},3,float_map,&decoder.float_map_reader},
    };
    for (size_t i = 0; i < sizeof(optional_readers) / sizeof(*optional_readers); ++i)
        if (source_json_declaration(ctx, ctx->json_rest_module, optional_readers[i].name) &&
            !source_json_rest_reader(ctx, node, &optional_readers[i])) return false;
    decoder.nested_arrays = decoder.array_entries_reader != UINT32_MAX && decoder.int_array_reader != UINT32_MAX;
    bool record_maps = false;
    if (source_json_declaration(ctx, ctx->json_rest_module, "jsonParseRestRecordMapEntries") &&
        !source_json_has_nested_record_map_field(ctx, node, record, &record_maps)) return false;
    if (record_maps) {
        XrXirType pair, entries;
        const XrXirCallableParameter fields[] = {{.type=XR_XIR_STRING}, {.type=XR_XIR_I64}};
        if (!source_hir_tuple_type(ctx, fields, 2, &pair) ||
            !source_array_element_type(ctx, pair, &entries) ||
            !source_json_rest_reader(ctx, node, &(SourceJsonRestReader){"jsonParseRestRecordMapEntries",
                {bytes,flags,XR_XIR_I64},3,entries,&decoder.record_map_entries_reader})) return false;
    }

    SourceValue fields[2], root;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_STRING_COPY_BYTES,
            .type=bytes,.args={arguments[0].id}}, &decoder.bytes) ||
        !source_json_record_call(ctx, node, index_reader, &decoder.bytes, 1, &decoder.index, NULL) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64}, &root))
        return false;
    decoder.unknown = arguments[1];
    SourceJsonPendingRecord *pending = NULL;
    const SourceJsonRecordInput input = {.type=record,.token=root,.depth=128,.rest=&fields[1],
        .deferred=&pending,.record_map_fields=record_maps};
    return source_json_parse_record_value(ctx, node, &decoder, &input, &fields[0]) &&
        (!pending || source_json_finish_record(ctx, node, pending, &fields[0])) &&
        source_hir_nominal_construct(ctx, node, &(SourceNominalEmission){result,0,fields,2}, value);
}

static bool source_json_parse_rest_call(SourceContext *ctx, AstNode *node, SourceExpectedType context, SourceValue *value) {
    SourceName *wrapper = source_json_nominal(ctx, "JSON", "WithRest");
    SourceName *policy = source_json_nominal(ctx, "JSON", "UnknownFields");
    if (!wrapper || !policy)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON.parseWithRest needs its WithRest and UnknownFields declarations");
    XrXirType record, result;
    if (!source_json_rest_type(ctx, node, context, wrapper->index, &record, &result)) return false;
    if (record >= XR_XIR_TYPE_PARAMETER_BASE && record < XR_XIR_TYPE_PARAMETER_LIMIT) {
        const XrXirGeneric *generic = &ctx->generics[ctx->function];
        uint32_t parameter = record - XR_XIR_TYPE_PARAMETER_BASE;
        if (parameter >= generic->parameter_count || xr_xir_binder_kind(generic, parameter) != XR_XIR_BINDER_TYPE ||
            !generic->constraints || !(generic->constraints[parameter].markers & XR_XIR_CONSTRAINT_JSON_DECODABLE))
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON.parseWithRest requires a JSON.Decodable type parameter");
        SourceValue arguments[2] = {{0}};
        return source_json_rest_arguments(ctx, node, policy->type, arguments) &&
            source_recipe_group(ctx, (XrXirInstruction){.op=XR_XIR_JSON_PARSE_WITH_REST,.type=result}, arguments, 2, value);
    }
    if (!xr_xir_type_is_struct(&ctx->types, record) && !xr_xir_type_is_class(&ctx->types, record))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON.parseWithRest requires a JSON.Decodable struct or class");
    XrXirDeclarations declarations;
    XrXirModule module = source_module_view(ctx, &declarations);
    XrXirProofContext proof = {&module,{XR_XIR_CONTEXT_FUNCTION,ctx->function,0}};
    SourceJsonClassSchema *classes = NULL;
    SourceValue arguments[2] = {{0}};
    return source_json_concrete_schema(ctx, node, record, &proof, &classes) &&
        source_json_rest_arguments(ctx, node, policy->type, arguments) &&
        source_json_parse_rest_value(ctx, node, record, result, arguments, classes, value);
}
