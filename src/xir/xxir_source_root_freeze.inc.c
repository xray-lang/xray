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
 *   or a Tuple of functions does not, and neither does a function that returns
 *   one. Such a value is frozen where it has to match a written type or meets
 *   a value whose type came out differently: it has the type it was given, and
 *   so has everything its type came from, in the same function or through a
 *   captured value, a module variable or the result of a closure.
 */
/* Gives VALUE back the type that it was given. Every value that others gave
 * their type to enters PENDING at most once. */
static bool source_root_freeze_value(SourceContext *ctx, uint32_t f, uint32_t value, bool *changed) {
    SourceRootFreeze *freeze = &ctx->root_flow->freeze;
    const XrXirFunction *body = &ctx->functions[f];
    SourceFunction *source = &ctx->bodies[f];
    if (!source->root_values || !source_root_type(ctx,source_root_operand(ctx,f,value)))
        return ctx->diagnostic.status == XR_XIR_OK;
    if (value < body->parameter_count) {
        if (value >= source->root_capture_count || !source->root_captures[value]) return true;
        source->root_captures[value] = false;
        ((XrXirType *)body->parameters)[value] = source->root_capture_types[value];
    } else if (value - body->parameter_count < body->instruction_count) {
        uint32_t i = value - body->parameter_count;
        SourceRootValue *flow = &source->root_values[i];
        /* The type of an argument does not decide the type of a result. */
        if (flow->kind == 3 || flow->kind == 5) return true;
        /* A written callable bound remains a conversion even if both types
         * are still unresolved. Only a generated default supplies the actual
         * argument itself. */
        if (flow->kind == 1 && !source->default_expression &&
            xr_xir_callable_signature(&ctx->types,flow->declared) && !source_root_type_nested(ctx,flow->declared))
            return ctx->diagnostic.status == XR_XIR_OK;
        flow->kind = 3;
        if (!source_root_set(ctx,f,i,flow->declared,changed)) return false;
    } else return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"fixed value left its physical owner");
    *changed = true;
    freeze->pending[freeze->count++] = (SourceRootFrozen){f,value};
    return true;
}

static bool source_root_freeze_operands(SourceContext *ctx, uint32_t f, const XrXirInstruction *op, bool *changed) {
    bool table = xr_xir_op_uses_operand_table(op->op);
    uint32_t count = table ? op->args[1] : source_recipe_roles[op->op].values;
    for (uint32_t a = 0; a < count; ++a) {
        if (op->op == XR_XIR_PHI && !(a % 2)) continue;
        if (!source_root_freeze_value(ctx,f,table ? ctx->functions[f].operands[op->args[0] + a] : op->args[a],changed)) return false;
    }
    return true;
}

/* A closure without a written result type has the type of what it returns. */
static bool source_root_freeze_result(SourceContext *ctx, uint32_t target, bool *changed) {
    if (!ctx->bodies[target].refines_result) return true;
    ctx->bodies[target].refines_result = false;
    XrXirFunction *body = &ctx->functions[target];
    if (body->result == XR_XIR_UNIT || (ctx->identities[target].promises & XR_XIR_FUNCTION_GENERATOR)) return true;
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        if (body->instructions[i].op != XR_XIR_RETURN) continue;
        if (!source_root_freeze_value(ctx,target,body->instructions[i].args[0],changed)) return false;
        body->result = source_root_operand(ctx,target,body->instructions[i].args[0]);
    }
    *changed = true;
    return true;
}

/* Continues with what the type of the frozen VALUE came from. */
static bool source_root_freeze_origin(SourceContext *ctx, uint32_t f, uint32_t value, bool *changed) {
    SourceRootFlow *flow = ctx->root_flow;
    const XrXirFunction *body = &ctx->functions[f];
    if (value < body->parameter_count) {
        for (uint32_t e = flow->capture_heads[f]; e != UINT32_MAX; e = flow->captures[e].next) {
            const XrXirFunction *creator = &ctx->functions[flow->captures[e].function];
            const XrXirInstruction *reference = &creator->instructions[flow->captures[e].instruction];
            if (!source_root_freeze_value(ctx,flow->captures[e].function,
                creator->operands[reference->args[0] + value],changed)) return false;
        }
        return true;
    }
    const XrXirInstruction *op = &body->instructions[value - body->parameter_count];
    switch (op->op) {
    case XR_XIR_COPY: case XR_XIR_FUNCTION_WEAKEN:
        if (!source_root_freeze_value(ctx,f,op->args[0],changed)) return false;
        return !xr_xir_callable_signature(&ctx->types,op->type) || source_root_copy_as(ctx,f,value - body->parameter_count,
            source_root_operand(ctx,f,op->args[0]) == op->type ? XR_XIR_COPY : XR_XIR_FUNCTION_WEAKEN,op->type,changed);
    case XR_XIR_SLOT_PLACE:
        if (flow->freeze.slots[op->immediate]) return true;
        flow->freeze.slots[op->immediate] = true;
        for (uint32_t e = flow->slot_heads[op->immediate]; e != UINT32_MAX; e = flow->slots[e].next)
            if (!source_root_freeze_value(ctx,flow->slots[e].function,flow->slots[e].value,changed)) return false;
        return true;
    case XR_XIR_CALL_INDIRECT: case XR_XIR_INVOKE_INDIRECT:
        /* Only the callee's result supplies this type. Its arguments and
         * the captured environment have their own bindings. */
        return source_root_freeze_value(ctx,f,(uint32_t)op->immediate,changed);
    case XR_XIR_INVOKE_RESULT:
        return source_root_freeze_value(ctx,f,body->parameter_count + (uint32_t)op->immediate,changed);
    case XR_XIR_FUNCTION_REF:
        return source_root_freeze_result(ctx,(uint32_t)op->immediate,changed);
    default: break;
    }
    return source_root_freeze_operands(ctx,f,op,changed);
}
static bool source_root_freeze_origins(SourceContext *ctx, bool *changed) {
    SourceRootFreeze *freeze = &ctx->root_flow->freeze;
    for (uint32_t n = 0; freeze->count; ++n) {
        if (!(n % 64) && !source_request_poll(ctx,NULL)) return false;
        SourceRootFrozen next = freeze->pending[--freeze->count];
        if (!source_root_freeze_origin(ctx,next.function,next.value,changed)) return false;
    }
    return true;
}

/* Only a closure created and called directly by this zero-argument helper
 * can take its inferred result type from the omitted argument's context. */
static bool source_root_default_closure(SourceContext *ctx, uint32_t f, const XrXirInstruction *op) {
    const XrXirFunction *body = &ctx->functions[f];
    if (op->op == XR_XIR_INVOKE_RESULT && (uint64_t)op->immediate < body->instruction_count)
        op = &body->instructions[op->immediate];
    if ((op->op != XR_XIR_CALL_INDIRECT && op->op != XR_XIR_INVOKE_INDIRECT) ||
        (uint64_t)op->immediate >= body->instruction_count) return false;
    const XrXirInstruction *ref = &body->instructions[op->immediate];
    if (ref->op != XR_XIR_FUNCTION_REF || (uint64_t)ref->immediate >= ctx->function_count) return false;
    uint32_t target = (uint32_t)ref->immediate;
    return ctx->identities[target].capture_owner == f + 1 && ctx->bodies[target].refines_result;
}

/* An omitted callback reaches the same argument binding as a supplied one.
 * A reference made in the default can have that exact type from the start.
 * Follow only its local copies and joins. A real conversion or a value from
 * elsewhere keeps the written bound and all its normal refinement rules. */
static bool source_root_freeze_defaults(SourceContext *ctx, bool *changed) {
    SourceRootFreeze *freeze = &ctx->root_flow->freeze;
    for (uint32_t d = 0; d < ctx->defaults.count; ++d) {
        if (!(d % 64) && !source_request_poll(ctx,NULL)) return false;
        const XrXirDefaultBinding *binding = &ctx->defaults.records[d];
        uint32_t f = binding->function;
        if (f >= ctx->function_count || binding->owner >= ctx->function_count ||
            binding->ordinal >= ctx->functions[binding->owner].parameter_count || ctx->functions[f].parameter_count)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"default argument lost its declaration");
        const XrXirFunction *body = &ctx->functions[f];
        if (!ctx->bodies[f].default_expression || !ctx->bodies[f].root_values ||
            !source_default_callback(ctx,binding->owner,binding->ordinal) ||
            source_root_type_nested(ctx,body->result)) continue;
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            if (!(i % 64) && !source_request_poll(ctx,NULL)) return false;
            const XrXirInstruction *op = &body->instructions[i];
            if (op->op != XR_XIR_RETURN) continue;
            if (op->args[0] >= body->instruction_count)
                return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"default callback lost its return value");
            if (!source_root_freeze_value(ctx,f,op->args[0],changed)) return false;
            ctx->bodies[f].root_values[op->args[0]].peer = i;
        }
        for (uint32_t n = 0; freeze->count; ++n) {
            if (!(n % 64) && !source_request_poll(ctx,NULL)) return false;
            SourceRootFrozen next = freeze->pending[--freeze->count];
            if (next.function != f || next.value >= body->instruction_count)
                return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"default callback left its helper");
            uint32_t value = next.value;
            const XrXirInstruction *op = &body->instructions[value];
            if (op->op == XR_XIR_COPY || op->op == XR_XIR_FUNCTION_WEAKEN) {
                if (op->args[0] >= body->instruction_count)
                    return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"default callback lost its producer");
                const XrXirInstruction *input = &body->instructions[op->args[0]];
                if (input->type != op->type || (input->op != XR_XIR_FUNCTION_REF && input->op != XR_XIR_CLASS_METHOD_REF &&
                    input->op != XR_XIR_PHI && input->op != XR_XIR_COPY && input->op != XR_XIR_FUNCTION_WEAKEN)) {
                    /* Keep the consuming copy on the actual producer. Its
                     * inferred result must settle before taking this bound. */
                    if (input->type == op->type && source_root_default_closure(ctx,f,input))
                        ctx->bodies[f].root_values[op->args[0]].peer = value;
                    SourceRootValue *root = &ctx->bodies[f].root_values[value];
                    root->kind = root->peer < body->instruction_count && body->instructions[root->peer].op == XR_XIR_RETURN ? 2 : 1;
                    continue;
                }
            } else if (op->op != XR_XIR_PHI) continue;
            if (!source_root_freeze_origin(ctx,f,value,changed)) return false;
        }
    }
    return ctx->diagnostic.status == XR_XIR_OK;
}

/* Freezes what has to match a written type, before anything is refined. */
static bool source_root_freeze(SourceContext *ctx) {
    SourceRootFreeze *freeze = &ctx->root_flow->freeze;
    uint64_t values = 0;
    for (uint32_t f = 0; f < ctx->function_count; ++f)
        if (ctx->bodies[f].root_values)
            values += (uint64_t)ctx->bodies[f].root_capture_count + ctx->functions[f].instruction_count;
    if (!values) return true;
    if (values > UINT32_MAX) return source_fail(ctx,NULL,XR_XIR_BUDGET,"fixed value count exhausted");
    freeze->pending = source_alloc(ctx,(size_t)values,sizeof(*freeze->pending));
    freeze->slots = ctx->slot_count ? source_alloc(ctx,ctx->slot_count,sizeof(*freeze->slots)) : NULL;
    if (!freeze->pending || (ctx->slot_count && !freeze->slots)) return false;
    bool changed = false;
    if (!source_root_freeze_defaults(ctx,&changed)) return false;
    for (uint32_t f = 0; f < ctx->function_count; ++f) {
        if (!ctx->bodies[f].root_values) continue;
        const XrXirFunction *body = &ctx->functions[f];
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            const XrXirInstruction *op = &body->instructions[i];
            const SourceRootValue *flow = &ctx->bodies[f].root_values[i];
            /* A value of a written type that no conversion can reach, and what
             * an argument for a parameter of such a type is copied from. */
            if ((flow->kind == 1 || flow->kind == 5) && source_root_type_nested(ctx,flow->declared) &&
                !source_root_freeze_value(ctx,f,flow->kind == 1 ? body->parameter_count + i : op->args[0],&changed)) return false;
            /* What a container stores has exactly its element type. */
            if ((op->op == XR_XIR_ARRAY_SET || op->op == XR_XIR_ARRAY_PUSH || op->op == XR_XIR_MAP_SET ||
                op->op == XR_XIR_MAP_LITERAL) && !source_root_freeze_operands(ctx,f,op,&changed)) return false;
        }
    }
    return source_root_freeze_origins(ctx,&changed) && ctx->diagnostic.status == XR_XIR_OK;
}

/* Where the value that INSTRUCTION takes and the type of what it goes into
 * still differ, freezes both. HOLDER is what it goes into, a value of the
 * function OWNER, or UINT32_MAX for the result of the function. */
static bool source_root_settle_value(SourceContext *ctx, uint32_t f, uint32_t instruction, uint32_t value,
    XrXirType expected, uint32_t owner, uint32_t holder, bool *changed) {
    const XrXirFunction *body = &ctx->functions[f];
    if (!source_root_type(ctx,expected) || source_root_operand(ctx,f,value) == expected)
        return ctx->diagnostic.status == XR_XIR_OK;
    /* The callee takes this function whatever it needs. */
    if (value >= body->parameter_count && ctx->bodies[f].root_values[value - body->parameter_count].kind == 5) return true;
    bool frozen = false;
    if (!source_root_freeze_value(ctx,f,value,&frozen) ||
        !(holder == UINT32_MAX ? source_root_freeze_result(ctx,owner,&frozen) :
            source_root_freeze_value(ctx,owner,holder,&frozen))) return false;
    if (!frozen) return source_root_differs(ctx,f,body->parameter_count + instruction);
    *changed = true;
    return true;
}
static bool source_root_settle_copy(SourceContext *ctx, uint32_t f, uint32_t value,
    uint32_t copy, bool *changed) {
    const XrXirTypeNode *signature = xr_xir_callable_signature(&ctx->types,source_root_operand(ctx,f,value));
    return !signature || (signature->flags & XR_XIR_CALLABLE_ROOT_MASK) != XR_XIR_CALLABLE_ROOT_NONE ||
        source_root_freeze_value(ctx,f,copy,changed);
}
static bool source_root_settle_instruction(SourceContext *ctx, uint32_t f, uint32_t i, bool *changed) {
    const XrXirFunction *body = &ctx->functions[f];
    const XrXirInstruction *op = &body->instructions[i];
    uint32_t own = body->parameter_count + i;
    switch (op->op) {
    case XR_XIR_CALL_INDIRECT: case XR_XIR_INVOKE_RESULT: {
        /* The private copy can take the exact default type once the closure
         * proved its own result. Unknown and fixed inputs keep their bounds. */
        const SourceRootValue *input = &ctx->bodies[f].root_values[i];
        if (!ctx->bodies[f].default_expression || input->peer >= body->instruction_count ||
            input->declared != body->result || input->declared == op->type) return true;
        return source_root_settle_copy(ctx,f,own,input->peer,changed);
    }
    case XR_XIR_PHI: case XR_XIR_ARRAY_NEW:
        /* A frozen join has another type at once, so its type is read again. */
        for (uint32_t a = op->op == XR_XIR_PHI ? 1 : 0; a < op->args[1]; a += op->op == XR_XIR_PHI ? 2 : 1)
            if (!source_root_settle_value(ctx,f,i,body->operands[op->args[0] + a],
                op->op == XR_XIR_PHI ? op->type : xr_xir_array_element(&ctx->types,op->type),f,own,changed)) return false;
        return true;
    case XR_XIR_LOCAL_NEW:
        return source_root_settle_value(ctx,f,i,op->args[0],xr_xir_contents(&ctx->types,op->type),f,own,changed);
    case XR_XIR_PLACE_WRITE: {
        if (!source_root_is_binding(ctx,f,op->args[0])) return true;
        uint32_t binding = xr_xir_lent_place(body,op->args[0]);
        /* A frozen local takes later inferred writes at the same bound as
         * its initializer. Only its own private copies participate. */
        uint32_t local = binding - body->parameter_count, input = op->args[1] - body->parameter_count;
        const SourceRootValue *roots = ctx->bodies[f].root_values;
        if (local < body->instruction_count && input < body->instruction_count &&
            roots[local].kind == 3 && roots[input].kind == 2 && roots[input].peer == binding &&
            !source_root_settle_copy(ctx,f,source_root_join_origin(ctx,f,op->args[1]),op->args[1],changed)) return false;
        return source_root_settle_value(ctx,f,i,op->args[1],xr_xir_contents(&ctx->types,source_root_operand(ctx,f,binding)),
            f,binding,changed);
    }
    case XR_XIR_RETURN:
        return !ctx->bodies[f].refines_result ||
            source_root_settle_value(ctx,f,i,op->args[0],body->result,f,UINT32_MAX,changed);
    case XR_XIR_FUNCTION_REF: case XR_XIR_GENERATOR_NEW: {
        uint32_t target = (uint32_t)op->immediate;
        for (uint32_t p = 0; p < ctx->bodies[target].root_capture_count; ++p)
            if (!source_root_settle_value(ctx,f,i,body->operands[op->args[0] + p],
                ctx->functions[target].parameters[p],target,p,changed)) return false;
        return true;
    }
    default: return true;
    }
}

/* Runs once no type changes any more. Values that could not convert to what
 * they meet have different types still. The types that they were given do
 * match, so they get those back, and the refinement goes on from there. */
static bool source_root_settle(SourceContext *ctx, bool *changed) {
    const SourceRootFlow *flow = ctx->root_flow;
    for (uint32_t f = 0; f < ctx->function_count; ++f) {
        if (!ctx->bodies[f].root_values) continue;
        for (uint32_t i = 0; i < ctx->functions[f].instruction_count; ++i)
            if (!source_root_settle_instruction(ctx,f,i,changed)) return false;
    }
    for (uint32_t slot = 0; slot < ctx->slot_count; ++slot) {
        uint32_t first = flow->slot_heads[slot], differs = first;
        while (differs != UINT32_MAX && source_root_operand(ctx,flow->slots[differs].function,flow->slots[differs].value) ==
            ctx->slots[slot].type) differs = flow->slots[differs].next;
        if (differs == UINT32_MAX) continue;
        bool frozen = false;
        for (uint32_t e = first; e != UINT32_MAX; e = flow->slots[e].next)
            if (!source_root_freeze_value(ctx,flow->slots[e].function,flow->slots[e].value,&frozen)) return false;
        if (!frozen) return source_root_differs(ctx,flow->slots[differs].function,flow->slots[differs].value);
        *changed = true;
    }
    return source_root_freeze_origins(ctx,changed);
}
