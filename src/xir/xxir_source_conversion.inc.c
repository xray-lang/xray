/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_conversion.inc.c - Context adapters and mechanical HIR lowering
 */
#include "xxir_source_effect_bindings.inc.c"
static XrXirTypedArgument source_expression_argument(const SourceContext *ctx,const SourceNode *site) {
    const SourceExpression *argument=ctx->effect_argument;
    return argument && argument->owner==ctx->function && argument->syntax==site?argument->argument:XR_XIR_TYPED_ARGUMENT_NONE;
}
static XrXirStatus source_conversion_check_bound(SourceContext *ctx,SourceNode *site,XrXirType actual,
    SourceExpectedType expected,XrXirTypedArgument argument,bool explicit_json_value,XrXirTypedConversion *output,const char **reason) {
    const XrXirTypedInterfaceView *view=ctx->interface_values && expected.present && actual!=expected.type?
        source_interface_value(ctx,expected.type):NULL;
    XrXirSourceRange range=source_query_range(ctx,site,NULL);
    XrXirTypedConversionInput input={.origin={site?source_origin(ctx, site):0,range.module,range.line,range.column,range.end_line,range.end_column},
        .actual=actual,.expected=expected.type,.has_expected=expected.present,
        .inferred=expected.inferred,
        .explicit_json_value=explicit_json_value,.interface_view=view,
        .argument=argument!=XR_XIR_TYPED_ARGUMENT_NONE?argument:source_expression_argument(ctx,site)};
    XrXirDeclarations declarations;XrXirModule module=source_module_view(ctx,&declarations);
    XrXirProofContext proof={&module,{XR_XIR_CONTEXT_FUNCTION,ctx->function,0}};
    XrXirTypedConversionContext context={&ctx->compile,&ctx->types,&proof,ctx->request};
    return xr_xir_typed_conversion_check(&context,&input,output,reason);
}
/* The message of a refused type ends with the types it speaks about. */
#define SOURCE_TYPE_MISMATCH "E0352: this value has another type than this place needs"
static bool source_fail_types(SourceContext *ctx, SourceNode *site, XrXirStatus status, const char *reason,
    XrXirType found, const char *between, XrXirType other);
static bool source_conversion_fail(SourceContext *ctx, SourceNode *site, XrXirStatus status, const char *reason,
    XrXirType actual, XrXirType expected) {
    return reason && !strcmp(reason, SOURCE_TYPE_MISMATCH) ?
        source_fail_types(ctx, site, status, reason, actual, "instead of", expected) :
        source_fail(ctx, site, status, reason);
}
static bool source_conversion_plan_bound(SourceContext *ctx,SourceNode *site,XrXirType actual,
    SourceExpectedType expected,XrXirTypedArgument argument,XrXirTypedConversion *output) {
    const char *reason=NULL;XrXirStatus status=source_conversion_check_bound(ctx,site,actual,expected,argument,false,output,&reason);
    return status==XR_XIR_OK || source_conversion_fail(ctx,site,status,reason,actual,expected.type);
}
static bool source_conversion_plan(SourceContext *ctx,SourceNode *site,XrXirType actual,
    SourceExpectedType expected,XrXirTypedConversion *output) {
    return source_conversion_plan_bound(ctx,site,actual,expected,XR_XIR_TYPED_ARGUMENT_NONE,output);
}
static bool source_interface_injection(SourceContext *,const XrXirTypedConversion *,SourceValue *);
static bool source_conversion_emit(SourceContext *ctx,const XrXirTypedConversion *conversion,SourceValue *value) {
    if(value->type!=conversion->source)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"conversion recipe source changed");
    if(conversion->kind==XR_XIR_TYPED_CONVERSION_IDENTITY)return true;
    if(conversion->kind==XR_XIR_TYPED_CONVERSION_INTERFACE)return source_interface_injection(ctx,conversion,value);
    if(conversion->kind==XR_XIR_TYPED_CONVERSION_NULLABLE && conversion->declared_bound!=conversion->source) {
        const XrXirOp view=xr_xir_type_is_callable(&ctx->types,conversion->source)?XR_XIR_FUNCTION_WEAKEN:XR_XIR_COPY;
        if(!source_recipe_record(ctx,(XrXirInstruction){view,conversion->declared_bound,
            {value->id,0},{0},conversion->argument==XR_XIR_TYPED_ARGUMENT_CONVERTED?XR_XIR_WEAKEN_ARGUMENT:0,{0}},value))return false;
    }
    if(conversion->kind==XR_XIR_TYPED_CONVERSION_DATA_UNION && conversion->selected_member!=conversion->source) {
        if(!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONVERT_NUMBER,conversion->selected_member,
            {value->id,0},{0},0,{0}},value))return false;
    }
    if(!source_recipe_record(ctx,xr_xir_typed_conversion_instruction(conversion,value->id),value))return false;
    if(conversion->argument==XR_XIR_TYPED_ARGUMENT_BOUND)
        ctx->bodies[ctx->function].recipes[value->id-ctx->functions[ctx->function].parameter_count].note.argument=
            conversion->declared_bound;
    return true;
}
