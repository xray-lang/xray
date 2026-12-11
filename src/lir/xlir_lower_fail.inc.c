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
 * Only owners that a single release retires take part. A block with a held
 * or borrowed value, any other owner, an active cleanup frontier, Task owners,
 * Cells or a cleanup body keeps its failure point without an edge.
 */

/* Whether the function and block admit a failure edge at all. */
static bool lower_fail_admitted(const LowerFunction *f, uint32_t b) {
    const XrLirFunctionData *function = &f->owner->module->functions[f->function.id - 1];
    /* Cells are retired by the function's normal exits, which a failure
     * landing is not. */
    return !f->source->blocks[b].frontier && !function->cleanup_owner && !function->strict_utf8 &&
        !function->test_error_boundary && !function->generator && !f->local_tasks && !f->cell_count &&
        !f->array_cells.count;
}

/* Collects the live owners of the current block, or reports that one of its
 * values cannot cross a failure edge. */
static bool lower_fail_owners(LowerFunction *f, XrLirBlock entry, LowerGuardOwners *owners, bool *admitted) {
    Lower *c = f->owner;
    const XrLirFunctionData *function = &c->module->functions[f->function.id - 1];
    const XrLirBlockData *block = &function->blocks[entry.id - 1];
    *admitted = false;
    for (uint32_t i = 0; i < block->instruction_count; ++i) {
        const XrLirInstructionView *v = &block->instructions[i].view;
        /* A field read borrows from its sum only inside the block. */
        if (v->op == XR_LIR_SUM_GET && v->result && xr_lir_block_owner_type(c->module, v->type)) return true;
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
        if (function->values[v].held) return true;
        if (!owners->forward[v]) continue;
        if (xr_lir_internal_failure_release(c->module, function->values[v].type) == XR_LIR_OP_INVALID) return true;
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

static bool lower_fail_split(LowerFunction *f, uint32_t b, LowerGuardOwners *owners) {
    Lower *c = f->owner;
    XrLirSource source = lower_source(c);
    XrLirBlock entry = f->blocks[b], normal = {0}, failure = {0};
    /* The terminator of the source block ends the last normal successor. */
    if (!f->exits) {
        f->exits = lower_alloc(c, f->source->block_count, sizeof(*f->exits));
        if (!f->exits) return false;
    }
    XrLirType *types = lower_alloc(c, (size_t)owners->count + 1, sizeof(*types));
    if (!types) return false;
    types[0] = XR_LIR_U8;
    if (owners->count) memcpy(types + 1, owners->types, owners->count * sizeof(*types));
    bool added = lower_build(c, xr_lir_add_block(c->module, f->function, types + 1, owners->count, &normal)) &&
        lower_build(c, xr_lir_add_block(c->module, f->function, types, owners->count + 1, &failure));
    xr_free(types);
    XrLirValue status = {0}, delivered = {0};
    XrLirInstruction read = {.op=XR_LIR_FAIL_STATUS,.type=XR_LIR_U8,.source=source};
    if (!added || !lower_build(c, xr_lir_emit_value(c->module, entry, &read, &status)) ||
        !lower_build(c, xr_lir_block_parameter(c->module, failure, 0, &delivered))) return false;
    XrLirInstruction branch = {.op=XR_LIR_FAIL_BR,.type=XR_LIR_UNIT,.operands=&status,.operand_count=1,
        .edge_count=2,.edges={{normal, owners->values, owners->count}, {failure, owners->values, owners->count}},
        .source=source};
    if (!lower_build(c, xr_lir_set_terminator(c->module, entry, &branch))) return false;
    for (uint32_t a = owners->count; a-- > 0;) {
        XrLirValue retired;
        if (!lower_build(c, xr_lir_block_parameter(c->module, failure, a + 1, &retired))) return false;
        XrLirInstruction drop = {.op=xr_lir_internal_failure_release(c->module, owners->types[a]),.type=XR_LIR_UNIT,
            .operands=&retired,.operand_count=1,.source=source};
        if (!lower_build(c, xr_lir_emit_effect(c->module, failure, &drop))) return false;
    }
    for (uint32_t a = 0; a < owners->count; ++a) {
        XrLirValue continued;
        if (!lower_build(c, xr_lir_block_parameter(c->module, normal, a, &continued))) return false;
        owners->forward[owners->values[a].id - 1] = continued.id;
    }
    XrLirInstruction leave = {.op=XR_LIR_FAIL_RETURN,.type=XR_LIR_UNIT,.operands=&delivered,.operand_count=1,
        .source=source};
    if (!lower_build(c, xr_lir_set_terminator(c->module, failure, &leave))) return false;
    if (owners->count) {
        lower_guard_forward(owners, f->values, f->source->parameter_count + f->source->instruction_count);
        lower_guard_forward(owners, f->current, f->cell_count);
    }
    f->blocks[b] = normal;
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
/* Whether calls in this function take failure edges. Slice and Array-cell
 * analyses that run after a body is lowered map each source block to the one
 * LIR block it ends in, and cleanup path proofs do not yet follow failure
 * edges ahead of a frontier. A function that may suspend runs as task steps,
 * which never take the status form, and its compact recursive steps need the
 * call and its use in one block. Such a function keeps implicit call failure;
 * a synchronous function only calls synchronous ones. */
static bool lower_fail_call_blocks(LowerFunction *f) {
    if (!f->fail_calls) {
        const XrXirTypes *types = f->owner->source->types;
        XrXirEffect suspend = XR_XIR_EFFECT_UNKNOWN;
        bool implicit = xr_xir_compile_specialization_suspend(f->owner->request->closed,
            (uint32_t)(f->source - f->owner->source->functions), &suspend) != XR_XIR_OK ||
            suspend != XR_XIR_EFFECT_NONE;
        for (uint32_t b = 0; b < f->source->block_count && !implicit; ++b) implicit = f->source->blocks[b].frontier != 0;
        for (uint32_t p = 0; p < f->source->parameter_count && !implicit; ++p) {
            const XrXirTypeNode *node = xr_xir_type_node(types, f->source->parameters[p]);
            implicit = node && (node->kind == XR_XIR_TYPE_SLICE || node->kind == XR_XIR_TYPE_MUT_SLICE);
        }
        for (uint32_t i = 0; i < f->source->instruction_count && !implicit; ++i) {
            const XrXirTypeNode *node = xr_xir_type_node(types, f->source->instructions[i].type);
            implicit = node && (node->kind == XR_XIR_TYPE_SLICE || node->kind == XR_XIR_TYPE_MUT_SLICE);
        }
        f->fail_calls = implicit ? 2 : 1;
    }
    return f->fail_calls == 1;
}
static bool lower_fail_call(LowerFunction *f, uint32_t b, const XrLirInstruction *call) {
    const XrLirModule *m = f->owner->module;
    if (!lower_fail_call_blocks(f)) return false;
    if (call->op != XR_LIR_CALL || !call->callee.id || call->callee.id > m->function_count) return false;
    const XrLirFunctionData *callee = &m->functions[call->callee.id - 1];
    if (callee->kind != XR_LIR_FUNCTION_DEFINITION || callee->error || callee->cleanup_owner || callee->generator ||
        xr_lir_block_owner_type(m, call->type)) return false;
    const XrLirFunctionData *function = &m->functions[f->function.id - 1];
    const XrLirBlockData *block = &function->blocks[f->blocks[b].id - 1];
    return !block->terminated && block->instruction_count &&
        block->instructions[block->instruction_count - 1].view.op == XR_LIR_CALL;
}

/* Gives the failure point that ends the current block a failure edge when
 * the block admits one; otherwise the point keeps its implicit failure. */
static bool lower_fail_edge(LowerFunction *f, uint32_t b) {
    if (!lower_fail_admitted(f, b)) return true;
    LowerGuardOwners owners = {0};
    bool admitted = false;
    bool good = lower_fail_owners(f, f->blocks[b], &owners, &admitted);
    if (good && admitted) good = lower_fail_split(f, b, &owners);
    xr_free(owners.types);
    xr_free(owners.values);
    xr_free(owners.forward);
    return good;
}
