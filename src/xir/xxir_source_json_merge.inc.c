/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Combine an authenticated WithRest value with its uncopied rest snapshot. */
static SourceName *source_json_merge_declaration(SourceContext *ctx, AstNode *node, XrXirType object) {
    SourceName *merge = source_json_declaration(ctx, ctx->json_merge_module, "jsonMergeObjectRest");
    if (merge && merge->kind == SOURCE_FUNCTION && source_declaration_exported(ctx, merge)) {
        const uint32_t index = merge->index;
        const XrXirFunction *function = &ctx->functions[index];
        if (function->parameter_count == 2 && function->parameters[0] == object &&
            function->parameters[1] == object && function->result == object &&
            function->error_type == XR_XIR_NEVER && !function->consume_parameter_count &&
            !function->escaping_parameter_count && !ctx->generics[index].parameter_count &&
            !(ctx->identities[index].promises & (XR_XIR_FUNCTION_GENERATOR | XR_XIR_FUNCTION_REST))) {
            const XrXirDefaultBinding *typed = NULL, *rest = NULL;
            if (!source_default_binding_get(ctx, node, index, 0, &typed) ||
                !source_default_binding_get(ctx, node, index, 1, &rest)) return NULL;
            if (!typed && !rest) return merge;
        }
    }
    source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON.merge requires its exported object merge");
    return NULL;
}

static bool source_json_merge_call(SourceContext *ctx, AstNode *node, SourceValue *value) {
    const CallExprNode *call = &node->as.call_expr;
    if (call->arg_count != 1 || !call->arguments || !call->arguments[0] ||
        call->arguments[0]->type == AST_SPREAD_EXPR ||
        (call->arg_accesses && call->arg_accesses[0] != XR_CALL_ARG_PLAIN) || call->type_arg_count > 1 ||
        (call->type_arg_count && (!call->type_args || !call->type_args[0])))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON.merge requires a READ WithRest value and at most one type argument");
    const char *label = call->arg_labels ? call->arg_labels[0].name : NULL;
    if (label && !source_text_same(ctx, node, label, "parts"))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON.merge has no parameter with this label");

    SourceName *declaration = source_json_nominal(ctx, "JSON", "WithRest");
    if (!declaration || declaration->kind != SOURCE_NOMINAL)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON.merge requires the governed WithRest declaration");
    SourceExpectedType expected = {0};
    if (call->type_arg_count) {
        XrXirType *argument = source_alloc(ctx, 1, sizeof(*argument));
        if (!argument || !source_type(ctx, call->type_args[0], argument) ||
            !source_intern_type(ctx, (XrXirTypeNode){.kind=XR_XIR_TYPE_NOMINAL,
                .nominal={.declaration=declaration->index,.arguments=argument,.argument_count=1}}, &expected.type))
            return false;
        expected.present = true;
    }
    SourceValue parts;
    if (!source_plan_expression(ctx, call->arguments[0], expected, &parts)) return false;
    const XrXirTypeNode *type = xr_xir_type_node(&ctx->types, parts.type);
    if (!type || type->kind != XR_XIR_TYPE_NOMINAL || type->nominal.declaration != declaration->index ||
        type->nominal.argument_count != 1 || !type->nominal.arguments || (expected.present && expected.type != parts.type))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON.merge requires a JSON.WithRest<T> value");
    XrXirType element = type->nominal.arguments[0], object;
    if (!source_json_object_type(ctx, &object)) return false;
    bool deferred = element >= XR_XIR_TYPE_PARAMETER_BASE && element < XR_XIR_TYPE_PARAMETER_LIMIT;
    if (!deferred && element != object && !xir_json_nominal_record(&ctx->types, element))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON.merge requires a typed value that encodes as an object");

    XrXirDeclarations declarations;
    XrXirModule module = source_module_view(ctx, &declarations);
    XrXirProofContext proof = {&module,{XR_XIR_CONTEXT_FUNCTION,ctx->function,0}};
    XrXirStatus eligible = deferred ? xr_xir_compile_json_encoding_bound(&ctx->compile, &module, ctx->function, element) :
        xr_xir_compile_type_markers_prove(&ctx->compile, &proof, element, XR_XIR_CONSTRAINT_JSON_ENCODABLE);
    if (eligible != XR_XIR_OK)
        return source_fail(ctx, node, eligible, "JSON.merge requires a JSON.Encodable object");

    SourceName *merge = source_json_merge_declaration(ctx, node, object);
    SourceValue arguments[2];
    if (!merge || !source_hir_nominal_get(ctx, node, parts, 0, 0, &arguments[0]) ||
        !source_hir_nominal_get(ctx, node, parts, 1, 0, &arguments[1])) return false;
    if (deferred) {
        XrXirInstruction encode = {.op=XR_XIR_JSON_VALUE_INJECT,.type=object,.args={arguments[0].id}};
        if (!source_recipe_record(ctx, encode, &arguments[0])) return false;
    } else if (element != object && !source_json_encode_record(ctx, node, arguments[0], 128, &arguments[0])) {
        return false;
    }
    return source_query_reference(ctx, call->callee, merge, merge, XR_XIR_SOURCE_CALL) &&
        source_json_record_call(ctx, node, merge->index, arguments, 2, value, NULL);
}
