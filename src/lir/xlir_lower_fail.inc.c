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
 * Where a cleanup is registered, the failure successor enters its copy for a
 * cancelled wait instead of leaving, and keeps the owners that copy reads.
 *
 * A held scalar Array or String crosses both edges as a view. The normal successor
 * continues the owner and the failure landing discards it exactly once.
 */

/* The release a failure landing applies to an owner of TYPE, or INVALID when
 * the owner cannot cross a failure edge. An Array crosses one only where a
 * panic handler can take the failure; elsewhere its function keeps the
 * implicit failure and its held views. */
static XrLirOp lower_fail_release(const LowerFunction *f, XrLirType type) {
    if (type == XR_LIR_ARRAY) return (!f->source || lower_can_cancel(f)) ? XR_LIR_ARRAY_DROP : XR_LIR_OP_INVALID;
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
    const XrLirFunctionData *function = &f->owner->module->functions[f->function.id - 1];
    /* Physical bindings stay in their defining homes. A pad retires only
     * the bindings already constructed at this point, except those still
     * needed by the handler. A plain edge cannot perform that transfer. */
    if (f->managed_cells && !(padded && lower_can_cancel(f))) return false;
    /* In a recovered function so is a Task binding, whose owner is the
     * constructor's own value, and a binding whose value a landing can
     * release, or that owns nothing. */
    for (uint32_t cell = 0; cell < f->cell_count; ++cell) {
        XrLirType type = f->cell_types[cell];
        if (lir_pod_scalar(type) < XR_POD_SCALAR_COUNT || type == XR_LIR_STRING) continue;
        if (!lower_can_cancel(f) || !(xr_lir_task_handle(type) || !xr_lir_block_owner_type(f->owner->module, type) ||
            lower_fail_release(f, type) != XR_LIR_OP_INVALID)) return false;
    }
    /* A physical Cell is dropped by the pad of each edge. A captured
     * identity retires when the landing leaves its lexical extent. */
    for (uint32_t block = 0; block < function->block_count; ++block)
        for (uint32_t i = 0; i < function->blocks[block].instruction_count; ++i) {
            const XrLirInstructionView *v = &function->blocks[block].instructions[i].view;
            if (v->op == XR_LIR_CELL_NEW && v->type != XR_LIR_I64_CELL && !(padded && lower_can_cancel(f) &&
                (lower_physical_cell(f->owner->module, function, v->result - 1) ||
                    xr_lir_cell_value_type(f->owner->module, v->type, NULL)))) return false;
        }
    /* Automatic deadlines guard backedges and ordinary returns. A failed
     * action leaves through the status landing with its failure intact. */
    return b < f->source->block_count && !function->strict_utf8 && !function->test_error_boundary;
}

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

static bool lower_fail_terminator_cells(LowerFunction *, uint32_t, XrLirBlock, uint32_t);
static bool lower_edge_owners(LowerFunction *, XrLirBlock, XrLirInstruction *);

/* A wait may keep its implicit failure only where no cleanup runs after it. */
static bool lower_fail_plain(LowerFunction *f, uint32_t b) {
    return !lower_unwind_exit(f, b) || lower_unsupported(f->owner, "cleanup after a cancelled wait with a borrowed owner");
}

/* OWNERS are the values the failure edge passes, in the order of TYPES
 * after the status. */
static bool lower_fail_landing(LowerFunction *f, uint32_t b, XrLirBlock failure, const XrLirType *types,
    const XrLirValue *owners, uint32_t release_count, bool terminator) {
    Lower *c = f->owner;
    XrLirSource source = lower_source(c);
    XrLirValue delivered = {0};
    uint32_t tree = 0;
    XrLirInstruction leave = {.op=XR_LIR_FAIL_RETURN,.type=XR_LIR_UNIT,.operands=&delivered,.operand_count=1,
        .source=source};
    uint8_t *kept = lower_alloc(c, (size_t)release_count + 1, 1);
    bool good = kept && lower_build(c, xr_lir_block_parameter(c->module, failure, 0, &delivered)) &&
        lower_unwind_landing(f, b, terminator, &tree);
    if (good && tree)
        good = lower_unwind_enter(f, tree - 1, failure, owners, release_count, delivered, &leave, kept) &&
            lower_edge_owners(f, failure, &leave);
    if (good && terminator) good = lower_fail_terminator_cells(f, b, failure, tree);
    for (uint32_t a = release_count; good && a-- > 0;) {
        if (kept[a]) continue;
        XrLirValue retired;
        /* A landing release cannot fail, so it carries no source location:
         * landings would otherwise take one per owner and point. */
        XrLirInstruction drop = {.op=lower_fail_release(f, types[a + 1]),.type=XR_LIR_UNIT,
            .operand_count=1};
        good = lower_build(c, xr_lir_block_parameter(c->module, failure, a + 1, &retired));
        if (good && c->module->functions[f->function.id - 1].values[retired.id - 1].held)
            drop.op = XR_LIR_HELD_DROP;
        drop.operands = &retired;
        good = good && lower_build(c, xr_lir_emit_effect(c->module, failure, &drop));
    }
    uint32_t held = tree && f->task_predecessors ? f->task_predecessors[tree - 1].incoming : 0;
    good = good && lower_task_releases(f, b, c->instruction, failure, XR_LIR_TASK_UNWIND_RELEASE, source, 0, held) &&
        lower_fail_task_temporaries(f, b, c->instruction, failure, source) &&
        lower_lexical_unwind_to(f, failure, f->lexical.current,
            tree && f->lexical.count ? f->lexical.incoming[tree - 1] : 0) &&
        lower_build(c, xr_lir_set_terminator(c->module, failure, &leave));
    if (leave.edge_count) xr_free((void *)leave.edges[0].arguments);
    xr_free(kept);
    return good;
}
/* Records a pad in front of LANDING, the target of the failure edge of the
 * point that ends POINT, a piece of block B. */
static bool lower_fail_pad(LowerFunction *f, uint32_t b, XrLirBlock point, XrLirBlock landing,
    const XrLirType *types, const XrLirValue *sources, uint32_t count, XrLirBlock *pad) {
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
        !lower_fail_shapes(f, *pad, sources, count, 1)) return false;
    f->cell_pads[f->cell_pad_count++] = (LowerCellPad){.pad=*pad,.landing=landing,.point=point,
        .block=b,.parameters=count + 1,.tree=lower_unwind_target(f, b)};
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

/* Ends the current block of B with a failure edge after its last operation. */
static bool lower_encoder_landing(LowerFunction *, XrLirBlock, const XrLirType *, uint32_t);
static bool lower_fail_split(LowerFunction *f, uint32_t b, uint32_t error, LowerGuardOwners *owners) {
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
    bool added = lower_build(c, xr_lir_add_block(c->module, f->function, owners->types, owners->count, &normal)) &&
        lower_build(c, xr_lir_add_block(c->module, f->function, types, release_count + 1, &failure)) &&
        lower_fail_shapes(f, normal, owners->values, owners->count, 0) &&
        lower_fail_shapes(f, failure, released, release_count, 1);
    XrLirBlock target = failure;
    /* A body point needs the later Cell inventory to complete its pad. A
     * terminator (including Task.timeout) is lowered after that inventory
     * has finished the body pads, so its landing retires Cells itself. */
    bool terminator = f->active_entry.id;
    if (added && f->source && !terminator && lower_fail_cells(f))
        added = lower_fail_pad(f, b, entry, failure, types, released, release_count, &target);
    XrLirValue status = {0};
    XrLirInstruction read = {.op=XR_LIR_FAIL_STATUS,.type=XR_LIR_U8,.source=source};
    XrLirInstruction branch = {.op=XR_LIR_FAIL_BR,.type=XR_LIR_UNIT,.operands=&status,.operand_count=1,
        .edge_count=2,.edges={{normal, owners->values, owners->count}, {target, released, release_count}},
        .source=source};
    bool emitted = added && lower_build(c, xr_lir_emit_value(c->module, entry, &read, &status)) &&
        lower_build(c, xr_lir_set_terminator(c->module, entry, &branch)) &&
        (f->source ? lower_fail_landing(f, b, failure, types, released, release_count, terminator) :
            lower_encoder_landing(f, failure, types, release_count));
    xr_free(released);
    xr_free(types);
    return emitted && lower_forward_owners(f, b, normal, owners);
}

/* An await with a business error dispatches on the status delivered on
 * its second edge. Otherwise that edge delivers the status directly. */
static bool lower_fail_invoke_dispatch(LowerFunction *, uint32_t, XrLirInstruction *);
static bool lower_fail_await(LowerFunction *f, uint32_t b, XrLirInstruction *await, XrLirEdge *edge, bool *landed) {
    Lower *c = f->owner;
    *landed = false;
    if (!lower_can_cancel(f)) return true;
    if (!lower_fail_admitted_padded(f, b, true)) return lower_fail_plain(f, b);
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
        lower_fail_landing(f, b, failure, types, owners.values, owners.count, true);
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

static bool lower_may_cancel(const Lower *c, uint32_t function) {
    XrXirFunctionEffects control = {0};
    return xr_xir_compile_specialization_control(c->request->closed, function, &control) != XR_XIR_OK ||
        control.suspend != XR_XIR_EFFECT_NONE;
}

static bool lower_fail_indirect(LowerFunction *f, uint32_t b, const XrLirInstruction *call) {
    const XrLirModule *m = f->owner->module;
    if (call->op != XR_LIR_CALL_INDIRECT || !call->operand_count || !lower_can_cancel(f)) return false;
    const XrLirFunctionData *function = &m->functions[f->function.id - 1];
    XrLirCallableType signature;
    if (xr_lir_callable_type_view(m, function->values[call->operands[0].id - 1].type, &signature) != XR_LIR_OK ||
        signature.throws || (signature.flags & XR_LIR_CALLABLE_NO_SUSPEND)) return false;
    const XrLirBlockData *block = &function->blocks[f->blocks[b].id - 1];
    return !block->terminated && block->instruction_count &&
        block->instructions[block->instruction_count - 1].view.op == XR_LIR_CALL_INDIRECT;
}
static bool lower_fail_call(LowerFunction *f, uint32_t b, const XrLirInstruction *call, uint32_t target) {
    const XrLirModule *m = f->owner->module;
    if (lower_fail_indirect(f, b, call)) return true;
    if (!lower_can_cancel(f)) return false;
    if (call->op != XR_LIR_CALL || !call->callee.id || call->callee.id > m->function_count) return false;
    const XrLirFunctionData *callee = &m->functions[call->callee.id - 1];
    const Lower *c = f->owner;
    if (target >= c->source->function_count || !lower_may_cancel(c, target) ||
        callee->kind != XR_LIR_FUNCTION_DEFINITION ||
        callee->error || callee->generator)
        return false;
    const XrLirFunctionData *function = &m->functions[f->function.id - 1];
    const XrLirBlockData *block = &function->blocks[f->blocks[b].id - 1];
    return !block->terminated && block->instruction_count &&
        block->instructions[block->instruction_count - 1].view.op == XR_LIR_CALL;
}

/* Gives the failure point that ends the current block a failure edge when
 * the block admits one; otherwise the point keeps its implicit failure. */
/* A synthesized encoder has no source body. Its live owners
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
    XrLirInstruction leave = {.op=XR_LIR_FAIL_RETURN, .type=XR_LIR_UNIT, .operands=&status, .operand_count=1};
    return lower_build(c, xr_lir_set_terminator(c->module, failure, &leave));
}

/* Ends block B with a failure edge after its last operation. UNDEFINED, when
 * not zero, is that operation's result: it continues on the normal edge only. */
static bool lower_fail_edge_forward(LowerFunction *f, uint32_t b, uint32_t undefined,
    XrLirValue *operands, uint32_t count) {
    if (!lower_fail_admitted_padded(f, b, true))
        return lower_unsupported(f->owner, "invalid owner state at a cancellation point");
    LowerGuardOwners owners = {0};
    bool admitted = false;
    bool good = lower_fail_owners(f, f->blocks[b], undefined, &owners, &admitted);
    if (good && !admitted) good = lower_unsupported(f->owner, "cancellation cannot retire a live owner");
    if (good) {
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

/* A runtime operation that reports its failure as the context's status ends
 * its block with a failure edge where calls take one. */
static bool lower_fail_runtime_forward(LowerFunction *f, uint32_t b, XrLirValue *values, uint32_t count) {
    const XrLirFunctionData *function = &f->owner->module->functions[f->function.id - 1];
    const XrLirBlockData *block = &function->blocks[f->blocks[b].id - 1];
    if (block->terminated || !block->instruction_count) return true;
    const XrLirInstructionView *last = &block->instructions[block->instruction_count - 1].view;
    if (!xr_lir_internal_suspend_point(last->op)) return true;
    if (!lower_can_cancel(f)) return lower_unsupported(f->owner, "suspension point without control metadata");
    return lower_fail_edge_forward(f, b, last->result, values, count);
}

static bool lower_fail_runtime(LowerFunction *f, uint32_t b) {
    return lower_fail_runtime_forward(f, b, NULL, 0);
}

/* Only cancellation bypasses a declared business error handler. */
static bool lower_fail_invoke_dispatch(LowerFunction *f, uint32_t b, XrLirInstruction *call) {
    Lower *c = f->owner;
    const XrLirFunctionData *function = &c->module->functions[f->function.id - 1];
    /* The startup entry publishes or reports its module's error directly. */
    bool await = call->op == XR_LIR_TASK_AWAIT;
    if (!await && (f->function.id == c->module->startup_entry || !lower_can_cancel(f) ||
        !lower_unwinds(c, f->source, &f->source->instructions[c->instruction]))) return true;
    if (!lower_fail_admitted_padded(f, b, true))
        return lower_unsupported(c, "cannot release owners at a cancellable invoke");
    XrLirBlock handler = call->edges[1].target;
    const XrLirBlockData *target = &function->blocks[handler.id - 1];
    uint32_t count = target->parameter_count;
    if (!count) return lower_fail_plain(f, b);
    /* Every owner but the error must be one a single release retires. */
    for (uint32_t p = 1; p < count; ++p) {
        if (function->values[target->parameters[p] - 1].held) return lower_fail_plain(f, b);
        XrLirType type = function->values[target->parameters[p] - 1].type;
        if (xr_lir_block_owner_type(c->module, type) &&
            lower_fail_release(f, type) == XR_LIR_OP_INVALID) return lower_fail_plain(f, b);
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
        /* What each of them was called before the call. */
        XrLirValue *origins = lower_alloc(c, (size_t)owners.count + 1, sizeof(*origins));
        good = released_types && released && origins;
        uint32_t release_count = 0;
        if (good) {
            released_types[0] = XR_LIR_U8;
            for (uint32_t a = 0; a < owners.count; ++a)
                if (owners.values[a].id != forwarded[0].id) {
                    const XrLirEdge *edge = &call->edges[1];
                    uint32_t p = count - edge->argument_count;
                    while (p < count && forwarded[p].id != owners.values[a].id) ++p;
                    XR_DCHECK(p < count, "a dispatched owner is an argument of the error edge");
                    origins[release_count] = edge->arguments[p - (count - edge->argument_count)];
                    released[release_count] = owners.values[a];
                    released_types[++release_count] = owners.types[a];
                }
        }
        XrLirBlock landing = {0};
        XrLirValue status = {0};
        XrLirInstruction read = {.op=XR_LIR_FAIL_STATUS,.type=XR_LIR_U8,.source=source};
        XrLirInstruction branch = {.op=XR_LIR_FAIL_BR,.type=XR_LIR_UNIT,.operands=&status,.operand_count=1,
            .edge_count=2,.edges={{handler, forwarded, count}, {landing, released, release_count}},.source=source};
        good = good && lower_build(c, xr_lir_add_block(c->module, f->function, released_types, release_count + 1, &landing)) &&
            lower_fail_shapes(f, landing, released, release_count, 1) &&
            lower_build(c, xr_lir_emit_value(c->module, dispatch, &read, &status));
        branch.edges[1].target = landing;
        good = good && lower_build(c, xr_lir_set_terminator(c->module, dispatch, &branch));
        if (good) {
            good = lower_fail_landing(f, b, landing, released_types, origins, release_count, true);
            if (good) call->edges[1].target = dispatch;
        }
        xr_free(released_types);
        xr_free(released);
        xr_free(origins);
    }
    xr_free(owners.types);
    xr_free(owners.values);
    xr_free(types);
    xr_free(elements);
    xr_free(forwarded);
    return good;
}
