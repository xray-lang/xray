/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_binary_plan.inc.c - Syntax adapters and mechanical binary lowering
 */
static bool source_binary_operator(uint32_t operator,XrXirTypedBinaryOperator *operation) {
    switch(operator) {
    case XR_HIR_ADD:*operation=XR_XIR_TYPED_BINARY_ADD;break;
    case XR_HIR_SUBTRACT:*operation=XR_XIR_TYPED_BINARY_SUB;break;
    case XR_HIR_MULTIPLY:*operation=XR_XIR_TYPED_BINARY_MUL;break;
    case XR_HIR_DIVIDE:*operation=XR_XIR_TYPED_BINARY_DIV;break;
    case XR_HIR_REMAINDER:*operation=XR_XIR_TYPED_BINARY_REM;break;
    case XR_HIR_BIT_AND:*operation=XR_XIR_TYPED_BINARY_AND;break;
    case XR_HIR_BIT_OR:*operation=XR_XIR_TYPED_BINARY_OR;break;
    case XR_HIR_BIT_XOR:*operation=XR_XIR_TYPED_BINARY_XOR;break;
    case XR_HIR_SHIFT_LEFT:*operation=XR_XIR_TYPED_BINARY_SHL;break;
    case XR_HIR_SHIFT_RIGHT:*operation=XR_XIR_TYPED_BINARY_SHR;break;
    case XR_HIR_EQUAL:*operation=XR_XIR_TYPED_BINARY_EQ;break;
    case XR_HIR_UNEQUAL:*operation=XR_XIR_TYPED_BINARY_NE;break;
    case XR_HIR_LESS:*operation=XR_XIR_TYPED_BINARY_LT;break;
    case XR_HIR_LESS_EQUAL:*operation=XR_XIR_TYPED_BINARY_LE;break;
    case XR_HIR_GREATER:*operation=XR_XIR_TYPED_BINARY_GT;break;
    case XR_HIR_GREATER_EQUAL:*operation=XR_XIR_TYPED_BINARY_GE;break;
    default:return false;
    }
    return true;
}
static bool source_binary_check(SourceContext *ctx,SourceNode *site,uint32_t operation,
    XrXirType left,XrXirType right,XrXirTypedBinary *output) {
    XrXirTypedBinaryOperator logical;
    if(!source_binary_operator(operation,&logical))return source_fail(ctx,site,XR_XIR_BAD_STRUCTURE,"unknown arithmetic operator");
    XrXirSourceRange range=source_query_range(ctx,site,NULL);
    XrXirTypedBinaryInput input={.origin={site?source_origin(ctx, site):0,range.module,range.line,range.column,range.end_line,range.end_column},
        .operation=logical,.left=left,.right=right,
        .argument_bound=ctx->effect_argument && ctx->effect_argument->owner==ctx->function && ctx->effect_argument->syntax==site};
    XrXirDeclarations declarations;XrXirModule module=source_module_view(ctx,&declarations);
    XrXirProofContext proof={&module,{XR_XIR_CONTEXT_FUNCTION,ctx->function,0}};
    XrXirTypedConversionContext context={&ctx->compile,&ctx->types,&proof,ctx->request};
    const char *reason=NULL;XrXirStatus status=xr_xir_typed_binary_check(&context,&input,output,&reason);
    if (status == XR_XIR_OK) return true;
    return reason && !strcmp(reason, "E0324: this operator does not take values of these types") ?
        source_fail_types(ctx, site, status, reason, left, "and", right) : source_fail(ctx, site, status, reason);
}
static bool source_binary_emit(SourceContext *ctx,const XrXirTypedBinary *node,
    SourceValue left,SourceValue right,SourceValue *value) {
    return source_conversion_emit(ctx,&node->left,&left) && source_conversion_emit(ctx,&node->right,&right) &&
        source_recipe_record(ctx,xr_xir_typed_binary_instruction(node,left.id,right.id),value);
}
static bool source_binary_apply(SourceContext *ctx,SourceNode *node,uint32_t operation,
    SourceValue left,SourceValue right,SourceValue *value) {
    XrXirTypedBinary typed;
    return source_binary_check(ctx,node,operation,left.type,right.type,&typed) && source_binary_emit(ctx,&typed,left,right,value);
}
