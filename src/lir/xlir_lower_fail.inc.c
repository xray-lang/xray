/*
 * xray - Lightweight typed scripting with native concurrency
 * https://xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_fail.inc.c - Failure edges after failure points
 *
 * A failure point ends its block with FAIL_STATUS and FAIL_BR. The normal
 * successor continues with the owners alive at the point. The failure
 * successor receives the status and the same owners, releases them in
 * reverse order of their definitions and leaves the function with the
 * status. Later instructions read the normal successor's parameters in place
 * of the original owners.
 *
 * The handler of an INVOKE's error edge starts the same way: its first
 * block reads the status the edge delivers. A business error reads zero and
 * continues into the handler with the error and the owners; any other
 * failure releases the owners and leaves. The error is not defined then, so
 * it is neither forwarded nor released on that edge.
 *
 * A held scalar Array or String crosses both edges as a view. The normal successor
 * continues the owner and the failure landing discards it exactly once.
 */

/* The release a failure landing applies to an owner of TYPE, or INVALID when
 * the owner cannot cross a failure edge. An Array crosses one only where a
 * panic handler can take the failure; elsewhere its function keeps the
 * implicit failure and its held views. */
static XrLirOp lower_fail_release(const LowerFunction *f, XrLirType type) {
    if (type == XR_LIR_ARRAY) return (!f->source || lower_task_recovered(f)) ? XR_LIR_ARRAY_DROP : XR_LIR_OP_INVALID;
    return xr_lir_internal_failure_release(f->owner->module, type);
}

static bool lower_physical_cell(const XrLirModule *, const XrLirFunctionData *, uint32_t);

/* Whether the function has made a physical Cell so far. A failure point can
 * own only a Cell made before it, so a function that has none yet needs no
 * pad on its edges. */
static bool lower_fail_cells(LowerFunction *f) {
    const XrLirFunctionData *function = &f->owner->module->functions[f->function.id - 1];
    for (; !f->cells_seen && f->cell_scan < function->value_count; ++f->cell_scan)
        f->cells_seen = lower_physical_cell(f->owner->module, function, f->cell_scan);
    return f->cells_seen;
}

/* Whether the function and block admit a failure edge at all. PADDED says
 * the edge enters a pad that drops the physical Cells its point owns. */
static bool lower_fail_admitted_padded(const LowerFunction *f, uint32_t b, bool padded) {
    /* Outside every recovery boundary a failure never comes back as a panic
     * status, and a business error leaves through its INVOKE edge. */
    if (lower_source_fast(f->owner, (uint32_t)(f->source - f->owner->source->functions))) return false;
    const XrLirFunctionData *function = &f->owner->module->functions[f->function.id - 1];
    /* Physical bindings stay in their defining homes. A pad retires only
     * the bindings already constructed at this point, except those still
     * needed by the handler. A plain edge cannot perform that transfer. */
    if (f->managed_cells && !(padded && lower_task_recovered(f))) return false;
    /* In a recovered function so is a Task binding, whose owner is the
     * constructor's own value, and a binding whose value a landing can
     * release, or that owns nothing. */
    for (uint32_t cell = 0; cell < f->cell_count; ++cell) {
        XrLirType type = f->cell_types[cell];
        if (lir_pod_scalar(type) < XR_POD_SCALAR_COUNT || type == XR_LIR_STRING) continue;
        if (!lower_task_recovered(f) || !(xr_lir_task_handle(type) || !xr_lir_block_owner_type(f->owner->module, type) ||
            lower_fail_release(f, type) != XR_LIR_OP_INVALID)) return false;
    }
    /* A physical Cell is dropped by the pad of each edge. A captured
     * identity retires when the landing leaves its lexical extent. */
    for (uint32_t block = 0; block < function->block_count; ++block)
        for (uint32_t i = 0; i < function->blocks[block].instruction_count; ++i) {
            const XrLirInstructionView *v = &function->blocks[block].instructions[i].view;
            if (v->op == XR_LIR_CELL_NEW && v->type != XR_LIR_I64_CELL && !(padded && lower_task_recovered(f) &&
                (lower_physical_cell(f->owner->module, function, v->result - 1) ||
                    xr_lir_cell_value_type(f->owner->module, v->type, NULL)))) return false;
        }
    /* Automatic deadlines guard backedges and ordinary returns. A failed
     * action leaves through the status landing with its failure intact. */
    /* A landing runs active cleanup code only where a handler can be active.
     * A cleanup body lands only where its owner escalates the failure. */
    uint32_t body = (uint32_t)(f->source - f->owner->source->functions);
    bool cleanup = function->cleanup_owner && !(f->owner->cleanup_landed && f->owner->cleanup_landed[body]);
    return (!f->source->blocks[b].frontier || f->owner->recovery) && !cleanup && !function->strict_utf8 &&
        !function->test_error_boundary && (!function->generator || lower_task_recovered(f)) &&
        (!f->local_tasks || lower_task_recovered(f)) &&
        (!f->array_cells.count || lower_task_recovered(f)) && (!f->deadline_checks || lower_task_recovered(f));
}
static bool lower_fail_admitted(const LowerFunction *f, uint32_t b) {
    return lower_fail_admitted_padded(f, b, false);
}

static bool lower_fail_point_blocks(LowerFunction *);

/* Collects the live owners of the current block, or reports that one of its
 * values cannot cross a failure edge. */
static bool lower_fail_owners(LowerFunction *f, XrLirBlock entry, uint32_t error, LowerGuardOwners *owners,
    bool *admitted) {
    Lower *c = f->owner;
    const XrLirFunctionData *function = &c->module->functions[f->function.id - 1];
    const XrLirBlockData *block = &function->blocks[entry.id - 1];
    *admitted = false;
    for (uint32_t i = 0; i < block->instruction_count; ++i) {
        const XrLirInstructionView *v = &block->instructions[i].view;
        /* A field read borrows from its sum only inside the block. Lowering
         * copies it into an owner of its own at once; a borrow that nothing
         * else reads is dead by the failure point. */
        if (v->op == XR_LIR_SUM_GET && v->result && xr_lir_block_owner_type(c->module, v->type)) {
            if (i + 1 >= block->instruction_count) return true;
            const XrLirInstructionView *copy = &block->instructions[i + 1].view;
            if (copy->op != lower_retain_operation(v->type) || copy->operand_count != 1 ||
                copy->operands[0] != v->result) return true;
            for (uint32_t later = i + 2; later < block->instruction_count; ++later) {
                const XrLirInstructionView *use = &block->instructions[later].view;
                for (uint32_t a = 0; a < use->operand_count; ++a)
                    if (use->operands[a] == v->result) return true;
            }
        }
    }
    owners->original_count = function->value_count;
    if (!owners->original_count) {
        *admitted = true;
        return true;
    }
    owners->forward = lower_alloc(c, function->value_count, sizeof(*owners->forward));
    if (!owners->forward) return false;
    xr_lir_internal_block_live_owners(c->module, function, block, owners->forward);
    for (uint32_t v = 0; v < function->value_count; ++v) {
        if (!owners->forward[v]) continue;
        if (function->values[v].held && function->values[v].type != XR_LIR_ARRAY &&
            function->values[v].type != XR_LIR_STRING) return true;
        if (v + 1 != error &&
            lower_fail_release(f, function->values[v].type) == XR_LIR_OP_INVALID) return true;
        ++owners->count;
    }
    if (owners->count) {
        owners->values = lower_alloc(c, owners->count, sizeof(*owners->values));
        owners->types = lower_alloc(c, owners->count, sizeof(*owners->types));
        if (!owners->values || !owners->types) return false;
        for (uint32_t v = 0, n = 0; v < function->value_count; ++v) {
            if (!owners->forward[v]) continue;
            owners->values[n] = (XrLirValue){c->module, f->function.id, v + 1};
            owners->types[n++] = function->values[v].type;
        }
    }
    *admitted = true;
    return true;
}

/* Whether one-based VALUE was made by the body of a block inside the try
 * body of HANDLER, so that only the try body names it. */
static bool lower_fail_try_owner(const LowerFunction *f, uint32_t handler, uint32_t value) {
    const XrLirFunctionData *function = &f->owner->module->functions[f->function.id - 1];
    uint32_t block = function->values[value - 1].block;
    if (!f->body_blocks || !block) return false;
    for (uint32_t b = 0; b < f->source->block_count; ++b) {
        bool made = f->blocks[b].id == block ||
            (f->body_blocks[2 * b] && block >= f->body_blocks[2 * b] && block < f->body_blocks[2 * b + 1]);
        if (made) return lower_task_region_inside(f, handler, b);
    }
    return false;
}

/* Fills FAILURE, the landing of the failure point that ends block B: it
 * receives the status, then RELEASE_COUNT owners of TYPES, runs the cleanup
 * code up to the handler's frontier, releases the owners and the Task owners
 * the point passed, and enters the handler or leaves with the status. */
/* Matches the owner Cells HANDLER reads to the COUNT owners SOURCES a
 * failure edge carries: KEEP[a] becomes one plus the Cell whose state owner A
 * is, or zero. Every other owner must be one only the try body names. */
static bool lower_fail_kept(LowerFunction *f, uint32_t handler, const XrLirValue *sources, uint32_t count,
    uint32_t *keep) {
    Lower *c = f->owner;
    for (uint32_t a = 0; a < count; ++a) keep[a] = 0;
    if (!handler) return true;
    for (uint32_t cell = 0; cell < f->cell_count; ++cell) {
        if (!lower_block_state_parameter(f, handler, cell) || !xr_lir_block_owner_type(c->module, f->cell_types[cell]))
            continue;
        uint32_t a = 0;
        while (a < count && sources[a].id != f->current[cell].id) ++a;
        if (a == count || keep[a])
            return lower_unsupported(c, "panic handler reads an owner binding its failure point does not hold");
        keep[a] = cell + 1;
    }
    /* An owner the try body did not create could still be used after the
     * handler, under a name only the normal path defines. */
    for (uint32_t a = 0; a < count; ++a)
        if (!keep[a] && !lower_fail_try_owner(f, handler, sources[a].id))
            return lower_unsupported(c, "panic handler landing with an owner from outside its try body");
    return true;
}

/* Releases into FAILURE the temporary Task owners of block B that the point
 * at source instruction LIMIT holds: each was made before it in the block
 * for one use, a push or an await, and is released after that use, so only
 * one at or after the point is still held. */
static bool lower_fail_task_temporaries(LowerFunction *f, uint32_t b, uint32_t limit, XrLirBlock failure,
    XrLirSource source) {
    if (!f->task_lifetimes) return true;
    const XrXirBlock *block = &f->source->blocks[b];
    /* Earlier private awaits may have suspended while other owners
     * remained live. Retire those still awaiting a final observation. */
    uint32_t first = f->task_await_ends ? f->task_predecessors[b].temporary_start : 0;
    for (uint32_t n = first; n && n <= f->next[b]; ++n) {
        const XrXirBlock *prior = &f->source->blocks[f->order[n - 1]];
        for (uint32_t def = prior->first; def < prior->first + prior->count; ++def) {
            if (f->task_lifetimes[def] != LOWER_TASK_TEMPORARY || f->task_await_ends[def] <= f->next[b]) continue;
            XrLirValue task = f->values[f->source->parameter_count + def];
            XrLirInstruction release = {.op=XR_LIR_TASK_UNWIND_RELEASE,.type=XR_LIR_UNIT,.source=source,
                .operands=&task,.operand_count=1};
            if (!lower_build(f->owner, xr_lir_emit_effect(f->owner->module, failure, &release))) return false;
        }
    }
    uint32_t end = block->first + block->count;
    for (uint32_t def = block->first; def < limit && def < end; ++def) {
        if (f->task_lifetimes[def] != LOWER_TASK_TEMPORARY) continue;
        bool released = false;
        for (uint32_t i = def + 1; i < limit && !released; ++i) released = f->array_task_release[i] == def + 1;
        if (released) continue;
        XrLirValue task = f->values[f->source->parameter_count + def];
        if (!task.id) continue;
        XrLirInstruction release = {.op=XR_LIR_TASK_UNWIND_RELEASE,.type=XR_LIR_UNIT,.source=source,
            .operands=&task,.operand_count=1};
        if (!lower_build(f->owner, xr_lir_emit_effect(f->owner->module, failure, &release))) return false;
    }
    return true;
}

static bool lower_fail_terminator_cells(LowerFunction *, uint32_t, XrLirBlock);
static XrLirType lower_value_type(const LowerFunction *, XrLirValue);

/* A landing unwinds from FRONTIER, the cleanup code still to run. SOURCES
 * are the owners the failure edge passes, in the order of TYPES after the
 * status; the handler receives the ones that are states of Cells it reads.
 * The landing of a cleanup body's failure first escalates the status of the
 * exit that ran it, OUTER; any other landing passes LOWER_FAIL_NO_OUTER. */
static bool lower_fail_landing_from(LowerFunction *f, uint32_t b, XrLirBlock failure, const XrLirType *types,
    const XrLirValue *sources, uint32_t release_count, uint32_t frontier, uint32_t outer, bool terminator) {
    Lower *c = f->owner;
    XrLirSource source = lower_source(c);
    uint32_t handler = lower_recovery_handler(c, f->source, b);
    uint32_t target = handler ? f->source->blocks[handler].frontier : 0;
    XrLirValue delivered = {0};
    uint32_t *keep = lower_alloc(c, (size_t)release_count + 1, sizeof(*keep));
    XrLirValue *kept = lower_alloc(c, (size_t)release_count + 1, sizeof(*kept));
    uint32_t kept_count = 0;
    bool good = keep && kept && lower_fail_kept(f, handler, sources, release_count, keep) &&
        lower_build(c, xr_lir_block_parameter(c->module, failure, 0, &delivered)) &&
        lower_recovery_role(f, failure, frontier);
    if (good && outer != LOWER_FAIL_NO_OUTER) {
        XrLirValue statuses[2] = {{0}, delivered};
        XrLirInstruction exit = {.op=XR_LIR_CONST,.type=XR_LIR_U8,.bits=outer,.source=source};
        XrLirInstruction escalate = {.op=XR_LIR_FAIL_DOUBLE,.type=XR_LIR_U8,.operands=statuses,.operand_count=2,
            .source=source};
        if (outer == 1) {
            /* Only the failing callback replaces the Error. Borrow its
             * landing formal before the rest of the cleanup releases it. */
            const XrXirInstruction *term = lower_term(c, f->source, b);
            XrLirLiteral metadata = {0};
            good = term && lower_value(f, term->args[0], &statuses[0]);
            for (uint32_t a = 0; good && a < release_count; ++a)
                if (sources[a].id == statuses[0].id) {
                    good = lower_build(c, xr_lir_block_parameter(c->module, failure, a + 1, &statuses[0]));
                    break;
                }
            if (good) good = lower_build(c, xr_lir_error_literal(c->module, lower_value_type(f, statuses[0]), &metadata));
            escalate.bits = metadata.id;
        } else good = lower_build(c, xr_lir_emit_value(c->module, failure, &exit, &statuses[0]));
        good = good && lower_build(c, xr_lir_emit_value(c->module, failure, &escalate, &delivered));
    }
    good = good && lower_recovery_unwind(f, failure, frontier, target,
        (LowerCleanupTransfer){sources, release_count, 1});
    if (good && terminator) good = lower_fail_terminator_cells(f, b, failure);
    for (uint32_t a = release_count; good && a-- > 0;) {
        XrLirValue retired;
        if (keep[a]) {
            good = lower_build(c, xr_lir_block_parameter(c->module, failure, a + 1, &retired));
            continue;
        }
        /* A landing release cannot fail, so it carries no source location:
         * landings would otherwise take one per owner and point. */
        XrLirInstruction drop = {.op=lower_fail_release(f, types[a + 1]),.type=XR_LIR_UNIT,
            .operand_count=1};
        good = lower_build(c, xr_lir_block_parameter(c->module, failure, a + 1, &retired));
        if (good && c->module->functions[f->function.id - 1].values[retired.id - 1].held)
            drop.op = types[a + 1] == XR_LIR_STRING ? XR_LIR_STRING_HELD_DROP : XR_LIR_ARRAY_HELD_DROP;
        drop.operands = &retired;
        good = good && lower_build(c, xr_lir_emit_effect(c->module, failure, &drop));
    }
    /* Kept owners follow the status in the order of the Cells they hold. */
    for (uint32_t cell = 0; good && cell < f->cell_count; ++cell)
        for (uint32_t a = 0; a < release_count; ++a)
            if (keep[a] == cell + 1)
                good = lower_build(c, xr_lir_block_parameter(c->module, failure, a + 1, &kept[kept_count++]));
    /* The Task owners the point passed: those of the handler's try body, or
     * all of them when no handler is active. */
    good = good && lower_task_releases(f, b, c->instruction, failure, XR_LIR_TASK_UNWIND_RELEASE, source, 0,
        handler ? handler : LOWER_NO_BLOCK, LOWER_NO_BLOCK, NULL) &&
        lower_fail_task_temporaries(f, b, c->instruction, failure, source);
    XrLirInstruction leave = {.op=XR_LIR_FAIL_RETURN,.type=XR_LIR_UNIT,.operands=&delivered,.operand_count=1,
        .source=source};
    good = good && (handler ? lower_recovery_landing(f, b, failure, delivered, handler, kept, kept_count) :
        (lower_lexical_unwind(f, failure) && lower_build(c, xr_lir_set_terminator(c->module, failure, &leave))));
    xr_free(keep);
    xr_free(kept);
    return good;
}
/* The cleanup code the landing of the point that ends the current block of
 * B runs: all of it, except that a guarded call that fails has already run
 * the innermost cleanup, the release it registers, before it returns. */
static bool lower_fail_landing_frontier(LowerFunction *f, uint32_t b, uint32_t *frontier) {
    *frontier = f->source->blocks[b].frontier;
    const XrLirBlockData *block = &f->owner->module->functions[f->function.id - 1].blocks[f->blocks[b].id - 1];
    uint32_t point = block->instruction_count;
    while (point && (block->instructions[point - 1].view.op == XR_LIR_FAIL_BR ||
        block->instructions[point - 1].view.op == XR_LIR_FAIL_STATUS)) --point;
    if (!point || !xr_lir_guard_released_on_failure(block->instructions[point - 1].view.op)) return true;
    uint32_t parent = 0, handler = 0;
    if (xr_xir_cleanup_frontier(f->source, *frontier, &parent, &handler) != XR_XIR_OK)
        return lower_unsupported(f->owner, "invalid cleanup frontier on a failure landing");
    *frontier = parent;
    return true;
}
static bool lower_fail_landing(LowerFunction *f, uint32_t b, XrLirBlock failure, const XrLirType *types,
    const XrLirValue *sources, uint32_t release_count) {
    uint32_t frontier = 0;
    return lower_fail_landing_frontier(f, b, &frontier) &&
        lower_fail_landing_from(f, b, failure, types, sources, release_count, frontier,
            LOWER_FAIL_NO_OUTER, lower_task_recovered(f));
}

/* Records a pad in front of LANDING, the target of the failure edge of the
 * point that ends POINT, a piece of block B. */
static bool lower_fail_pad(LowerFunction *f, uint32_t b, XrLirBlock point, XrLirBlock landing,
    const XrLirType *types, const XrLirValue *sources, uint32_t count, uint32_t frontier, XrLirBlock *pad) {
    Lower *c = f->owner;
    if (f->cell_pad_count == f->cell_pad_capacity) {
        uint32_t capacity = f->cell_pad_capacity ? f->cell_pad_capacity * 2 : 4;
        LowerCellPad *grown = capacity > f->cell_pad_capacity ?
            xr_realloc(f->cell_pads, (size_t)capacity * sizeof(*grown)) : NULL;
        if (!grown) {
            lower_error(c, XR_LIR_OUT_OF_MEMORY, "failure pad allocation failed");
            return false;
        }
        f->cell_pads = grown;
        f->cell_pad_capacity = capacity;
    }
    if (!lower_build(c, xr_lir_add_block(c->module, f->function, types, count + 1, pad)) ||
        !lower_fail_shapes(f, *pad, sources, count, 1) || !lower_recovery_role(f, *pad, frontier)) return false;
    f->cell_pads[f->cell_pad_count++] = (LowerCellPad){.pad=*pad,.landing=landing,.point=point,
        .block=b,.parameters=count + 1};
    return true;
}

/* Gives each Array formal of BLOCK from FIRST on the element of the value
 * its edge passes. */
static bool lower_fail_shapes(LowerFunction *f, XrLirBlock block, const XrLirValue *sources, uint32_t count,
    uint32_t first) {
    Lower *c = f->owner;
    for (uint32_t a = 0; a < count; ++a) {
        const XrLirValueData *value = &c->module->functions[f->function.id - 1].values[sources[a].id - 1];
        bool array = xr_lir_internal_array_type(value->type);
        if (!array && !value->held) continue;
        XrLirArrayShape shape = {value->array_element};
        XrLirValue formal = {0};
        if (!lower_build(c, xr_lir_block_parameter(c->module, block, first + a, &formal)) ||
            (array && !lower_build(c, xr_lir_set_array_shape(c->module, formal, &shape))) ||
            (value->held && !lower_build(c, xr_lir_set_held(c->module, formal)))) return false;
    }
    return true;
}

/* Continue the source block with the owners that crossed the edge. */
static bool lower_forward_owners(LowerFunction *f, uint32_t b, XrLirBlock normal, LowerGuardOwners *owners) {
    Lower *c = f->owner;
    for (uint32_t a = 0; a < owners->count; ++a) {
        XrLirValue continued;
        if (!lower_build(c, xr_lir_block_parameter(c->module, normal, a, &continued))) return false;
        owners->forward[owners->values[a].id - 1] = continued.id;
    }
    if (owners->count && f->source) {
        lower_guard_forward(owners, f->values, f->source->parameter_count + f->source->instruction_count);
        lower_guard_forward(owners, f->current, f->cell_count);
        /* A point in the terminator splits after the body recorded the
         * states the block's edges pass. */
        if (f->cell_count) lower_guard_forward(owners, &f->states[(size_t)b * f->cell_count], f->cell_count);
    }
    f->blocks[b] = normal;
    return true;
}

/* Continue in a block with its own cleanup role and the same live owners. */
static bool lower_forward_branch(LowerFunction *f, uint32_t b, uint32_t frontier, LowerGuardOwners *owners) {
    Lower *c = f->owner;
    XrLirBlock entry = f->blocks[b], next = {0};
    bool good = lower_build(c, xr_lir_add_block(c->module, f->function, owners->types, owners->count, &next)) &&
        lower_fail_shapes(f, next, owners->values, owners->count, 0) && lower_recovery_role(f, next, frontier);
    XrLirInstruction branch = {.op=XR_LIR_BR,.type=XR_LIR_UNIT,.edge_count=1,
        .edges={{next, owners->values, owners->count}},.source=lower_source(c)};
    return good && lower_build(c, xr_lir_set_terminator(c->module, entry, &branch)) &&
        lower_forward_owners(f, b, next, owners);
}

/* A pending cleanup may leave through its own failure edge. Finish retiring
 * the closed Iterators in their registration region before making that call. */
static bool lower_continue_cleanup(LowerFunction *f, uint32_t b, uint32_t frontier) {
    LowerGuardOwners owners = {0};
    bool admitted = false;
    bool good = lower_fail_owners(f, f->blocks[b], 0, &owners, &admitted);
    if (good && !admitted) good = lower_unsupported(f->owner, "cleanup continuation with a held or borrowed owner");
    good = good && lower_forward_branch(f, b, frontier, &owners);
    xr_free(owners.types);
    xr_free(owners.values);
    xr_free(owners.forward);
    return good;
}

/* Ends the current block of B with a failure edge after its last operation.
 * A point in the body leaves its role to the block's terminator. A cleanup
 * call (OUTER is not LOWER_FAIL_NO_OUTER) ends an exit whose blocks already
 * have roles: both successors start at AFTER, the cleanup code still to
 * run once the call returns. */
static bool lower_encoder_landing(LowerFunction *, XrLirBlock, const XrLirType *, uint32_t);
static bool lower_fail_split_from(LowerFunction *f, uint32_t b, uint32_t error, LowerGuardOwners *owners,
    uint32_t after, uint32_t outer) {
    Lower *c = f->owner;
    XrLirSource source = lower_source(c);
    XrLirBlock entry = f->blocks[b], normal = {0}, failure = {0};
    /* The terminator of the source block ends the last normal successor. */
    if (f->source && !f->exits) {
        f->exits = lower_alloc(c, f->source->block_count, sizeof(*f->exits));
        if (!f->exits) return false;
    }
    /* The failure edge carries every owner but the error. */
    XrLirType *types = lower_alloc(c, (size_t)owners->count + 1, sizeof(*types));
    XrLirValue *released = lower_alloc(c, (size_t)owners->count + 1, sizeof(*released));
    if (!types || !released) {
        xr_free(types);
        xr_free(released);
        return false;
    }
    uint32_t release_count = 0;
    types[0] = XR_LIR_U8;
    for (uint32_t a = 0; a < owners->count; ++a)
        if (owners->values[a].id != error) {
            released[release_count] = owners->values[a];
            types[++release_count] = owners->types[a];
        }
    uint32_t frontier = f->source ? f->source->blocks[b].frontier : 0, landed = after;
    bool added = lower_build(c, xr_lir_add_block(c->module, f->function, owners->types, owners->count, &normal)) &&
        lower_build(c, xr_lir_add_block(c->module, f->function, types, release_count + 1, &failure)) &&
        lower_fail_shapes(f, normal, owners->values, owners->count, 0) &&
        lower_fail_shapes(f, failure, released, release_count, 1) &&
        (!f->source || outer != LOWER_FAIL_NO_OUTER || lower_fail_landing_frontier(f, b, &landed));
    XrLirBlock target = failure;
    /* A body point needs the later Cell inventory to complete its pad.
     * Run the remaining callbacks here before the pad retires their Cells.
     * A cleanup emitted at a source exit already has the inventory. */
    /* A terminator (including Task.timeout) is lowered after the Cell
     * inventory has already finished the body pads. Its entry has its
     * cleanup role and its failure landing can retire Cells immediately. */
    bool terminator = f->active_entry.id || outer != LOWER_FAIL_NO_OUTER;
    bool registering = f->active_entry.id && outer == LOWER_FAIL_NO_OUTER &&
        lower_term(c, f->source, b)->op == XR_XIR_CLEANUP_REGISTER;
    if (added && f->source && !terminator && lower_fail_cells(f)) {
        added = lower_fail_pad(f, b, entry, failure, types, released, release_count, landed, &target);
        uint32_t handler = lower_recovery_handler(c, f->source, b);
        uint32_t remaining = handler ? f->source->blocks[handler].frontier : 0;
        added = added && lower_recovery_unwind(f, target, landed, remaining,
            (LowerCleanupTransfer){released, release_count, 1});
        landed = remaining;
    }
    XrLirValue status = {0};
    XrLirInstruction read = {.op=XR_LIR_FAIL_STATUS,.type=XR_LIR_U8,.source=source};
    XrLirInstruction branch = {.op=XR_LIR_FAIL_BR,.type=XR_LIR_UNIT,.operands=&status,.operand_count=1,
        .edge_count=2,.edges={{normal, owners->values, owners->count}, {target, released, release_count}},
        .source=source};
    bool emitted = added && lower_build(c, xr_lir_emit_value(c->module, entry, &read, &status)) &&
        lower_build(c, xr_lir_set_terminator(c->module, entry, &branch)) &&
        (!f->source || (!terminator || registering ? lower_recovery_role(f, entry, frontier) :
            lower_recovery_role(f, normal, after))) &&
        (f->source ? lower_fail_landing_from(f, b, failure, types, released, release_count, landed, outer, terminator) :
            lower_encoder_landing(f, failure, types, release_count));
    xr_free(released);
    xr_free(types);
    return emitted && lower_forward_owners(f, b, normal, owners);
}
static bool lower_fail_split(LowerFunction *f, uint32_t b, uint32_t error, LowerGuardOwners *owners) {
    return lower_fail_split_from(f, b, error, owners, f->source->blocks[b].frontier, LOWER_FAIL_NO_OUTER);
}

/* An await with a business error dispatches on the status delivered on
 * its second edge. Otherwise that edge delivers the status directly. */
static bool lower_fail_invoke_dispatch(LowerFunction *, uint32_t, XrLirInstruction *);
static bool lower_fail_await(LowerFunction *f, uint32_t b, XrLirInstruction *await, XrLirEdge *edge, bool *landed) {
    Lower *c = f->owner;
    *landed = false;
    if (!lower_task_recovered(f) || !lower_fail_point_blocks(f) || !lower_fail_admitted_padded(f, b, true)) return true;
    if (await->edge_count == 2) return lower_fail_invoke_dispatch(f, b, await);
    LowerGuardOwners owners = {0};
    bool admitted = false;
    bool good = lower_fail_owners(f, f->blocks[b], 0, &owners, &admitted);
    xr_free(owners.forward);
    if (!good || !admitted) {
        xr_free(owners.types);
        xr_free(owners.values);
        return good && lower_unsupported(c, "await with a borrowed or held owner in a recovered function");
    }
    /* A failed join has drained and dropped its group, so its landing runs
     * the cleanup code outside the group's own. */
    uint32_t frontier = f->source->blocks[b].frontier;
    const XrXirInstruction *term = &f->source->instructions[f->source->blocks[b].first + f->source->blocks[b].count - 1];
    if (term->op == XR_XIR_SCOPE_JOIN) {
        uint32_t parent = 0, handler = 0;
        if (xr_xir_cleanup_frontier(f->source, frontier, &parent, &handler) != XR_XIR_OK)
            return lower_unsupported(c, "task scope join without its cleanup frontier");
        frontier = parent;
    }
    /* The failure edge carries every owner the ordinary edges carry. */
    XrLirType *types = lower_alloc(c, (size_t)owners.count + 1, sizeof(*types));
    XrLirBlock failure = {0};
    good = types != NULL;
    if (good) {
        types[0] = XR_LIR_U8;
        for (uint32_t a = 0; a < owners.count; ++a) types[a + 1] = owners.types[a];
    }
    good = good && lower_build(c, xr_lir_add_block(c->module, f->function, types, owners.count + 1, &failure)) &&
        lower_fail_shapes(f, failure, owners.values, owners.count, 1) &&
        lower_fail_landing_from(f, b, failure, types, owners.values, owners.count, frontier, LOWER_FAIL_NO_OUTER, true);
    xr_free(types);
    xr_free(owners.types);
    if (!good) {
        xr_free(owners.values);
        return false;
    }
    *edge = (XrLirEdge){failure, owners.values, owners.count};
    *landed = true;
    return true;
}

/* Decide both where the assertion unwinds and whether it has a failure
 * edge. Its cleanup calls must run exactly once, after recording the panic. */
static bool lower_assert_lands(LowerFunction *f, uint32_t b) {
    return lower_fail_point_blocks(f) && lower_fail_admitted_padded(f, b, true);
}
/* A try assertion in a status-returning function records its panic and
 * takes a failure edge to the landing any failure point there
 * takes. ERROR is the asserted error; the panic records a copy of it, so an
 * error that owns a value rides the edge and the landing retires it. */
static bool lower_fail_assert(LowerFunction *f, uint32_t b, XrLirValue error, XrLirEdge *edge, bool *landed) {
    Lower *c = f->owner;
    *landed = false;
    if (!lower_assert_lands(f, b)) return true;
    XrLirType error_type = lower_value_type(f, error);
    bool owned = xr_lir_block_owner_type(c->module, error_type);
    if (owned && lower_fail_release(f, error_type) == XR_LIR_OP_INVALID)
        return lower_unsupported(c, "try assertion of an error that owns a value inside a panic handler");
    LowerGuardOwners owners = {0};
    bool admitted = false;
    bool good = lower_fail_owners(f, f->blocks[b], 0, &owners, &admitted);
    xr_free(owners.forward);
    if (!good || !admitted) {
        xr_free(owners.types);
        xr_free(owners.values);
        return good && lower_unsupported(c, "try assertion with a borrowed or held owner inside a panic handler");
    }
    /* The error may already be among the owners live at the assertion. */
    for (uint32_t a = 0; owned && a < owners.count; ++a) owned = owners.values[a].id != error.id;
    if (owned) {
        XrLirValue *grown = xr_realloc(owners.values, ((size_t)owners.count + 1) * sizeof(*grown));
        if (!grown) {
            xr_free(owners.types);
            xr_free(owners.values);
            lower_error(c, XR_LIR_OUT_OF_MEMORY, "try assertion landing allocation failed");
            return false;
        }
        owners.values = grown;
        owners.values[owners.count] = error;
    }
    uint32_t carried = owners.count + owned;
    XrLirType *types = lower_alloc(c, (size_t)carried + 1, sizeof(*types));
    XrLirBlock failure = {0};
    good = types != NULL;
    if (good) {
        types[0] = XR_LIR_U8;
        for (uint32_t a = 0; a < owners.count; ++a) types[a + 1] = owners.types[a];
        if (owned) types[carried] = error_type;
    }
    good = good && lower_build(c, xr_lir_add_block(c->module, f->function, types, carried + 1, &failure)) &&
        lower_fail_shapes(f, failure, owners.values, carried, 1) &&
        lower_fail_landing(f, b, failure, types, owners.values, carried);
    xr_free(types);
    xr_free(owners.types);
    if (!good) {
        xr_free(owners.values);
        return false;
    }
    *edge = (XrLirEdge){failure, owners.values, carried};
    *landed = true;
    return true;
}

/* An integer division can panic unless its divisor is proved nonzero, by the
 * same proof that admits divisions as cleanup leaves. */
static bool lower_fail_division(LowerFunction *f, uint32_t b, const XrXirInstruction *op) {
    const XrLirFunctionData *function = &f->owner->module->functions[f->function.id - 1];
    const XrLirBlockData *block = &function->blocks[f->blocks[b].id - 1];
    if (block->terminated || !block->instruction_count) return false;
    const XrLirInstructionView *last = &block->instructions[block->instruction_count - 1].view;
    if ((last->op != XR_LIR_DIV && last->op != XR_LIR_REM) || last->type != XR_LIR_I64) return false;
    return !lower_cleanup_nonzero(f->owner, f->source, b, op->args[1]);
}

/* A direct call to a definition fails when its callee may; that fact is
 * known only once the module is finished, so every eligible call gets the
 * edge and a backend reads a status of zero after a callee that cannot fail.
 * A callee with a business error leaves through INVOKE, a cleanup body
 * escalates through FAIL_DOUBLE, and a managed result would cross the
 * failure edge as an owner the callee never filled, so those calls keep
 * their implicit failure. */
/* A synchronous function only calls synchronous functions. A recovered
 * step can take failure edges even when a loan spans several blocks. */
static bool lower_fail_suspends(const Lower *c, uint32_t function) {
    XrXirEffect suspend = XR_XIR_EFFECT_UNKNOWN;
    return xr_xir_compile_specialization_suspend(c->request->closed, function, &suspend) != XR_XIR_OK ||
        suspend != XR_XIR_EFFECT_NONE;
}
static bool lower_fail_call_blocks(LowerFunction *f) {
    if (!f->fail_calls) {
        bool suspends = lower_fail_suspends(f->owner, (uint32_t)(f->source - f->owner->source->functions));
        bool implicit = false;
        for (uint32_t b = 0; b < f->source->block_count && !implicit && !f->owner->recovery; ++b)
            implicit = f->source->blocks[b].frontier != 0;
        /* A recovered step lands its own failure points, awaits and calls,
         * including calls of another step through a typed error edge. */
        f->fail_calls = implicit ? 2 : !suspends ? 1 : lower_task_recovered(f) ? 3 : 2;
    }
    return f->fail_calls == 1;
}
static bool lower_fail_point_blocks(LowerFunction *f) {
    return lower_fail_call_blocks(f) || f->fail_calls == 3;
}
/* A function value called where a panic handler can be active leaves its
 * failure in the status through its value's status entry. A value with a
 * business error leaves through INVOKE_INDIRECT. An owned result is
 * published through its landing on success alone. */
static bool lower_fail_indirect(LowerFunction *f, uint32_t b, const XrLirInstruction *call) {
    const XrLirModule *m = f->owner->module;
    if (call->op != XR_LIR_CALL_INDIRECT || !call->operand_count || !lower_task_recovered(f) ||
        !lower_fail_point_blocks(f)) return false;
    const XrLirFunctionData *function = &m->functions[f->function.id - 1];
    XrLirCallableType signature;
    if (xr_lir_callable_type_view(m, function->values[call->operands[0].id - 1].type, &signature) != XR_LIR_OK ||
        signature.throws || (signature.flags & XR_LIR_CALLABLE_NO_FAIL)) return false;
    const XrLirBlockData *block = &function->blocks[f->blocks[b].id - 1];
    return !block->terminated && block->instruction_count &&
        block->instructions[block->instruction_count - 1].view.op == XR_LIR_CALL_INDIRECT;
}
static bool lower_fail_call(LowerFunction *f, uint32_t b, const XrLirInstruction *call, uint32_t target) {
    const XrLirModule *m = f->owner->module;
    if (lower_fail_indirect(f, b, call)) return true;
    if (!lower_fail_point_blocks(f)) return false;
    if (call->op != XR_LIR_CALL || !call->callee.id || call->callee.id > m->function_count) return false;
    const XrLirFunctionData *callee = &m->functions[call->callee.id - 1];
    if (callee->kind == XR_LIR_FUNCTION_EXTERNAL && xr_lir_external_query_status(callee->extern_kind))
        return lower_task_recovered(f);
    /* The resolved target also covers method references and INVOKE
     * specialized to CALL. Fast twins never publish a failure status. */
    const Lower *c = f->owner;
    if (target >= c->source->function_count) return false;
    if (c->recovery &&
        (!c->recovered[target] || (c->fast_twins && c->fast_twins[target].id == call->callee.id))) return false;
    /* Where a panic handler can be active a managed result continues on the
     * normal edge only; elsewhere such a call keeps its implicit failure. */
    if (callee->kind != XR_LIR_FUNCTION_DEFINITION || callee->error || callee->cleanup_owner || callee->generator ||
        (xr_lir_block_owner_type(m, call->type) && !lower_task_recovered(f))) return false;
    const XrLirFunctionData *function = &m->functions[f->function.id - 1];
    const XrLirBlockData *block = &function->blocks[f->blocks[b].id - 1];
    return !block->terminated && block->instruction_count &&
        block->instructions[block->instruction_count - 1].view.op == XR_LIR_CALL;
}

/* Gives the failure point that ends the current block a failure edge when
 * the block admits one; otherwise the point keeps its implicit failure. */
/* A synthesized encoder has no source cleanup chain. Its live owners
 * cross the edge, while its accumulator Cells keep their defining homes. */
static bool lower_encoder_landing(LowerFunction *f, XrLirBlock failure, const XrLirType *types, uint32_t count) {
    Lower *c = f->owner;
    XrLirValue status = {0};
    if (!lower_build(c, xr_lir_block_parameter(c->module, failure, 0, &status))) return false;
    for (uint32_t i = count; i; --i) {
        XrLirValue retired = {0};
        XrLirInstruction drop = {.op=lower_fail_release(f, types[i]), .type=XR_LIR_UNIT,
            .operands=&retired, .operand_count=1};
        if (!lower_build(c, xr_lir_block_parameter(c->module, failure, i, &retired)) ||
            !lower_build(c, xr_lir_emit_effect(c->module, failure, &drop))) return false;
    }
    for (LowerJsonScope *s = f->json_scope; s; s = s->parent) {
        if (!s->cell.id) continue;
        XrLirInstruction drop = {.op=s->drop, .type=XR_LIR_UNIT, .operands=&s->cell, .operand_count=1};
        if (!lower_build(c, xr_lir_emit_effect(c->module, failure, &drop))) return false;
    }
    XrLirInstruction leave = {.op=XR_LIR_FAIL_RETURN, .type=XR_LIR_UNIT, .operands=&status, .operand_count=1};
    return lower_build(c, xr_lir_set_terminator(c->module, failure, &leave));
}

/* Ends block B with a failure edge after its last operation. UNDEFINED, when
 * not zero, is that operation's result: it continues on the normal edge only. */
static bool lower_fail_edge_forward(LowerFunction *f, uint32_t b, uint32_t undefined,
    XrLirValue *operands, uint32_t count) {
    if (!lower_fail_admitted_padded(f, b, true)) return true;
    LowerGuardOwners owners = {0};
    bool admitted = false;
    bool good = lower_fail_owners(f, f->blocks[b], undefined, &owners, &admitted);
    if (good && admitted) {
        good = lower_fail_split(f, b, undefined, &owners);
        /* One source operation can expand to multiple failure points. Its
         * saved operands must follow owners onto the normal edge too. */
        if (good) lower_guard_forward(&owners, operands, count);
    }
    xr_free(owners.types);
    xr_free(owners.values);
    xr_free(owners.forward);
    return good;
}

static bool lower_fail_edge(LowerFunction *f, uint32_t b, uint32_t undefined) {
    return lower_fail_edge_forward(f, b, undefined, NULL, 0);
}

/* A cleanup body that lands its failures returns them to the exit that ran
 * it, which escalates its own status through FAIL_DOUBLE: a normal exit
 * (OUTER 0) or a business error's propagation (OUTER 1) becomes the body's
 * failure. The landing runs the cleanup code from AFTER, the registration
 * above the body, up to the handler. A handler whose try body the exit has
 * already left would not take the failure, so such a call, like one whose
 * owners cannot cross an edge, keeps no edge and the verifier refuses it. */
static bool lower_fail_cleanup(LowerFunction *f, uint32_t b, uint32_t after, uint32_t outer) {
    if (!lower_task_recovered(f) || !lower_fail_point_blocks(f) || !lower_fail_admitted_padded(f, b, true)) return true;
    uint32_t handler = lower_recovery_handler(f->owner, f->source, b);
    uint32_t target = handler ? f->source->blocks[handler].frontier : 0;
    for (uint32_t frontier = after, step = 0; frontier != target; ++step) {
        uint32_t parent = 0, registered = 0;
        if (!frontier || step > f->source->instruction_count ||
            xr_xir_cleanup_frontier(f->source, frontier, &parent, &registered) != XR_XIR_OK) return true;
        frontier = parent;
    }
    LowerGuardOwners owners = {0};
    bool admitted = false;
    bool good = lower_fail_owners(f, f->blocks[b], 0, &owners, &admitted);
    if (good && admitted) good = lower_fail_split_from(f, b, 0, &owners, after, outer);
    xr_free(owners.types);
    xr_free(owners.values);
    xr_free(owners.forward);
    return good;
}

/* A runtime operation that reports its failure as the context's status ends
 * its block with a failure edge where calls take one. */
static bool lower_fail_runtime_forward(LowerFunction *f, uint32_t b, XrLirValue *values, uint32_t count) {
    const XrLirFunctionData *function = &f->owner->module->functions[f->function.id - 1];
    const XrLirBlockData *block = &function->blocks[f->blocks[b].id - 1];
    if (block->terminated || !block->instruction_count) return true;
    const XrLirInstructionView *last = &block->instructions[block->instruction_count - 1].view;
    if (!xr_lir_internal_status_instruction(f->owner->module, function, last) || !lower_fail_point_blocks(f)) return true;
    /* Collection and String operations land where a handler can take a panic.
     * Elsewhere the hold pass can still keep an exclusive view. */
    if (!lower_task_recovered(f) && (xr_lir_display_point(f->owner->module, last) ||
        xr_lir_internal_array_cell_status(function, last) ||
        xr_lir_internal_identity_status(f->owner->module, function, last) ||
        xr_lir_internal_array_status(f->owner->module, last) ||
        xr_lir_internal_string_status(f->owner->module, function, last) ||
        xr_lir_internal_map_status(f->owner->module, function, last) || xr_lir_internal_set_status(function, last)))
        return true;
    /* So do a blocking channel operation, an assertion and an Iterator pull. */
    if ((xr_lir_channel_blocking_status(last->op) || last->op == XR_LIR_ASSERT_CONDITION ||
            last->op == XR_LIR_CHANNEL_SEND_TIMEOUT || last->op == XR_LIR_CHANNEL_RECV_TIMEOUT ||
            last->op == XR_LIR_CHANNEL_PRODUCE ||
            last->op == XR_LIR_CHANNEL_NEW || last->op == XR_LIR_CHANNEL_TRY_SEND || last->op == XR_LIR_CHANNEL_TRY_RECV ||
            last->op == XR_LIR_ITERATOR_HAS_NEXT || last->op == XR_LIR_ITERATOR_NEXT ||
            last->op == XR_LIR_ITERATOR_NTH || last->op == XR_LIR_CHANNEL_SELECT ||
            last->op == XR_LIR_HOST_DIRECTORY_CLEANUP_CLOSE) && !lower_task_recovered(f))
        return true;
    /* A scoped channel operation transfers its failure to the join. */
    uint32_t frontier = f->source->blocks[b].frontier;
    if (xr_lir_scope_channel_point(last) && frontier && frontier < f->source->instruction_count &&
        f->source->instructions[frontier].op == XR_XIR_SCOPE_BEGIN) return true;
    return lower_fail_edge_forward(f, b, last->result, values, count);
}

static bool lower_fail_runtime(LowerFunction *f, uint32_t b) {
    return lower_fail_runtime_forward(f, b, NULL, 0);
}

/* Puts a status read between a call or await and the handler its error edge enters
 * when the function admits failure edges: the edge enters a new block with
 * the handler's parameters, which continues into the handler on a business
 * error and otherwise releases the owners and leaves. Without it any other
 * failure of the callee stays implicit. */
static bool lower_fail_invoke_dispatch(LowerFunction *f, uint32_t b, XrLirInstruction *call) {
    Lower *c = f->owner;
    const XrLirFunctionData *function = &c->module->functions[f->function.id - 1];
    /* The startup entry publishes or reports its module's error directly. */
    bool await = call->op == XR_LIR_TASK_AWAIT || call->op == XR_LIR_SCOPE_JOIN;
    bool recovered = lower_task_recovered(f);
    if (!await) {
        if (f->function.id == c->module->startup_entry) return true;
        if (recovered) {
            if (!lower_fail_point_blocks(f) || !lower_fail_admitted_padded(f, b, true)) return true;
        } else if (function->initializer_module || !lower_fail_call_blocks(f) || !lower_fail_admitted(f, b)) return true;
    }
    /* With cleanup code or a panic handler active, any other failure runs
     * the cleanup code and enters the handler as a failure point does. */
    uint32_t frontier = f->source->blocks[b].frontier;
    bool landed = recovered || (c->recovery && (frontier || lower_recovery_handler(c, f->source, b)));
    /* On a failed join the group has already drained and been dropped. */
    if (call->op == XR_LIR_SCOPE_JOIN) {
        uint32_t parent = 0, handler = 0;
        if (xr_xir_cleanup_frontier(f->source, frontier, &parent, &handler) != XR_XIR_OK)
            return lower_unsupported(c, "task scope join without its cleanup frontier");
        frontier = parent;
    }
    /* Only a recovered landing may have live Task owners. Its pad drops
     * them after a failed step, just as it does after a failed await. */
    XR_DCHECK(recovered || !f->local_tasks, "a Task owner requires a recovered landing");
    XrLirBlock handler = call->edges[1].target;
    const XrLirBlockData *target = &function->blocks[handler.id - 1];
    uint32_t count = target->parameter_count;
    if (!count) return true;
    /* Every owner but the error must be one a single release retires. */
    for (uint32_t p = 1; p < count; ++p) {
        if (function->values[target->parameters[p] - 1].held) return true;
        XrLirType type = function->values[target->parameters[p] - 1].type;
        if (xr_lir_block_owner_type(c->module, type) &&
            lower_fail_release(f, type) == XR_LIR_OP_INVALID) return true;
    }
    /* Adding blocks and values may move the function's arrays, so the
     * handler's formals are copied first. */
    XrLirType *types = lower_alloc(c, count, sizeof(*types));
    XrLirType *elements = lower_alloc(c, count, sizeof(*elements));
    XrLirValue *forwarded = lower_alloc(c, count, sizeof(*forwarded));
    bool good = types && elements && forwarded;
    for (uint32_t p = 0; good && p < count; ++p) {
        const XrLirValueData *formal = &function->values[target->parameters[p] - 1];
        types[p] = formal->type;
        elements[p] = formal->array_element;
    }
    XrLirBlock dispatch = {0};
    good = good && lower_build(c, xr_lir_add_block(c->module, f->function, types, count, &dispatch));
    for (uint32_t p = 0; good && p < count; ++p)
        good = lower_build(c, xr_lir_block_parameter(c->module, dispatch, p, &forwarded[p]));
    /* The dispatch block's array formals keep the handler's shapes. */
    for (uint32_t p = 0; good && p < count; ++p)
        if (xr_lir_internal_array_type(types[p])) {
            XrLirArrayShape shape = {elements[p]};
            good = lower_build(c, xr_lir_set_array_shape(c->module, forwarded[p], &shape));
        }
    LowerGuardOwners owners = {0};
    bool admitted = false;
    if (good) good = lower_fail_owners(f, dispatch, forwarded[0].id, &owners, &admitted);
    xr_free(owners.forward);
    owners.forward = NULL;
    XR_DCHECK(!good || admitted, "the handler's owners were checked above");
    if (good) {
        XrLirSource source = call->source;
        XrLirType *released_types = lower_alloc(c, (size_t)owners.count + 1, sizeof(*released_types));
        XrLirValue *released = lower_alloc(c, (size_t)owners.count + 1, sizeof(*released));
        good = released_types && released;
        uint32_t release_count = 0;
        if (good) {
            released_types[0] = XR_LIR_U8;
            for (uint32_t a = 0; a < owners.count; ++a)
                if (owners.values[a].id != forwarded[0].id) {
                    released[release_count] = owners.values[a];
                    released_types[++release_count] = owners.types[a];
                }
        }
        XrLirBlock landing = {0};
        XrLirValue status = {0}, delivered = {0};
        XrLirInstruction read = {.op=XR_LIR_FAIL_STATUS,.type=XR_LIR_U8,.source=source};
        XrLirInstruction branch = {.op=XR_LIR_FAIL_BR,.type=XR_LIR_UNIT,.operands=&status,.operand_count=1,
            .edge_count=2,.edges={{handler, forwarded, count}, {landing, released, release_count}},.source=source};
        good = good && lower_build(c, xr_lir_add_block(c->module, f->function, released_types, release_count + 1, &landing)) &&
            lower_fail_shapes(f, landing, released, release_count, 1) &&
            lower_build(c, xr_lir_emit_value(c->module, dispatch, &read, &status)) &&
            lower_build(c, xr_lir_block_parameter(c->module, landing, 0, &delivered));
        branch.edges[1].target = landing;
        good = good && lower_build(c, xr_lir_set_terminator(c->module, dispatch, &branch));
        if (landed) {
            /* The landing judges each owner by the value the call's error
             * edge passes for the dispatch formal that receives it; the
             * first formal is the delivered error, which the edge does not
             * pass. */
            XrLirValue *sources = lower_alloc(c, (size_t)release_count + 1, sizeof(*sources));
            good = good && sources;
            for (uint32_t a = 0; good && a < release_count; ++a) {
                sources[a] = released[a];
                for (uint32_t p = 1; p < count && p <= call->edges[1].argument_count; ++p)
                    if (forwarded[p].id == released[a].id) sources[a] = call->edges[1].arguments[p - 1];
            }
            good = good && lower_recovery_role(f, dispatch, f->source->blocks[b].frontier) &&
                (recovered ? lower_fail_landing_from(f, b, landing,
                    released_types, sources, release_count, frontier, LOWER_FAIL_NO_OUTER, true) :
                    lower_fail_landing(f, b, landing, released_types, sources, release_count));
            xr_free(sources);
            if (good) call->edges[1].target = dispatch;
            release_count = 0;
        }
        for (uint32_t a = release_count; good && !landed && a-- > 0;) {
            XrLirValue retired;
            good = lower_build(c, xr_lir_block_parameter(c->module, landing, a + 1, &retired));
            XrLirInstruction drop = {.op=lower_fail_release(f, released_types[a + 1]),
                .type=XR_LIR_UNIT,.operands=&retired,.operand_count=1};
            good = good && lower_build(c, xr_lir_emit_effect(c->module, landing, &drop));
        }
        XrLirInstruction leave = {.op=XR_LIR_FAIL_RETURN,.type=XR_LIR_UNIT,.operands=&delivered,.operand_count=1,
            .source=source};
        good = good && (landed || (lower_lexical_unwind(f, landing) &&
            lower_build(c, xr_lir_set_terminator(c->module, landing, &leave))));
        if (good) call->edges[1].target = dispatch;
        xr_free(released_types);
        xr_free(released);
    }
    xr_free(owners.types);
    xr_free(owners.values);
    xr_free(types);
    xr_free(elements);
    xr_free(forwarded);
    return good;
}
