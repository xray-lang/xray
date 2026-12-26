/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_consumed.inc.c - Dead arguments hand their owner to a consuming twin
 *
 * KEY CONCEPT:
 *   A formal declared `move` is owned by the callee from its first instruction
 *   on. The caller hands its owner over at the call, and the body releases it,
 *   returns it or passes it on.
 *   A function without such a formal borrows its arguments. Where its body
 *   copies one that it binds, assigns, returns or passes on, a consuming twin
 *   receives the reference instead, and owner elision replaces the copy made
 *   for the call with a caller owner that dies there.
 */
static bool lower_managed_copy(LowerFunction *, uint32_t, XrLirValue, XrLirValue *);
static bool lower_reads_binding(const LowerFunction *, uint32_t, uint32_t);
static bool lower_ends_behind(const LowerFunction *, uint32_t, uint32_t, uint32_t);
static bool lower_released_type(const Lower *, XrXirType);

enum { LOWER_FORMAL_BORROWED, LOWER_FORMAL_CONSUMABLE, LOWER_FORMAL_CONSUMED };

/* Whether the entry of this body, or of its twin, takes the owner of formal P. */
static bool lower_formal_adopted(const Lower *c, uint32_t index, bool twin, uint32_t p) {
    const XrXirFunction *f = &c->source->functions[index];
    if (twin) return c->consumed[index][p] == LOWER_FORMAL_CONSUMED;
    if (!c->adopting || !c->adopting[index]) return false;
    for (uint32_t i = 0; i < f->consume_parameter_count; ++i)
        if (f->consume_parameters[i] == p)
            return xr_lir_block_owner_type(c->module, lower_type(c, f->parameters[p]));
    return false;
}

static bool lower_consumed_formals(Lower *c, uint32_t index, bool twin, uint32_t *count, uint32_t **output) {
    uint32_t parameters = c->source->functions[index].parameter_count;
    uint32_t *formals = *output = lower_alloc(c, parameters, sizeof(*formals));
    if (parameters && !formals) return false;
    for (uint32_t p = 0; p < parameters; ++p)
        if (lower_formal_adopted(c, index, twin, p)) formals[(*count)++] = p;
    return true;
}

/* A function value keeps the convention its signature declares, so a closure
 * adopts only the formals it declares `move`. */
static bool lower_consuming_candidate(Lower *c, uint32_t index) {
    const XrXirFunction *f = &c->source->functions[index];
    const XrXirFunctionIdentity *identity = &c->source->declarations->functions[index];
    if (!c->active[index] || !f->block_count || lower_core_assertion(c, index) ||
        (c->library.symbol && index == c->library.function) ||
        c->initializer_owner[index] != UINT32_MAX || (!f->consume_parameter_count &&
            (identity->capture_count || (c->closure_types && c->closure_types[index]))))
        return false;
    return true;
}
static bool lower_consumable_formal(Lower *c, uint32_t index, uint32_t p) {
    const XrXirFunction *f = &c->source->functions[index];
    /* An environment in the frame borrows what it captures from a caller. */
    for (uint32_t i = 0; i < f->instruction_count; ++i)
        for (uint32_t a = 0; f->instructions[i].op == XR_XIR_FUNCTION_REF && a < f->instructions[i].args[1]; ++a)
            if (f->operands[f->instructions[i].args[0] + a] == p) return false;
    return xr_lir_identity_free_owner(lower_type(c, f->parameters[p]), lower_array_element(c, f->parameters[p]));
}
static bool lower_direct_call(const Lower *c, uint32_t function, uint32_t instruction) {
    const XrXirInstruction *op = &c->source->functions[function].instructions[instruction];
    return op->op == XR_XIR_CALL && op->immediate >= 0 && (uint64_t)op->immediate < c->source->function_count &&
        !lower_class_call(c, function, instruction) && !lower_core_builtin(c, (uint32_t)op->immediate) &&
        !lower_core_assertion(c, (uint32_t)op->immediate);
}

/* Whether OP gives the containers in its value storage of their own. */
static bool lower_separates(const Lower *c, const XrXirInstruction *op) {
    return op->op == XR_XIR_COPY && op->immediate == XR_XIR_COPY_SEPARATE &&
        xr_lir_internal_storage_type(c->module, lower_type(c, op->type));
}
/* The copy at I stands right in front of the new binding that keeps it. */
static bool lower_copies_into_binding(const Lower *c, const XrXirFunction *f, uint32_t i) {
    const XrXirInstruction *op = &f->instructions[i];
    return op->op == XR_XIR_COPY && !lower_separates(c, op) && i + 1 < f->instruction_count && xr_xir_op_starts_binding(op[1].op) &&
        op[1].args[op[1].op == XR_XIR_PLACE_INIT] == f->parameter_count + i && op->type == xr_xir_operand_type(f, op->args[0]);
}
/* Owner elision joins such a copy with its binding when the owner has no
 * identity. For any other owner the two are one store here, which holds a
 * reference of its own. */
static bool lower_stores_copy(const Lower *c, const XrXirFunction *f, uint32_t i) {
    XrXirType type = f->instructions[i].type;
    return lower_copies_into_binding(c, f, i) && !xr_lir_identity_free_owner(lower_type(c, type), lower_array_element(c, type));
}

/* A formal is consumed when some use takes an owner from it: a binding
 * initializer, an assignment, a return, a merge, or a consumed argument of
 * another twin. The last rule is closed by fixpoint over the call graph. */
static bool lower_consumed_use(const Lower *c, uint32_t function, uint32_t instruction, uint32_t a) {
    const XrXirFunction *body = &c->source->functions[function];
    const XrXirInstruction *op = &body->instructions[instruction];
    switch (op->op) {
    case XR_XIR_COPY: return lower_copies_into_binding(c, body, instruction);
    case XR_XIR_PLACE_WRITE:
        return a == 1 && lower_binding_contents(c, &c->source->functions[function], op->args[0]) != XR_XIR_NEVER;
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
    c->adopting = lower_alloc(c, count, 1);
    if (count && (!c->consumed || !c->consuming || !c->adopting)) return false;
    for (uint32_t f = 0; f < count; ++f) {
        if (!lower_consuming_candidate(c, f)) continue;
        const XrXirFunction *body = &c->source->functions[f];
        /* An Iterator keeps the arguments of its body and passes them again. */
        if (body->consume_parameter_count) {
            c->adopting[f] = !lower_generator_body(c, f);
            continue;
        }
        XrXirFunctionEffects control = {0};
        if (xr_xir_compile_specialization_control(c->request->closed, f, &control) != XR_XIR_OK ||
            control.suspend != XR_XIR_EFFECT_NONE || lower_function_error(c, f)) continue;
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
                uint32_t operands = lower_operand_count(c, body, op);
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
            any |= c->consumed[f][p] == LOWER_FORMAL_CONSUMED;
        if (!any || !called[f]) {
            xr_free(c->consumed[f]);
            c->consumed[f] = NULL;
        }
    }
    xr_free(called);
    return true;
}

static bool lower_declare_consuming(Lower *c, uint32_t index) {
    return !c->consumed[index] || lower_declare_function(c, index, true, &c->consuming[index]);
}

static bool lower_store_takes(const LowerFunction *f, const XrXirInstruction *op) {
    uint32_t at = (uint32_t)(op - f->source->instructions);
    return xr_xir_op_starts_binding(op->op) && !(at && lower_stores_copy(f->owner, f->source, at - 1));
}

/* Where the owner of VALUE stands: its own name, or the state that carries it
 * from block to block. Blocks are not made in the order in which they run, so
 * giving a carried owner away empties the state of this block and keeps the
 * name, which a block made later still looks up. */
static XrLirValue *lower_owner_slot(LowerFunction *f, uint32_t value) {
    uint32_t state = f->array_values ? f->array_values[value] : UINT32_MAX;
    return state == UINT32_MAX ? &f->values[value] : &f->current[state];
}

/* No owner stands behind a function value of static storage or of a caller. */
static bool lower_unowned_function(const LowerFunction *f, XrLirValue value) {
    return xr_lir_function_owner_type(f->owner->module, lower_value_type(f, value)) && lower_unowned_value(f, value);
}

/* VALUE leaves its binding, and the owner goes with it. Renaming emits
 * nothing: whoever would have released the binding now releases the result,
 * on every edge it reaches. Only a formal that the caller still owns, or a
 * read that names its binding, has no owner of its own to give away. */
static bool lower_taken_owner(LowerFunction *f, uint32_t b, uint32_t value, XrLirValue *owner) {
    Lower *c = f->owner;
    XrLirValue source = {0};
    if (!lower_value(f, value, &source)) return false;
    *owner = source;
    if (!lower_managed_type(c, lower_value_type(f, source))) return true;
    if (lower_unowned_function(f, source))
        return lower_frame_closure(f, source) ||
            (lower_managed_copy(f, b, source, owner) && lower_fail_runtime_forward(f, b, owner, 1));
    /* A Task handle keeps the value of its constructor under every name. */
    if (xr_lir_task_handle(lower_value_type(f, source))) return true;
    if (value >= f->source->parameter_count && lower_reads_binding(f, value, source.id))
        return lower_managed_copy(f, b, source, owner) && lower_fail_runtime_forward(f, b, owner, 1);
    if (value >= f->source->parameter_count || lower_formal_adopted(c, c->function, f->consuming, value) ||
        !lower_managed_type(c, lower_type(c, f->source->parameters[value]))) {
        /* The state that carried the value on holds nothing from here. */
        if (f->array_values && f->array_values[value] != UINT32_MAX) *lower_owner_slot(f, value) = (XrLirValue){0};
        return true;
    }
    return lower_managed_copy(f, b, source, owner) && lower_fail_runtime_forward(f, b, owner, 1);
}

/* The value a physical Cell receives from operand A. A Cell keeps a
 * reference of its own, so a taken owner is released right after the store. */
static bool lower_stored_owner(LowerFunction *f, uint32_t b, const XrXirInstruction *op, uint32_t a,
    XrLirValue *value) {
    if (!lower_value(f, op->args[a], value)) return false;
    return !lower_store_takes(f, op) || lower_unowned_function(f, *value) ||
        lower_taken_owner(f, b, op->args[a], value);
}
static bool lower_stored_release(LowerFunction *f, uint32_t b, const XrXirInstruction *op, XrLirValue value) {
    Lower *c = f->owner;
    if (!lower_store_takes(f, op) || !value.id || !lower_managed_type(c, lower_value_type(f, value)) ||
        lower_unowned_function(f, value)) return true;
    XrLirInstruction drop = {.op = lower_drop_operation(lower_value_type(f, value)), .type = XR_LIR_UNIT,
        .operands = &value, .operand_count = 1, .source = lower_source(c)};
    return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &drop));
}

/* Whether an operation that takes VALUE gets the OWNER that stands for it.
 * Checked never uses a value again once something took it. Every read of a
 * literal makes an owner, and what only names another owner gives a copy. */
static bool lower_owner_leaves(LowerFunction *f, uint32_t value, XrLirValue owner) {
    if (lower_literal(f, value)) return true;
    return value < f->source->parameter_count ? lower_formal_adopted(f->owner, f->owner->function, f->consuming, value) :
        !lower_unowned_value(f, owner) && !lower_reads_binding(f, value, owner.id);
}

/* Whether the operation at I may take the OWNER that stands for VALUE, since
 * VALUE ends there. Its later release then finds nothing. */
static bool lower_ends_here(LowerFunction *f, uint32_t b, uint32_t i, uint32_t value, XrLirValue owner) {
    if (!lower_managed_type(f->owner, lower_value_type(f, owner)) || !lower_owner_leaves(f, value, owner) ||
        (!lower_literal(f, value) && !lower_ends_behind(f, b, i, value))) return false;
    *lower_owner_slot(f, value) = (XrLirValue){0};
    return true;
}

/* Whether nothing reads what the operation at I makes, and it ends at once. */
static bool lower_result_dropped(LowerFunction *f, uint32_t b, uint32_t i, bool *dropped) {
    if (!lower_reference_uses(f->owner, f->source, &f->reference_uses)) return false;
    *dropped = !f->reference_uses[i] && (!lower_released_type(f->owner, f->source->instructions[i].type) ||
        lower_ends_behind(f, b, i, f->source->parameter_count + i));
    return true;
}

/* RESULT of the operation at I names what VALUE names. That is the same value
 * when nothing owns it here, and when VALUE ends there. */
static bool lower_same_value(LowerFunction *f, uint32_t b, uint32_t i, uint32_t value, XrLirValue owner, uint32_t result) {
    XrLirType type = lower_value_type(f, owner);
    if (!lower_ends_here(f, b, i, value, owner) && lower_managed_type(f->owner, type) &&
        !lower_unowned_function(f, owner)) return false;
    f->values[result] = owner;
    return true;
}

/* Supply one owner for each argument that leaves with the call. A METHOD has
 * its receiver, and an indirect call the function value, as the first of the
 * COUNT arguments. */
static bool lower_consuming_call(LowerFunction *f, uint32_t b, const XrXirInstruction *call,
    const LowerClassCall *method, XrLirValue *arguments, uint32_t count, XrLirFunction *selected) {
    Lower *c = f->owner;
    bool indirect = !method && (call->op == XR_XIR_CALL_INDIRECT || call->op == XR_XIR_INVOKE_INDIRECT);
    bool twin = !method && !indirect && !xr_xir_op_is_spawn(call->op) && c->consuming &&
        c->consuming[call->immediate].id;
    if (twin) *selected = c->consuming[call->immediate];
    for (uint32_t p = 0; p < call->args[1] + (method != NULL); ++p) {
        uint32_t operand = lower_invoke_argument(f->source, call, method, p);
        if (!(twin ? lower_formal_adopted(c, (uint32_t)call->immediate, true, p) :
                lower_call_consumes(c, f->source, call, method, p))) continue;
        XrLirValue *argument = &arguments[p + indirect];
        /* A Task handle keeps the value of its constructor under every name. */
        if (!twin && (xr_lir_task_handle(lower_value_type(f, *argument)) || lower_owner_leaves(f, operand, *argument))) continue;
        XrLirValue copy = {0};
        if (!lower_managed_copy(f, b, *argument, &copy)) return false;
        *argument = copy;
        if (!lower_fail_runtime_forward(f, b, arguments, count)) return false;
    }
    return true;
}

/* Puts each argument that needs one into an Array that leaves with the spawn.
 * A scoped spawn has its group as the FIRST argument. */
static bool lower_task_arguments(LowerFunction *f, uint32_t b, const XrXirInstruction *op, XrLirValue *arguments) {
    Lower *c = f->owner;
    const XrXirFunction *worker = &c->source->functions[op->immediate];
    const uint32_t first = xr_xir_op_is_scoped_spawn(op->op);
    for (uint32_t p = 0; p < worker->parameter_count; ++p) {
        if (!lower_task_boxes(c, lower_type(c, worker->parameters[p]))) continue;
        if (!lower_task_wrap(c, f->blocks[b], lower_array_row(c, worker->parameters[p]), lower_source(c),
                lower_call_consumes(c, f->source, op, NULL, first + p), &arguments[first + p])) return false;
    }
    return true;
}

/* The entry block adopts each consumed formal before any other use. That
 * belongs to the declaration, not to an instruction of the body. */
static bool lower_adopt_formals(LowerFunction *f) {
    Lower *c = f->owner;
    c->instruction = UINT32_MAX;
    for (uint32_t p = 0; p < f->source->parameter_count; ++p) {
        if (!lower_formal_adopted(c, c->function, f->consuming, p)) continue;
        XrLirValue formal = f->values[p];
        XrLirInstruction adopt = {.op = XR_LIR_PARAMETER_ADOPT, .type = lower_value_type(f, formal),
            .operands = &formal, .operand_count = 1, .source = lower_source(c)};
        if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[0], &adopt, &f->values[p]))) return false;
    }
    return true;
}
