/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_storage_calls.inc.c - Module storage needs across calls
 *
 * KEY CONCEPT:
 *   Propagate each storage requirement to callers through the reverse call graph.
 */
static bool lower_require_callers(Lower *c, size_t count, const size_t *heads, const XirCallUse *calls,
    uint8_t *states, uint8_t required) {
    if (!calls) return true;
    size_t *queue = lower_alloc(c, count, sizeof(*queue));
    if (!queue) return false;
    xir_require_callers(count, heads, calls, states, required, queue);
    xr_free(queue);
    return true;
}

/* The leading formals that a function value supplies: the captures of a
 * closure, or the receiver of a method. */
static uint32_t lower_capture_prefix(const Lower *c, uint32_t function) {
    const XrXirFunctionIdentity *identity = &c->source->declarations->functions[function];
    return identity->method_kind == XR_XIR_READ_METHOD ? 1 : identity->capture_count;
}

/* The captures of a generator stand in front of the arguments that its
 * Iterator takes. */
static uint32_t lower_passed_captures(const Lower *c, const XrXirInstruction *op) {
    return op->op == XR_XIR_GENERATOR_NEW ? c->source->declarations->functions[op->immediate].capture_count : 0;
}

static bool lower_storage_call(const Lower *c, const XrXirFunction *f,
    const XrXirInstruction *op, uint32_t *target) {
    if ((f->parameter_count && !f->parameters) ||
        op->immediate < 0 || (uint64_t)op->immediate >= c->source->function_count ||
        op->args[0] > f->operand_count || op->args[1] > f->operand_count - op->args[0] ||
        (op->args[1] && !f->operands)) return false;
    uint32_t callee = (uint32_t)op->immediate;
    const XrXirFunction *to = &c->source->functions[callee];
    bool reference = op->op == XR_XIR_FUNCTION_REF;
    uint32_t count = reference ? lower_capture_prefix(c, callee) : to->parameter_count;
    if (c->initializer_owner[callee] != UINT32_MAX || (!reference && op->type != to->result) ||
        op->args[1] != count || count > to->parameter_count || (to->parameter_count && !to->parameters)) return false;
    for (uint32_t a = 0; a < op->args[1]; ++a) {
        uint32_t value = f->operands[op->args[0] + a];
        if ((uint64_t)value >= (uint64_t)f->parameter_count + f->instruction_count) return false;
        /* The weakening does not change which declaration needs module state. */
        if (!lower_argument_fits(c, xr_xir_operand_type(f, value), to->parameters[a])) return false;
    }
    *target = callee;
    return true;
}

static bool lower_storage_target(const Lower *c, uint32_t caller, uint32_t instruction, uint32_t *target) {
    const LowerClassCall *method = lower_class_call(c,caller,instruction);
    if (method) {
        *target = method->callee - 1;
        return true;
    }
    const XrXirFunction *body = &c->source->functions[caller];
    const XrXirInstruction *op = &body->instructions[instruction];
    return (op->op == XR_XIR_CALL || op->op == XR_XIR_INVOKE || op->op == XR_XIR_FUNCTION_REF) &&
        lower_storage_call(c,body,op,target);
}

/* One trailing capability follows the reverse call and code-reference graph. Local SSA
 * Cells do not require module storage, and storage-free helpers keep their ABI. */
static bool lower_storage_closures(Lower *c) {
    uint32_t count = c->source->function_count;
    size_t *heads = lower_alloc(c, count, sizeof(*heads));
    XirCallUse *calls = NULL;
    size_t edges = 0;
    c->state_required = lower_alloc(c, count, 1);
    bool good = heads && c->state_required;
    if (!good) goto done;
    for (uint32_t f = 0; f < count; ++f) {
        heads[f] = SIZE_MAX;
        if (c->active_modules[c->source->declarations->functions[f].module] && !lower_class_calls_plan(c,f)) {
            good = false;
            goto done;
        }
        const XrXirFunction *body = &c->source->functions[f];
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            const XrXirInstruction *op = &body->instructions[i];
            if (op->op == XR_XIR_SLOT_PLACE || lower_keeps(c, op)) c->state_required[f] = 1;
            uint32_t target;
            if (lower_storage_target(c,f,i,&target)) {
                const LowerClassCall *method = lower_class_call(c, f, i);
                size_t extra = method ? method->override_count : 0;
                if (extra >= SIZE_MAX - edges) {
                    lower_error(c, XR_LIR_OUT_OF_MEMORY, "module call edge count overflow");
                    good = false;
                    goto done;
                }
                edges += 1 + extra;
            }
        }
    }
    calls = lower_alloc(c, edges, sizeof(*calls));
    if (edges && !calls) { good = false; goto done; }
    size_t at = 0;
    for (uint32_t f = 0; f < count; ++f) {
        const XrXirFunction *body = &c->source->functions[f];
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            uint32_t target;
            if (!lower_storage_target(c,f,i,&target)) continue;
            XR_DCHECK(at < edges, "the immutable call graph retains its counted edges");
            calls[at] = (XirCallUse){f, heads[target]};
            heads[target] = at++;
            const LowerClassCall *method = lower_class_call(c, f, i);
            for (uint32_t j = 0; method && j < method->override_count; ++j) {
                target = method->overrides[j];
                calls[at] = (XirCallUse){f, heads[target]};
                heads[target] = at++;
            }
        }
    }
    XR_DCHECK(at == edges, "the call graph includes every reference and override");
    good = lower_require_callers(c, count, heads, calls, c->state_required, 1);
done:
    xr_free(calls);
    xr_free(heads);
    return good;
}
