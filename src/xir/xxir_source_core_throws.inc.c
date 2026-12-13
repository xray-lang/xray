/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_core_throws.inc.c - Typed action-only business-error protection
 */
static bool source_core_failure(SourceContext *ctx,uint32_t message) {
    SourceValue fields[]={{.id=message,.type=XR_XIR_STRING},{.id=message+1,.type=XR_XIR_I64},
        {.id=message+2,.type=XR_XIR_I64}};
    SourceValue failure;
    return source_recipe_group(ctx,(XrXirInstruction){.op=XR_XIR_ENUM_NEW,
        .type=ctx->functions[ctx->function].error_type},fields,3,&failure) &&
        source_recipe_append(ctx,(XrXirInstruction){.op=XR_XIR_THROW,.args={failure.id}},NULL);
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
            !source_core_failure(ctx,1) || !begin_block(ctx) ||
            !source_recipe_append(ctx,(XrXirInstruction){.op=XR_XIR_INVOKE_ERROR,
                .type=XR_XIR_ERROR,.immediate=1},NULL)) return false;
    } else {
        SourceValue condition={.id=0,.type=XR_XIR_BOOL};
        if (function==2 && !source_recipe_record(ctx,(XrXirInstruction){
            .op=XR_XIR_EQUAL,.type=XR_XIR_BOOL,.args={0,1}},&condition)) return false;
        if (!source_recipe_append(ctx,(XrXirInstruction){.op=XR_XIR_BRANCH,.args={condition.id},.targets={2,1}},NULL) ||
            !begin_block(ctx) || !source_core_failure(ctx,function==2?2:1) || !begin_block(ctx)) return false;
    }
    ctx->returned=true;
    return source_recipe_append(ctx,(XrXirInstruction){.op=XR_XIR_RETURN},NULL);
}
