/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_region_seal.inc.c - Verify region expressions and publish owned observations
 */
static bool source_region_expressions(SourceContext *ctx,bool seal) {
    SourceFunction *body=&ctx->bodies[ctx->function];
    uint32_t expressions=0;
    for (SourceExpressionStorage *storage=body->expressions;storage;storage=storage->next) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (!storage->count || storage->count>32 || storage->count>body->expression_count-expressions)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"expression region storage is invalid");
        for (uint32_t e=0;e<storage->count;++e) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            SourceExpressionPlan *plan=&storage->expressions[e];
            if (plan->owner!=ctx->function || (seal && plan->state!=SOURCE_TERM_GROUND && plan->state!=SOURCE_TERM_DISCARDED) ||
                plan->identity>=body->expression_count || plan->entry.owner!=ctx->function ||
                (plan->state==SOURCE_TERM_GROUND && (plan->exit.owner!=ctx->function ||
                 plan->entry.identity>=body->block_count || plan->exit.identity>=body->block_count)) ||
                (plan->parent && plan->parent->owner!=ctx->function))
                return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"expression region is unresolved or has a foreign owner");
        }
        expressions+=storage->count;
    }
    if (expressions!=body->expression_count)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"expression region count is invalid");
    return true;
}
/* Copies share the type arguments of their template, which itself is gone.
 * The emitted table lists the arguments of each instruction once, in order. */
static bool source_region_type_arguments(SourceContext *ctx,XrXirInstruction *instructions,uint32_t count) {
    XrXirGeneric *generic=&ctx->generics[ctx->function];
    uint32_t total=0,end=0;
    for (uint32_t i=0;i<count;++i) {
        const XrXirInstruction *op=&instructions[i];
        if (!xr_xir_op_uses_type_arguments(op->op)) continue;
        if (op->type_arguments[1]>UINT32_MAX-total)
            return source_fail(ctx,NULL,XR_XIR_BUDGET,"type argument table overflow");
        total+=op->type_arguments[1];
    }
    XrXirType *table=total ? source_alloc(ctx,total,sizeof(*table)) : NULL;
    if (total && !table) return false;
    for (uint32_t i=0;i<count;++i) {
        XrXirInstruction *op=&instructions[i];
        if (!xr_xir_op_uses_type_arguments(op->op) || !op->type_arguments[1]) continue;
        if (!source_copy_bytes(ctx,NULL,table+end,generic->arguments+op->type_arguments[0],
                op->type_arguments[1]*sizeof(*table))) return false;
        op->type_arguments[0]=end;
        end+=op->type_arguments[1];
    }
    source_retire_array(ctx,generic->arguments);
    generic->arguments=table;generic->argument_count=total;
    ctx->bodies[ctx->function].type_capacity=total;
    return true;
}
static bool source_region_seal(SourceContext *ctx,const uint32_t *map,uint32_t value_count,
    SourceRootValue *root_values,const XrXirSourceDebugPoint *points) {
    SourceFunction *body=&ctx->bodies[ctx->function];
    uint32_t parameters=ctx->functions[ctx->function].parameter_count;
    if (!source_throw_map(ctx,map,value_count,parameters) || !source_handler_map(ctx,map,value_count,parameters)) return false;
    for (uint32_t i=0;i<body->debug_binding_count;++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        XrXirSourceDebugBinding *binding=&body->debug_bindings[i];
        if (!(binding->flags & (XR_XIR_SOURCE_DEBUG_UNIT|XR_XIR_SOURCE_DEBUG_UNAVAILABLE)) &&
            !source_region_id(map,value_count,binding->value,&binding->value)) {
            if (body->cleanups) {
                binding->value=UINT32_MAX;binding->flags=XR_XIR_SOURCE_DEBUG_UNAVAILABLE;
                continue;
            }
            char message[128];
            source_format(ctx,message,sizeof(message),"source debug function %u binding %u has invalid value %u",ctx->function,i,binding->value);
            source_fail(ctx,body->node,XR_XIR_BAD_STRUCTURE,message);return false;
        }
    }
    /* Remap only this body's pending observations, in their original order.
     * Refinement still walks the independent global chain. */
    if (ctx->function < ctx->pending_root_capacity) {
        SourceRootQuery **head = &ctx->pending_root_queries[ctx->function];
        while (*head) {
            SourceRootQuery *query = *head;
            if (!source_request_poll(ctx,NULL)) return false;
            bool live = source_region_id(map,value_count,query->value,&query->value);
            if (query->function != ctx->function || (!live && !body->cleanups))
                return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"source region identity is invalid");
            *head = query->pending;
            /* A value of a cleanup that no exit runs has no type to refine. */
            for (SourceRootQuery **at = &ctx->root_queries; !live && *at; at = &(*at)->next)
                if (*at == query) { *at = query->next; break; }
            query->pending = NULL;
        }
    }
    source_retire_array(ctx,body->operands);
    body->operands=NULL;body->operand_count=body->operand_capacity=0;
    /* From here on the region is what it emitted, without its templates. */
    body->count=ctx->functions[ctx->function].instruction_count;
    body->region_sealed=true; body->root_values=root_values;body->debug_points=points;
    body->typed_projections=NULL;
    while (body->recipe_storage) {
        SourceRecipeStorage *storage=body->recipe_storage;body->recipe_storage=storage->next;
        source_release_private(storage);
    }
    body->expressions=NULL;body->expression_count=0;
    body->recipes=NULL;body->blocks=NULL;body->capacity=0;body->block_capacity=0;
    return true;
}
