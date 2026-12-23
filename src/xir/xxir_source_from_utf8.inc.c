/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_from_utf8.inc.c - Strict decoding through an ordinary throwing callee
 */
/* A whole shared view passed directly to this no-suspend decoder has no
 * intervening bound evaluation or escaping result. Retain the unwrapped
 * Array value in a local Cell for the duration of the ordinary call. */
static bool source_from_utf8_argument(SourceContext *ctx, SourceNode *node,
    XrXirType slice, SourceValue *argument) {
    SourceExpectedType expected = {.present=true, .type=slice};
    if (!node || source_form(ctx, node) != AST_SLICE_EXPR || source_slice_expr_form(ctx, node).start ||
        source_slice_expr_form(ctx, node).end || !source_slice_expr_form(ctx, node).source ||
        source_form(ctx, source_slice_expr_form(ctx, node).source) != AST_FORCE_UNWRAP)
        return source_plan_expression(ctx, node, expected, argument);

    SourceValue array, operands[3];
    XrXirType cell;
    if (!expression(ctx, source_slice_expr_form(ctx, node).source, &array)) return false;
    if (!xr_xir_type_is_array(&ctx->types, array.type) ||
        xr_xir_array_element(&ctx->types, array.type) != XR_XIR_U8)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "strict UTF-8 conversion requires Slice<u8>");
    if (!source_cell_type(ctx, array.type, &cell) ||
        !source_recipe_record(ctx, (XrXirInstruction){XR_XIR_CELL_NEW,cell,{array.id},{0},0,{0}}, operands) ||
        !source_recipe_record(ctx, (XrXirInstruction){XR_XIR_CONST_INT,XR_XIR_I64,{0},{0},0,{0}}, operands+1) ||
        !source_recipe_record(ctx, (XrXirInstruction){XR_XIR_ARRAY_LEN,XR_XIR_I64,{array.id},{0},0,{0}}, operands+2))
        return false;
    return source_recipe_group(ctx, (XrXirInstruction){XR_XIR_VIEW_NEW,slice,{0},{0},0,{0}}, operands,3,argument);
}
static bool source_from_utf8_call(SourceContext *ctx,SourceNode *node,SourceValue *output) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    const XrNativeTypeDeclaration *owner=xr_native_declaration_by_id(XR_NATIVE_DECLARATION_STRING);
    const XrNativeTypeDeclaration *failure=xr_native_declaration_by_id(XR_NATIVE_DECLARATION_UTF8_ERROR);
    const XrNativeMemberDeclaration *native=xr_native_declaration_operation(owner,XR_NATIVE_OPERATION_STRING_FROM_UTF8);
    if (!native || !source_native_admit(ctx,owner) || !source_native_admit(ctx,failure) ||
        call.arg_count!=1 || !call.arguments || call.type_arg_count || call.default_arg_count ||
        (call.arg_accesses && call.arg_accesses[0]!=XR_CALL_ARG_PLAIN))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"strict UTF-8 conversion requires its canonical static signature");
    SourceName *error=source_prelude_name(ctx,failure->name);
    if (!error || error->kind!=SOURCE_NOMINAL || error->index>=ctx->nominals.count ||
        ctx->nominals.declarations[error->index].native.native_id!=failure->id)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"strict UTF-8 conversion requires the canonical error owner");
    XrXirType slice;
    if (!source_intern_type(ctx,(XrXirTypeNode){XR_XIR_TYPE_SLICE,XR_XIR_U8,NULL,0,XR_XIR_UNIT,0,0,{0}},&slice)) return false;
    SourceValue argument;
    if (!source_from_utf8_argument(ctx,call.arguments[0],slice,&argument)) return false;
    if (argument.type!=slice) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"strict UTF-8 conversion requires Slice<u8>");
    uint32_t target=UINT32_MAX;
    for (uint32_t f=0;f<ctx->function_count;++f)
        if (ctx->identities[f].native_callable==(uint32_t)native->operation && ctx->identities[f].module==ctx->module) {target=f;break;}
    if (target==UINT32_MAX) {
        if (ctx->function_count>=ctx->function_capacity) return source_fail(ctx,node,XR_XIR_BUDGET,"native callable inventory exhausted");
        XrXirType *parameters=source_alloc(ctx,1,sizeof(*parameters));
        const char *name=source_owned_text(ctx,native->name);
        if (!parameters || !name) return false;
        *parameters=slice;target=ctx->function_count++;
        ctx->functions[target]=(XrXirFunction){.name=name,.name_length=(uint32_t)strlen(name),
            .parameters=parameters,.parameter_count=1,.result=XR_XIR_STRING,.error_type=error->type};
        ctx->identities[target]=(XrXirFunctionIdentity){.module=ctx->module,
            .promises=XR_XIR_FUNCTION_NO_SUSPEND,.native_callable=(uint32_t)native->operation};
        ctx->bodies[target].module=ctx->module;
    }
    return source_recipe_group(ctx,(XrXirInstruction){XR_XIR_CALL,XR_XIR_STRING,{0},{0},target,{0}},&argument,1,output) &&
        source_string_static_reference(ctx,call.callee,native,&slice,1);
}
