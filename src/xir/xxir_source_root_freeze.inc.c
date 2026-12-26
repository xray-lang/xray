/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_root_freeze.inc.c - Values that keep the type they were given
 *
 * KEY CONCEPT:
 *   Only a function itself converts to a wider function type. An Array, a Map
 *   or a Tuple of functions does not, so one that has to match a written type
 *   is not refined, and neither is anything its type came from: in the same
 *   function, or through a captured value, a module variable or the result of
 *   a closure.
 */
typedef struct SourceRootFrozen { uint32_t function, value; } SourceRootFrozen;
typedef struct SourceRootFreeze {
    SourceRootFrozen *pending;
    uint32_t count;
    bool *slots;
} SourceRootFreeze;

/* Every value enters PENDING at most once. */
static bool source_root_freeze_value(SourceContext *ctx, SourceRootFreeze *freeze, uint32_t f, uint32_t value) {
    const XrXirFunction *body = &ctx->functions[f];
    SourceFunction *source = &ctx->bodies[f];
    if (!source->root_values || !source_root_type(ctx,source_root_operand(ctx,f,value)))
        return ctx->diagnostic.status == XR_XIR_OK;
    if (value < body->parameter_count) {
        if (value >= source->root_capture_count || !source->root_captures[value]) return true;
        source->root_captures[value] = false;
    } else if (value - body->parameter_count < body->instruction_count) {
        SourceRootValue *flow = &source->root_values[value - body->parameter_count];
        if (flow->kind == 3) return true;
        flow->kind = 3;
    } else return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"fixed value left its physical owner");
    freeze->pending[freeze->count++] = (SourceRootFrozen){f,value};
    return true;
}

static bool source_root_freeze_operands(SourceContext *ctx, SourceRootFreeze *freeze, uint32_t f, const XrXirInstruction *op) {
    bool table = xr_xir_op_uses_operand_table(op->op);
    uint32_t count = table ? op->args[1] : source_recipe_roles[op->op].values;
    for (uint32_t a = 0; a < count; ++a) {
        if (op->op == XR_XIR_PHI && !(a % 2)) continue;
        if (!source_root_freeze_value(ctx,freeze,f,table ? ctx->functions[f].operands[op->args[0] + a] : op->args[a])) return false;
    }
    return true;
}

/* A closure without a written result type has the type of what it returns. */
static bool source_root_freeze_result(SourceContext *ctx, SourceRootFreeze *freeze, uint32_t target) {
    if (!ctx->bodies[target].refines_result) return true;
    ctx->bodies[target].refines_result = false;
    const XrXirFunction *body = &ctx->functions[target];
    if (body->result == XR_XIR_UNIT || (ctx->identities[target].promises & XR_XIR_FUNCTION_GENERATOR)) return true;
    for (uint32_t i = 0; i < body->instruction_count; ++i)
        if (body->instructions[i].op == XR_XIR_RETURN &&
            !source_root_freeze_value(ctx,freeze,target,body->instructions[i].args[0])) return false;
    return true;
}

/* Continues with what the type of the frozen VALUE came from. */
static bool source_root_freeze_origin(SourceContext *ctx, SourceRootFreeze *freeze, uint32_t f, uint32_t value) {
    const SourceRootFlow *flow = ctx->root_flow;
    const XrXirFunction *body = &ctx->functions[f];
    if (value < body->parameter_count) {
        for (uint32_t e = flow->capture_heads[f]; e != UINT32_MAX; e = flow->captures[e].next) {
            const XrXirFunction *creator = &ctx->functions[flow->captures[e].function];
            const XrXirInstruction *reference = &creator->instructions[flow->captures[e].instruction];
            if (!source_root_freeze_value(ctx,freeze,flow->captures[e].function,
                creator->operands[reference->args[0] + value])) return false;
        }
        return true;
    }
    const XrXirInstruction *op = &body->instructions[value - body->parameter_count];
    switch (op->op) {
    case XR_XIR_SLOT_PLACE:
        if (freeze->slots[op->immediate]) return true;
        freeze->slots[op->immediate] = true;
        for (uint32_t e = flow->slot_heads[op->immediate]; e != UINT32_MAX; e = flow->slots[e].next)
            if (!source_root_freeze_value(ctx,freeze,flow->slots[e].function,flow->slots[e].value)) return false;
        return true;
    case XR_XIR_CALL_INDIRECT: case XR_XIR_INVOKE_INDIRECT:
        if (!source_root_freeze_value(ctx,freeze,f,(uint32_t)op->immediate)) return false;
        break;
    case XR_XIR_INVOKE_RESULT:
        return source_root_freeze_value(ctx,freeze,f,body->parameter_count + (uint32_t)op->immediate);
    case XR_XIR_FUNCTION_REF:
        if (!source_root_freeze_result(ctx,freeze,(uint32_t)op->immediate)) return false;
        break;
    default: break;
    }
    return source_root_freeze_operands(ctx,freeze,f,op);
}

static bool source_root_freeze(SourceContext *ctx) {
    uint64_t values = 0;
    for (uint32_t f = 0; f < ctx->function_count; ++f)
        if (ctx->bodies[f].root_values)
            values += (uint64_t)ctx->bodies[f].root_capture_count + ctx->functions[f].instruction_count;
    if (!values) return true;
    if (values > UINT32_MAX) return source_fail(ctx,NULL,XR_XIR_BUDGET,"fixed value count exhausted");
    SourceRootFreeze freeze = {.pending = source_alloc(ctx,(size_t)values,sizeof(*freeze.pending)),
        .slots = ctx->slot_count ? source_alloc(ctx,ctx->slot_count,sizeof(*freeze.slots)) : NULL};
    bool ok = freeze.pending && (!ctx->slot_count || freeze.slots);
    for (uint32_t f = 0; ok && f < ctx->function_count; ++f) {
        if (!ctx->bodies[f].root_values) continue;
        const XrXirFunction *body = &ctx->functions[f];
        for (uint32_t i = 0; ok && i < body->instruction_count; ++i) {
            const XrXirInstruction *op = &body->instructions[i];
            /* A value of a written type that no conversion can reach. */
            if (ctx->bodies[f].root_values[i].kind == 1 && !xr_xir_type_is_callable(&ctx->types,op->type))
                ok = source_root_freeze_value(ctx,&freeze,f,body->parameter_count + i);
            /* What a container stores has exactly its element type. */
            if (ok && (op->op == XR_XIR_ARRAY_SET || op->op == XR_XIR_ARRAY_PUSH || op->op == XR_XIR_MAP_SET ||
                op->op == XR_XIR_MAP_LITERAL)) ok = source_root_freeze_operands(ctx,&freeze,f,op);
        }
    }
    while (ok && freeze.count) {
        SourceRootFrozen next = freeze.pending[--freeze.count];
        ok = source_root_freeze_origin(ctx,&freeze,next.function,next.value);
    }
    if (freeze.slots) source_release_private(freeze.slots);
    if (freeze.pending) source_release_private(freeze.pending);
    return ok && ctx->diagnostic.status == XR_XIR_OK;
}
