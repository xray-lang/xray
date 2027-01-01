/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_numeric_literal.inc.c - Numeric literals of the type of their place
 */
typedef struct SourceNumericRequest {
    const SourceInteger *integer;
    const SourceDecimal *decimal;
    SourceExpectedType expected;
} SourceNumericRequest;
/* Whether a type parameter has the constraint MARKER here. */
static bool source_parameter_promises(SourceContext *ctx, XrXirType type, uint32_t marker) {
    if (!xr_xir_type_is_parameter(type)) return false;
    XrXirDeclarations declarations;
    const XrXirModule module = source_module_view(ctx, &declarations);
    const XrXirProofContext proof = {&module, {XR_XIR_CONTEXT_FUNCTION, ctx->function, 0}};
    return xr_xir_compile_type_markers_prove(&ctx->compile, &proof, type, marker) == XR_XIR_OK;
}
/* Whether a type parameter stands for one of the integer types here. */
static bool source_is_integer_parameter(SourceContext *ctx, XrXirType type) {
    return source_parameter_promises(ctx, type, XR_XIR_CONSTRAINT_INTEGER);
}
static bool source_hir_literal(SourceContext *ctx,SourceNode *site,
    const SourceNumericRequest *request,XrXirTypedLiteral *output) {
    if((!request->integer)==(!request->decimal))
        return source_fail(ctx,site,XR_XIR_BAD_STRUCTURE,"numeric plan requires one exact literal domain");
    XrXirSourceRange range=source_query_range(ctx,site,NULL);
    XrXirTypedLiteralInput input={.origin={site?source_origin(ctx, site):0,range.module,range.line,range.column,range.end_line,range.end_column},
        .expected=request->expected.present,.expected_type=request->expected.type,.decimal=request->decimal!=NULL};
    if(request->integer) {input.negative=request->integer->negative;input.magnitude=request->integer->magnitude;}
    else {
        SourceNode *node=request->decimal->node;
        input.negative=request->decimal->negative;
        if(node) {input.decimal_text=source_literal_form(ctx, node).decimal_text;input.decimal_length=source_literal_form(ctx, node).decimal_length;}
    }
    /* Digits stand for a type parameter when every integer type holds them. */
    const bool any=request->integer && request->expected.present && source_is_integer_parameter(ctx,request->expected.type);
    if(any)input.expected_type=input.negative && input.magnitude ? XR_XIR_U8 : XR_XIR_I8;
    const char *reason=NULL;XrXirStatus status=xr_xir_typed_literal_check(&ctx->types,&input,ctx->request,output,&reason);
    if(any && status==XR_XIR_OK)output->type=request->expected.type;
    SourceNode *failure=request->decimal?request->decimal->node:site;
    return status==XR_XIR_OK || source_fail(ctx,failure,status,reason);
}
static bool source_hir_literal_emit(SourceContext *ctx,const XrXirTypedLiteral *literal,SourceValue *value) {
    return source_recipe_record(ctx,xr_xir_typed_literal_instruction(literal),value);
}
static bool source_decimal(SourceContext *ctx,const SourceDecimal *literal,SourceExpectedType expected,SourceValue *value) {
    SourceNumericRequest request={NULL,literal,expected};XrXirTypedLiteral checked={0};
    return source_hir_literal(ctx,literal->node,&request,&checked) && source_hir_literal_emit(ctx,&checked,value);
}
static bool source_integer(SourceContext *ctx,SourceNode *node,const SourceInteger *literal,
    SourceExpectedType expected,SourceValue *value) {
    SourceNumericRequest request={literal,NULL,expected};XrXirTypedLiteral checked={0};
    return source_hir_literal(ctx,node,&request,&checked) && source_hir_literal_emit(ctx,&checked,value);
}
