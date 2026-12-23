/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_view_cells.inc.c - Loans that a failure edge ends
 */
/* The normal XIR use frontier does not contain the new failure edges.
 * On each such edge end a loan before its physical Cell retires, unless
 * the landing can still read it (including a forwarded handler argument).
 * Cleanup names a keeper, never a read of a possibly failed constructor.
 * Slotless formals end logically only. */
typedef struct LowerViewLife {
    bool changes, live_out, needed;
} LowerViewLife;

static void lower_view_lifetime(const XrLirModule *m, const XrLirFunctionData *f, uint32_t id, LowerViewLife *life) {
    const XrLirValueData *value = &f->values[id - 1];
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        bool born = value->parameter && (value->block ? value->block : f->entry) == b + 1;
        life[b] = (LowerViewLife){.changes=born,.live_out=born};
        for (uint32_t i = 0; i < block->instruction_count; ++i) {
            const XrLirInstructionView *op = &block->instructions[i].view;
            if (!life[b].changes) {
                for (uint32_t a = 0; a < op->operand_count; ++a) life[b].needed |= op->operands[a] == id;
                for (uint32_t e = 0; e < op->edge_count; ++e)
                    for (uint32_t a = 0; a < op->edges[e].argument_count; ++a)
                        life[b].needed |= op->edges[e].arguments[a] == id;
            }
            XrLirSliceIntrinsic role;
            bool ends = (op->op == XR_LIR_SLICE_CLEANUP || op->op == XR_LIR_SLICE_FORMAL_CLEANUP) && op->bits == id;
            if (op->op == XR_LIR_CALL_INTRINSIC && op->operand_count && op->operands[0] == id &&
                xr_lir_slice_intrinsic_view(m, op->intrinsic, &role) == XR_LIR_OK)
                ends |= xr_lir_slice_role_ends(role.operation) || role.operation == XR_LIR_SLICE_OP_MUT_MOVE;
            if (op->result == id || ends) {
                life[b].changes = true;
                life[b].live_out = !ends;
            }
        }
    }
    /* May-live goes forward, reads before a definition or end go backward.
     * A dead path reaching a shared block is safe: cleanup tolerates an
     * empty keeper. Its instruction does not grant permission to read. */
    bool changed = true;
    while (changed) {
        changed = false;
        for (uint32_t b = 0; b < f->block_count; ++b) {
            const XrLirBlockData *block = &f->blocks[b];
            const XrLirInstructionView *term = &block->instructions[block->instruction_count - 1].view;
            for (uint32_t e = 0; e < term->edge_count; ++e) {
                LowerViewLife *to = &life[term->edges[e].target - 1];
                if (life[b].live_out && !to->changes && !to->live_out) to->live_out = changed = true;
                if (to->needed && !life[b].changes && !life[b].needed) life[b].needed = changed = true;
            }
        }
    }
}

static bool lower_view_failure_cleanups(LowerFunction *f) {
    Lower *c = f->owner;
    const XrLirFunctionData *function = &c->module->functions[f->function.id - 1];
    LowerViewLife *life = NULL;
    XrLirCleanupInsertion *items = NULL;
    size_t count = 0, capacity = 0;
    bool good = true;
    for (uint32_t n = function->value_count; n && good; --n) {
        const XrLirValueData *value = &function->values[n - 1];
        if (!xr_lir_internal_slice_type(c->module, value->type)) continue;
        if (!life) {
            life = lower_alloc(c, function->block_count, sizeof(*life));
            if (!life) { good = false; break; }
            for (uint32_t b = 0; b < function->block_count; ++b)
                if (!function->blocks[b].terminated) good = lower_unsupported(c, "unfinished Slice control flow");
            if (!good) break;
        }
        lower_view_lifetime(c->module, function, n, life);
        for (uint32_t b = 0; b < function->block_count; ++b) {
            if (!life[b].live_out) continue;
            const XrLirBlockData *block = &function->blocks[b];
            const XrLirInstructionView *term = &block->instructions[block->instruction_count - 1].view;
            if (term->op != XR_LIR_FAIL_BR && !xr_lir_failure_landed(term) && term->op != XR_LIR_CONDBR) continue;
            uint32_t target = term->edges[term->edge_count - 1].target;
            /* The panic-only handler may need the loan. Its other status
             * path skips the handler and retires the retained Cells. */
            if (term->op == XR_LIR_CONDBR) {
                const XrLirBlockData *rest = &function->blocks[target - 1];
                if (rest->instructions[rest->instruction_count - 1].view.op != XR_LIR_FAIL_RETURN ||
                    !life[b].needed) continue;
            }
            if (life[target - 1].needed) continue;
            void *grown = lower_view_reserve(c, items, count, &capacity, sizeof(*items));
            if (!grown) { good = false; break; }
            items = grown;
            items[count++] = (XrLirCleanupInsertion){.block={c->module,f->function.id,target},
                .target={c->module,f->function.id,n},.op=value->parameter && !value->block ?
                    XR_LIR_SLICE_FORMAL_CLEANUP : XR_LIR_SLICE_CLEANUP,.source=term->source};
        }
    }
    if (good && count) good = lower_build(c, xr_lir_internal_cleanup_batch(c->module, f->function, items, count));
    xr_free(life);
    xr_free(items);
    return good;
}
