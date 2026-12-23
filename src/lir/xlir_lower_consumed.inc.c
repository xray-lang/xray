/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_consumed.inc.c - Dead arguments hand their owner to a consuming twin
 *
 * KEY CONCEPT:
 *   A borrowing body copies a managed formal that it binds, assigns, returns
 *   or passes on to another consumer. Its consuming twin receives that one
 *   reference from the caller instead. Owner elision can replace a fresh copy
 *   with a dead caller owner. A checked Array take already supplies that owner
 *   and enters the same consuming ABI directly.
 */
static bool lower_managed_copy(LowerFunction *, uint32_t, XrLirValue, XrLirValue *);

enum { LOWER_FORMAL_BORROWED, LOWER_FORMAL_CONSUMABLE, LOWER_FORMAL_CONSUMED, LOWER_FORMAL_ARRAY_MOVE };

static bool lower_formal_consumed(uint8_t mode) {
    return mode == LOWER_FORMAL_CONSUMED || mode == LOWER_FORMAL_ARRAY_MOVE;
}

static bool lower_array_formal_adopted(const LowerFunction *f, uint32_t p) {
    return f->consuming && f->owner->consumed[f->owner->function][p] == LOWER_FORMAL_ARRAY_MOVE;
}

static bool lower_consuming_candidate(Lower *c, uint32_t index) {
    const XrXirFunction *f = &c->source->functions[index];
    const XrXirFunctionIdentity *identity = &c->source->declarations->functions[index];
    if (!c->active[index] || !f->block_count || lower_core_assertion(c, index) ||
        (c->library.symbol && index == c->library.function) || lower_function_error(c, index) ||
        c->initializer_owner[index] != UINT32_MAX || identity->capture_count ||
        (c->closure_types && c->closure_types[index]))
        return false;
    return true;
}
static bool lower_consumable_formal(Lower *c, uint32_t index, uint32_t p) {
    const XrXirFunction *f = &c->source->functions[index];
    if (c->owned_bindings && c->owned_bindings[index] && c->owned_bindings[index][p]) return false;
    XrLirType type = lower_type(c, f->parameters[p]);
    return xr_lir_consumable_type(type) &&
        xr_lir_identity_free_owner(type, type == XR_LIR_ARRAY ? lower_array_element(c, f->parameters[p]) : 0);
}
static bool lower_direct_call(const Lower *c, uint32_t function, uint32_t instruction) {
    const XrXirInstruction *op = &c->source->functions[function].instructions[instruction];
    return op->op == XR_XIR_CALL && op->immediate >= 0 && (uint64_t)op->immediate < c->source->function_count &&
        !lower_class_call(c, function, instruction) && !lower_core_builtin(c, (uint32_t)op->immediate) &&
        !lower_core_assertion(c, (uint32_t)op->immediate);
}

/* A formal is consumed when some use takes an owner from it: a binding
 * initializer, an assignment, a return, a merge, or a consumed argument of
 * another twin. The last rule is closed by fixpoint over the call graph. */
static bool lower_consumed_use(const Lower *c, uint32_t function, uint32_t instruction, uint32_t a) {
    const XrXirInstruction *op = &c->source->functions[function].instructions[instruction];
    switch (op->op) {
    case XR_XIR_CELL_NEW: return a == 0;
    case XR_XIR_CELL_WRITE: return a == 1;
    case XR_XIR_RETURN: case XR_XIR_PHI: return true;
    case XR_XIR_CALL: {
        if (!lower_direct_call(c, function, instruction)) return false;
        const uint8_t *callee = c->consumed[op->immediate];
        return callee && a < c->source->functions[op->immediate].parameter_count &&
            callee[a] == LOWER_FORMAL_CONSUMED;
    }
    default: return false;
    }
}

static bool lower_consumed_inventory(Lower *c) {
    uint32_t count = c->source->function_count;
    c->consumed = lower_alloc(c, count, sizeof(*c->consumed));
    c->consuming = lower_alloc(c, count, sizeof(*c->consuming));
    if (count && (!c->consumed || !c->consuming)) return false;
    for (uint32_t f = 0; f < count; ++f) {
        if (!lower_consuming_candidate(c, f)) continue;
        const XrXirFunction *body = &c->source->functions[f];
        /* All consuming entries receive a transferred owner through the ordinary
         * call ABI. Scheduler step arguments are borrowed through the first park. */
        XrXirFunctionEffects control = {0};
        if (xr_xir_compile_specialization_control(c->request->closed, f, &control) != XR_XIR_OK ||
            control.suspend != XR_XIR_EFFECT_NONE) continue;
        if (body->consume_parameter_count) {
            /* Keep the existing entry ABI for targets with any unsupported
             * declared move. Synchronous calls to the twin adopt every declared owner. */
            bool eligible = true;
            for (uint32_t i = 0; i < body->consume_parameter_count && eligible; ++i) {
                uint32_t p = body->consume_parameters[i];
                eligible = lower_type(c, body->parameters[p]) == XR_LIR_ARRAY && lower_consumable_formal(c, f, p);
            }
            if (!eligible) continue;
            c->consumed[f] = lower_alloc(c, body->parameter_count, 1);
            if (!c->consumed[f]) return false;
            for (uint32_t i = 0; i < body->consume_parameter_count; ++i)
                c->consumed[f][body->consume_parameters[i]] = LOWER_FORMAL_ARRAY_MOVE;
            continue;
        }
        for (uint32_t p = 0; p < body->parameter_count; ++p) {
            if (!lower_consumable_formal(c, f, p)) continue;
            if (!c->consumed[f]) {
                c->consumed[f] = lower_alloc(c, body->parameter_count, 1);
                if (!c->consumed[f]) return false;
            }
            c->consumed[f][p] = LOWER_FORMAL_CONSUMABLE;
        }
        if (!c->consumed[f]) continue;
        /* A checked call must be able to borrow the original formal on both
         * outcomes. A consuming twin would adopt that reference at entry. */
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            const XrXirInstruction *call = &body->instructions[i];
            if (call->op != XR_XIR_INVOKE && call->op != XR_XIR_INVOKE_INDIRECT) continue;
            const LowerClassCall *method = lower_invoke_method(c, body, call);
            uint32_t argument_count = call->args[1] + (method != NULL);
            for (uint32_t a = 0; a < argument_count; ++a) {
                uint32_t argument = lower_invoke_argument(body, call, method, a);
                if (lower_invoke_borrows_formal(c, body, argument, xr_xir_operand_type(body, argument)))
                    c->consumed[f][argument] = LOWER_FORMAL_BORROWED;
            }
        }
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t f = 0; f < count; ++f) {
            if (!c->consumed[f]) continue;
            const XrXirFunction *body = &c->source->functions[f];
            for (uint32_t i = 0; i < body->instruction_count; ++i) {
                const XrXirInstruction *op = &body->instructions[i];
                uint32_t operands = lower_operand_count(body, op);
                for (uint32_t a = op->op == XR_XIR_PHI ? 1u : 0u; a < operands; a += op->op == XR_XIR_PHI ? 2u : 1u) {
                    uint32_t value = lower_operand_at(body, op, a);
                    if (value >= body->parameter_count || c->consumed[f][value] != LOWER_FORMAL_CONSUMABLE ||
                        !lower_consumed_use(c, f, i, a)) continue;
                    c->consumed[f][value] = LOWER_FORMAL_CONSUMED;
                    changed = true;
                }
            }
        }
    }
    /* Only functions some direct call reaches need a twin. */
    uint8_t *called = lower_alloc(c, count, 1);
    if (count && !called) return false;
    for (uint32_t g = 0; g < count; ++g) {
        if (!c->active[g]) continue;
        const XrXirFunction *body = &c->source->functions[g];
        for (uint32_t i = 0; i < body->instruction_count; ++i)
            if (lower_direct_call(c, g, i)) called[body->instructions[i].immediate] = 1;
    }
    for (uint32_t f = 0; f < count; ++f) {
        bool any = false;
        for (uint32_t p = 0; c->consumed[f] && p < c->source->functions[f].parameter_count; ++p)
            any |= lower_formal_consumed(c->consumed[f][p]);
        if (!any || !called[f]) {
            xr_free(c->consumed[f]);
            c->consumed[f] = NULL;
        }
    }
    xr_free(called);
    return true;
}

static bool lower_declare_consuming(Lower *c, uint32_t index) {
    const uint8_t *formals = c->consumed[index];
    if (!formals) return true;
    const XrXirFunction *f = &c->source->functions[index];
    uint32_t *consumed = lower_alloc(c, f->parameter_count, sizeof(*consumed)), count = 0;
    if (!consumed) return false;
    for (uint32_t p = 0; p < f->parameter_count; ++p)
        if (lower_formal_consumed(formals[p])) consumed[count++] = p;
    bool good = lower_declare_function(c, index, consumed, count, &c->consuming[index]);
    xr_free(consumed);
    return good;
}

static bool lower_owner_take(XrXirOp op) {
    return op == XR_XIR_VALUE_TAKE || op == XR_XIR_CELL_TAKE;
}

/* VALUE leaves its binding, and the owner goes with it. Renaming emits
 * nothing: whoever would have released the binding now releases the result,
 * on every edge it reaches. Only a formal that the caller still owns has no
 * owner of its own to give away. */
static bool lower_taken_owner(LowerFunction *f, uint32_t b, uint32_t value, XrLirValue *owner) {
    Lower *c = f->owner;
    XrLirValue source = {0};
    if (!lower_value(f, value, &source)) return false;
    *owner = source;
    if (value >= f->source->parameter_count || lower_array_formal_adopted(f, value) ||
        lower_formal_copied(c, f->source->parameters[value]) ||
        !lower_managed_type(c, lower_type(c, f->source->parameters[value]))) return true;
    return lower_managed_copy(f, b, source, owner) && lower_fail_runtime_forward(f, b, owner, 1);
}

/* Select the twin and supply one owner for each consumed formal. */
static bool lower_consuming_call(LowerFunction *f, uint32_t b, const XrXirInstruction *call,
    XrLirValue *arguments, XrLirFunction *selected) {
    Lower *c = f->owner;
    uint32_t callee = (uint32_t)call->immediate;
    if (!c->consuming || !c->consuming[callee].id) return true;
    *selected = c->consuming[callee];
    for (uint32_t p = 0; p < c->source->functions[callee].parameter_count; ++p) {
        uint8_t mode = c->consumed[callee][p];
        if (!lower_formal_consumed(mode)) continue;
        if (mode == LOWER_FORMAL_ARRAY_MOVE) {
            uint32_t argument = lower_operand_at(f->source, call, p);
            if (argument >= f->source->parameter_count &&
                lower_owner_take(f->source->instructions[argument - f->source->parameter_count].op)) continue;
        }
        XrLirValue copy = {0};
        if (!lower_managed_copy(f, b, arguments[p], &copy)) return false;
        arguments[p] = copy;
    }
    return true;
}

/* The entry block adopts each consumed formal before any other use. */
static bool lower_adopt_formals(LowerFunction *f) {
    Lower *c = f->owner;
    const uint8_t *formals = f->consuming ? c->consumed[c->function] : NULL;
    for (uint32_t p = 0; p < f->source->parameter_count; ++p) {
        bool moved = lower_moved_ref_adopted(c, f->source, p);
        if (!moved && (!formals || !lower_formal_consumed(formals[p]))) continue;
        XrLirValue formal = f->values[p];
        XrLirInstruction adopt = {.op = XR_LIR_PARAMETER_ADOPT,
            .type = moved ? XR_LIR_ARRAY : lower_type(c, f->source->parameters[p]),
            .operands = &formal, .operand_count = 1, .source = lower_source(c)};
        if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[0], &adopt, &f->values[p]))) return false;
    }
    return true;
}
