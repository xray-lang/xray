/*
 * xray - Lightweight typed scripting with native concurrency
 * https://xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_unwind.inc.c - A cancelled wait enters the cleanup tree of its block
 *
 * KEY CONCEPT:
 *   A block of Checked XIR names the first cleanup that a cancellation of its
 *   waits runs. The failure landing of such a wait keeps the owners which
 *   that cleanup still reads, retires the others and jumps there. The blocks
 *   of a tree are source blocks like any other. A block that landings or the
 *   end of an inner cleanup enter receives the failure status as its last
 *   parameter, and UNWIND at the root of the tree returns that status.
 */

/* Whether a cancelled task can stop at this operation. It is exact for the
 * operations that end a block and may be too wide for a call inside one. */
static bool lower_unwinds(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    switch (op->op) {
    /* A timed test may have passed its deadline where a loop repeats. */
    case XR_XIR_JUMP: case XR_XIR_BRANCH: case XR_XIR_RETURN:
        return lower_automatic_test_deadline(c, (uint32_t)(f - c->source->functions));
    case XR_XIR_CALL: case XR_XIR_INVOKE:
        return op->immediate < 0 || (uint64_t)op->immediate >= c->source->function_count ||
            lower_may_cancel(c, (uint32_t)op->immediate);
    case XR_XIR_CALL_INDIRECT: case XR_XIR_INVOKE_INDIRECT: {
        const LowerClassCall *method = lower_class_call(c, (uint32_t)(f - c->source->functions),
            (uint32_t)(op - f->instructions));
        if (method) {
            bool cancels = lower_may_cancel(c, method->callee - 1);
            for (uint32_t i = 0; i < method->override_count && !cancels; ++i)
                cancels = lower_may_cancel(c, method->overrides[i]);
            return cancels;
        }
        const XrXirTypeNode *signature = xr_xir_callable_signature(c->source->types,
            xr_xir_operand_type(f, (uint32_t)op->immediate));
        return !signature || !(signature->flags & XR_XIR_CALLABLE_NO_SUSPEND);
    }
    /* A pull runs its generator to the next element without a wait. */
    case XR_XIR_ITERATOR_HAS_NEXT: case XR_XIR_ITERATOR_NEXT: case XR_XIR_ITERATOR_NTH: return false;
    default: return xr_xir_instruction_may_cancel(op);
    }
}

/* One plus the block that a cancelled wait of block B enters, or zero. */
static uint32_t lower_unwind_block(const Lower *c, const XrXirFunction *f, uint32_t b) {
    const XrXirBlock *block = &f->blocks[b];
    if (!block->unwind || !lower_can_stop(c, (uint32_t)(f - c->source->functions))) return 0;
    for (uint32_t i = block->first; i < block->first + block->count; ++i)
        if (lower_unwinds(c, f, &f->instructions[i])) return block->unwind;
    return 0;
}
static uint32_t lower_unwind_target(const LowerFunction *f, uint32_t b) {
    return f->unwind.targets ? f->unwind.targets[b] : 0;
}
/* The same for the operation that ends block B, which lands exactly there. */
static uint32_t lower_unwind_terminator(const LowerFunction *f, uint32_t b) {
    uint32_t target = lower_unwind_target(f, b);
    const XrXirBlock *block = &f->source->blocks[b];
    const XrXirInstruction *term = &f->source->instructions[block->first + block->count - 1];
    if (!target || !lower_unwinds(f->owner, f->source, term)) return 0;
    /* Plain control flow stops a timed test only where the plan has a check. */
    bool plain = term->op == XR_XIR_JUMP || term->op == XR_XIR_BRANCH || term->op == XR_XIR_RETURN;
    return !plain || (f->deadline_checks && f->deadline_checks[b]) ? target : 0;
}
/* The tree of an operation whose block retires its dead owners before the
 * operation runs, so those that the tree reads must outlive it. */
static uint32_t lower_unwind_exit(const LowerFunction *f, uint32_t b) {
    const XrXirBlock *block = &f->source->blocks[b];
    const XrXirInstruction *term = &f->source->instructions[block->first + block->count - 1];
    bool retires = term->op == XR_XIR_TASK_AWAIT || term->op == XR_XIR_TASK_AWAIT_RESULT ||
        ((term->op == XR_XIR_INVOKE || term->op == XR_XIR_INVOKE_INDIRECT) &&
            lower_edge_count(f->owner, f->source, term) == 2);
    return retires ? lower_unwind_terminator(f, b) : 0;
}
/* Whether the block of a tree has a status parameter of its own. */
static bool lower_unwind_receives(const LowerFunction *f, uint32_t b) {
    return f->unwind.sources && f->unwind.sources[b] == b + 1;
}

/* Finds the blocks of the trees, those that only a cancellation reaches,
 * and the block whose parameter holds the status in each block of a tree. */
static bool lower_unwind_plan(LowerFunction *f) {
    LowerUnwind *unwind = &f->unwind;
    if (!unwind->targets) return true;
    Lower *c = f->owner;
    uint32_t count = f->source->block_count, depth = 0;
    unwind->sources = lower_alloc(c, count, sizeof(*unwind->sources));
    unwind->status = lower_alloc(c, count, sizeof(*unwind->status));
    unwind->optional = lower_alloc(c, count, 1);
    unwind->resumed = lower_alloc(c, count, 1);
    uint8_t *tree = lower_alloc(c, count, 1);
    if (!unwind->sources || !unwind->status || !unwind->optional || !unwind->resumed || !tree) {
        xr_free(tree);
        return false;
    }
    /* The traversal stack is idle between graph passes. */
    for (uint32_t b = 0; b < count; ++b) unwind->optional[b] = f->reachable[b] != 0;
    unwind->optional[0] = 0;
    f->stack[depth++] = 0;
    while (depth) {
        const XrXirInstruction *term = lower_term(c, f->source, f->stack[--depth]);
        for (uint32_t e = 0; e < lower_edge_count(c, f->source, term); ++e) {
            uint32_t target = term->targets[e];
            if (!unwind->optional[target]) continue;
            unwind->optional[target] = 0;
            f->stack[depth++] = target;
        }
    }
    for (uint32_t b = 0; b < count; ++b) {
        uint32_t target = f->reachable[b] ? unwind->targets[b] : 0;
        if (!target || tree[target - 1]) continue;
        tree[target - 1] = 1;
        unwind->sources[target - 1] = target;
        f->stack[depth++] = target - 1;
    }
    bool good = true;
    while (depth) {
        uint32_t b = f->stack[--depth];
        const XrXirInstruction *term = lower_term(c, f->source, b);
        good &= unwind->optional[b] != 0;
        bool cancelled = term->op == XR_XIR_SCOPE_JOIN && term->immediate == 2;
        if (cancelled) unwind->resumed[term->targets[0]] = 1;
        /* The error edge of a cancelled join leaves the tree. */
        uint32_t edges = cancelled ? 1 : lower_edge_count(c, f->source, term);
        for (uint32_t e = 0; e < edges; ++e) {
            uint32_t target = term->targets[e];
            if (tree[target]) continue;
            tree[target] = 1;
            f->stack[depth++] = target;
        }
    }
    for (uint32_t n = 0; n < f->ordered && good; ++n) {
        uint32_t b = f->order[n];
        if (!tree[b]) continue;
        const XrXirInstruction *term = lower_term(c, f->source, b);
        uint32_t edges = term->op == XR_XIR_SCOPE_JOIN && term->immediate == 2 ? 1 : lower_edge_count(c, f->source, term);
        for (uint32_t e = 0; e < edges && good; ++e) {
            uint32_t target = term->targets[e];
            if (!unwind->sources[target]) unwind->sources[target] = unwind->sources[b];
            else if (unwind->sources[target] != unwind->sources[b]) {
                good = f->next[target] > n;
                unwind->sources[target] = target + 1;
            }
        }
    }
    xr_free(tree);
    if (!good) lower_error(c, XR_LIR_VERIFY_ERROR, "ordinary control flow enters a cancellation cleanup");
    return good;
}

/* Records the Task owners that block TARGET can read: those that every entry
 * which made one brings alike. Of the others the names held at the entry
 * alone decide, and no block that all entries reach reads one. */
static void lower_unwind_tasks(LowerFunction *f, uint32_t target, const XrLirValue *states) {
    if (!f->unwind.tasks) return;
    for (uint32_t cell = 0; cell < f->cell_count; ++cell) {
        size_t at = (size_t)target * f->cell_count + cell;
        if (!f->live[at] || !lower_task_local(f, target, cell)) continue;
        XrLirValue *known = &f->unwind.tasks[at];
        if (!states[cell].id || known->id == UINT32_MAX) continue;
        if (known->id && known->id != states[cell].id) known->id = UINT32_MAX;
        else *known = states[cell];
    }
}

/* A block that only a cancellation reaches is built once something enters
 * it: a wait that turns out to never suspend leaves no way into its tree. */
static bool lower_unwind_follow(LowerFunction *f, uint32_t b) {
    if (!f->unwind.targets) return true;
    const XrXirInstruction *term = lower_term(f->owner, f->source, b);
    if (!term) return false;
    const XrLirValue *states = f->cell_count ? &f->states[(size_t)b * f->cell_count] : NULL;
    for (uint32_t e = 0; e < lower_edge_count(f->owner, f->source, term); ++e) {
        uint32_t target = term->targets[e];
        if (!lower_block_open(f, target)) return false;
        if (lower_unwind_receives(f, target)) lower_unwind_tasks(f, target, states);
    }
    uint32_t target = lower_unwind_terminator(f, b);
    if (!target) return true;
    lower_unwind_tasks(f, target - 1, states);
    return lower_block_open(f, target - 1);
}

/* The tree that the landing of the current operation enters, plus one. The
 * dispatch after a checked call that never suspends has none: no cancellation
 * arrives there, and a later pass removes that landing. */
static bool lower_unwind_landing(LowerFunction *f, uint32_t b, bool terminator, uint32_t *tree) {
    const XrXirInstruction *op = &f->source->instructions[f->owner->instruction];
    *tree = 0;
    if (!f->source->blocks[b].unwind) return true;
    if (lower_unwinds(f->owner, f->source, op)) *tree = lower_unwind_target(f, b);
    else if (terminator && (op->op == XR_XIR_INVOKE || op->op == XR_XIR_INVOKE_INDIRECT)) return true;
    return *tree || (lower_error(f->owner, XR_LIR_VERIFY_ERROR, "a cancelled wait lost its cleanup"), false);
}

static bool lower_owner_empty(LowerFunction *, XrLirBlock, uint32_t, XrLirValue *);
static bool lower_loan_take(LowerFunction *, XrLirBlock, uint32_t, XrLirValue *);
static bool lower_parts_return(LowerFunction *, XrLirBlock, const XrXirInstruction *, uint32_t, XrLirValue *);

/* Builds the jump from landing FAILURE into block TARGET of a tree. ORIGINS
 * names, for each owner the landing received after the status, the value it
 * has at the wait. KEPT marks those that move on into the tree. An owner that
 * this wait does not hold goes there empty. */
static bool lower_unwind_enter(LowerFunction *f, uint32_t target, XrLirBlock failure, const XrLirValue *origins,
    uint32_t count, XrLirValue status, XrLirInstruction *jump, uint8_t *kept) {
    Lower *c = f->owner;
    if (!f->blocks[target].id && f->active_entry.id)
        return lower_error(c, XR_LIR_VERIFY_ERROR, "a cancelled wait enters a cleanup without a body"), false;
    if (!lower_block_open(f, target)) return false;
    lower_unwind_tasks(f, target, f->current);
    uint32_t length = c->module->functions[f->function.id - 1].blocks[f->blocks[target].id - 1].parameter_count;
    XrLirValue *arguments = lower_alloc(c, length, sizeof(*arguments));
    if (!arguments) return false;
    *jump = (XrLirInstruction){.op=XR_LIR_BR,.type=XR_LIR_UNIT,.edge_count=1,
        .edges={{f->blocks[target], arguments, length}},.source=lower_source(c)};
    uint32_t position = 0;
    for (uint32_t cell = 0; cell < f->cell_count; ++cell) {
        if (!lower_block_state_parameter(f, target, cell)) continue;
        XrLirValue value = f->current[cell];
        if (!value.id) {
            if (f->loans[cell].id ? !lower_loan_take(f, failure, cell, &arguments[position++]) :
                !lower_owner_empty(f, failure, cell, &arguments[position++])) return false;
            continue;
        }
        const XrLirValueData *data = &c->module->functions[f->function.id - 1].values[value.id - 1];
        if (lower_managed_type(c, data->type) && !xr_lir_internal_unowned_value(&c->module->functions[f->function.id - 1], value.id)) {
            uint32_t slot = 0;
            while (slot < count && origins[slot].id != value.id) ++slot;
            if (slot == count || data->held)
                return lower_error(c, XR_LIR_VERIFY_ERROR, "a cancellation cleanup reads a retired owner"), false;
            kept[slot] = 1;
            if (!lower_build(c, xr_lir_block_parameter(c->module, failure, slot + 1, &value))) return false;
        }
        if (!lower_parts_return(f, failure, &f->source->instructions[c->instruction], cell, &value)) return false;
        arguments[position++] = value;
    }
    arguments[position++] = status;
    XR_DCHECK(position == length, "a landing supplies each parameter of its cleanup");
    return true;
}

/* The error type a cleanup's panic report names, or zero for an error whose
 * concrete type only its own value knows. */
static bool lower_replaced_error(LowerFunction *f, const XrXirInstruction *enter, XrLirValue *error, uint32_t *literal) {
    XrLirRecordIdentity identity = {0};
    XrLirLiteral metadata = {0};
    *literal = 0;
    if (!lower_value(f, enter->args[0], error)) return false;
    XrLirType type = lower_value_type(f, *error);
    if (!xr_lir_error_sum_identity(f->owner->module, type, &identity)) return true;
    if (!lower_build(f->owner, xr_lir_error_literal(f->owner->module, type, &metadata))) return false;
    *literal = metadata.id;
    return true;
}
static bool lower_unwind_effect(LowerFunction *f, uint32_t b, XrLirOp op, XrLirValue *operand, uint32_t literal) {
    XrLirInstruction effect = {.op=op,.type=XR_LIR_UNIT,.bits=literal,.operands=operand,
        .operand_count=operand != NULL,.source=lower_source(f->owner)};
    return lower_build(f->owner, xr_lir_emit_effect(f->owner->module, f->blocks[b], &effect));
}

/* The marks around one copy of a cleanup. A copy in a tree parks the
 * cancellation, a copy that an error passes through names that error for the
 * report of a panic, and each holds a further cancellation back. Only a
 * function that can be cancelled has one to hold back. */
static bool lower_unwind_instruction(LowerFunction *f, uint32_t b, uint32_t i, bool *handled) {
    const XrXirInstruction *op = &f->source->instructions[i];
    bool enters = op->op == XR_XIR_CLEANUP_ENTER || op->op == XR_XIR_CLEANUP_ENTER_ERROR;
    *handled = enters || op->op == XR_XIR_CLEANUP_EXIT || op->op == XR_XIR_CLEANUP_ABANDON;
    if (!*handled) return true;
    uint32_t token = enters ? f->source->parameter_count + i : op->args[0];
    const XrXirInstruction *enter = lower_place_definition(f->source, token);
    if (!enter || (enter->op != XR_XIR_CLEANUP_ENTER && enter->op != XR_XIR_CLEANUP_ENTER_ERROR))
        return lower_error(f->owner, XR_LIR_VERIFY_ERROR, "a cleanup ends without its own entry"), false;
    bool tree = enter->op == XR_XIR_CLEANUP_ENTER && enter->immediate == 1, masked = lower_can_cancel(f);
    XrLirValue error = {0};
    uint32_t literal = 0;
    if (enter->op == XR_XIR_CLEANUP_ENTER_ERROR && enters && !lower_replaced_error(f, enter, &error, &literal))
        return false;
    if (enters) {
        if (tree && !lower_unwind_effect(f, b, XR_LIR_UNWIND_BEGIN, NULL, 0)) return false;
        if (literal && !lower_unwind_effect(f, b, XR_LIR_REPLACED_ERROR_ENTER, &error, literal)) return false;
        if (literal) {
            if (!f->unwind.named) f->unwind.named = lower_alloc(f->owner, f->source->instruction_count, 1);
            if (!f->unwind.named) return false;
            f->unwind.named[i] = 1;
        }
        if (!masked) return true;
        XrLirInstruction mask = {.op=XR_LIR_CANCEL_MASK,.type=XR_LIR_I1,.source=lower_source(f->owner)};
        return lower_build(f->owner, xr_lir_emit_value(f->owner->module, f->blocks[b], &mask, &f->values[token]));
    }
    bool named = f->unwind.named && f->unwind.named[token - f->source->parameter_count];
    bool abandoned = op->op == XR_XIR_CLEANUP_ABANDON;
    return (!abandoned || !tree || lower_unwind_effect(f, b, XR_LIR_UNWIND_CONTINUE, NULL, 0)) &&
        (!masked || lower_unwind_effect(f, b, XR_LIR_CANCEL_UNMASK, &f->values[token], 0)) &&
        (!named || lower_unwind_effect(f, b, XR_LIR_REPLACED_ERROR_LEAVE, NULL, 0)) &&
        (!tree || lower_unwind_effect(f, b, XR_LIR_UNWIND_END, NULL, 0));
}
