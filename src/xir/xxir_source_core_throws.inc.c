/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_core_throws.inc.c - Typed action-only business-error protection
 */
/* The assertions are the first functions of the core module, and the message of
 * a failed `expectEqual` comes after them. */
enum { SOURCE_CORE_ASSERTIONS=4, SOURCE_CORE_UNEQUAL };
static bool source_core_failure(SourceContext *ctx,SourceValue message,uint32_t line) {
    SourceValue fields[]={message,{.id=line,.type=XR_XIR_I64},{.id=line+1,.type=XR_XIR_I64}};
    SourceValue failure;
    return source_recipe_group(ctx,(XrXirInstruction){.op=XR_XIR_ENUM_NEW,
        .type=ctx->functions[ctx->function].error_type},fields,3,&failure) &&
        source_recipe_append(ctx,(XrXirInstruction){.op=XR_XIR_THROW,.args={failure.id}},NULL);
}
/* The two values and the message of an `expectEqual` that fails, as one text. */
static bool source_core_unequal(SourceContext *ctx,SourceValue *text) {
    const XrXirType compared=XR_XIR_TYPE_PARAMETER_BASE;
    SourceValue arguments[]={{.id=0,.type=compared},{.id=1,.type=compared},{.id=2,.type=XR_XIR_STRING}};
    XrXirInstruction call={.op=XR_XIR_CALL,.type=XR_XIR_STRING,.immediate=SOURCE_CORE_UNEQUAL};
    return source_type_arguments(ctx,NULL,&compared,1,&call) && source_recipe_group(ctx,call,arguments,3,text);
}
static bool source_core_expect_body(SourceContext *ctx,uint32_t function) {
    if (function==3) {
        /* Only the action invocation is protected. Its normal result is
         * discarded before the expectation constructs its own error. */
        if (!source_recipe_append(ctx,(XrXirInstruction){.op=XR_XIR_JUMP,.targets={1}},NULL) ||
            !begin_block(ctx) ||
            !source_recipe_append(ctx,(XrXirInstruction){.op=XR_XIR_INVOKE_INDIRECT,
                .type=XR_XIR_TYPE_PARAMETER_BASE,.targets={2,3}},NULL) ||
            !begin_block(ctx) ||
            !source_recipe_append(ctx,(XrXirInstruction){.op=XR_XIR_INVOKE_DISCARD,.immediate=1},NULL) ||
            !source_core_failure(ctx,(SourceValue){.id=1,.type=XR_XIR_STRING},2) || !begin_block(ctx) ||
            !source_recipe_append(ctx,(XrXirInstruction){.op=XR_XIR_INVOKE_ERROR,
                .type=XR_XIR_ERROR,.immediate=1},NULL)) return false;
    } else {
        SourceValue condition={.id=0,.type=XR_XIR_BOOL};
        if (function==2 && !source_recipe_record(ctx,(XrXirInstruction){
            .op=XR_XIR_EQUAL,.type=XR_XIR_BOOL,.args={0,1}},&condition)) return false;
        SourceValue message={.id=1,.type=XR_XIR_STRING};
        if (!source_recipe_append(ctx,(XrXirInstruction){.op=XR_XIR_BRANCH,.args={condition.id},.targets={2,1}},NULL) ||
            !begin_block(ctx) || (function==2 && !source_core_unequal(ctx,&message)) ||
            !source_core_failure(ctx,message,function==2?3:2) || !begin_block(ctx)) return false;
    }
    ctx->returned=true;
    return source_recipe_append(ctx,(XrXirInstruction){.op=XR_XIR_RETURN},NULL);
}
