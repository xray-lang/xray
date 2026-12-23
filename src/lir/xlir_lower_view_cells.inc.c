/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_view_cells.inc.c - Physical binding demand through borrowed windows
 */
typedef struct LowerViewCellLink { uint32_t value; size_t next; } LowerViewCellLink;
typedef struct LowerViewCellGraph {
    size_t *heads;
    LowerViewCellLink *links;
    uint32_t *queue, *seen;
    uint8_t *without;
    size_t count, capacity, extent;
} LowerViewCellGraph;

static bool lower_view_cell_link(LowerFunction *f, LowerViewCellGraph *graph, uint32_t parent, uint32_t value) {
    void *grown = lower_view_reserve(f->owner, graph->links, graph->count, &graph->capacity, sizeof(*graph->links));
    if (!grown) return false;
    graph->links = grown;
    graph->links[graph->count] = (LowerViewCellLink){value,graph->heads[parent]};
    graph->heads[parent] = graph->count++; return true;
}
static bool lower_view_cell_graph(LowerFunction *f, LowerViewCellGraph *graph) {
    const XrLirFunctionData *function = &f->owner->module->functions[f->function.id - 1];
    graph->extent = function->value_count;
    if (graph->extent == SIZE_MAX) return lower_unsupported(f->owner, "Slice binding demand capacity");
    ++graph->extent;
    graph->heads = lower_alloc(f->owner, graph->extent, sizeof(*graph->heads));
    graph->queue = lower_alloc(f->owner, graph->extent, sizeof(*graph->queue));
    graph->seen = lower_alloc(f->owner, graph->extent, sizeof(*graph->seen));
    graph->without = lower_alloc(f->owner, f->source->block_count, 1);
    if (!graph->heads || !graph->queue || !graph->seen || !graph->without) return false;
    for (size_t n = 0; n < graph->extent; ++n) graph->heads[n] = SIZE_MAX;
    for (uint32_t n = 0; n < function->value_count; ++n) {
        const XrLirInstructionView *op = xr_lir_internal_value_definition(function, n + 1);
        XrLirSliceIntrinsic role;
        if (op && (op->op == XR_LIR_ARRAY_BORROW || (op->op == XR_LIR_CALL_INTRINSIC &&
            xr_lir_slice_intrinsic_view(f->owner->module, op->intrinsic, &role) == XR_LIR_OK &&
            xr_lir_slice_role_creates(role.operation))))
            if (!lower_view_cell_link(f, graph, op->operands[0], op->result)) return false;
        if (op && op->op == XR_LIR_CALL && xr_lir_internal_slice_type(f->owner->module,op->type)) {
            XrLirSliceFunctionFact contract;
            if (xr_lir_internal_slice_function_fact(f->owner->module,op->callee,&contract) != XR_LIR_OK ||
                !contract.available || contract.result_parameter >= op->operand_count)
                return lower_unsupported(f->owner,"Slice call has no physical source-origin link");
            if (!lower_view_cell_link(f,graph,op->operands[contract.result_parameter],op->result)) return false;
        }
    }
    for (uint32_t b = 0; b < f->source->block_count; ++b) if (f->reachable[b]) {
        f->owner->block = b;
        f->owner->instruction = f->source->blocks[b].first + f->source->blocks[b].count - 1;
        if (f->cell_count) memcpy(f->current, &f->states[(size_t)b * f->cell_count],
            (size_t)f->cell_count * sizeof(*f->current));
        const XrXirInstruction *term = lower_term(f->owner, f->source, b);
        if (!term) return false;
        for (uint32_t e = 0; e < lower_edge_count(f->owner,f->source,term); ++e) {
            XrLirEdge edge = {0};
            /* Query the same outgoing owners as the terminator, after any
             * status splits. Never emit a widening conversion during demand
             * analysis. A loop still targets the original block. */
            XrLirBlock saved = f->active_entry;
            f->active_entry = f->blocks[b];
            if (f->exits && f->exits[b].id) f->blocks[b] = f->exits[b];
            bool good = lower_edge_arguments(f, b, term->targets[e], &edge, LOWER_EDGE_QUERY);
            f->blocks[b] = f->active_entry;
            f->active_entry = saved;
            if (!good) { xr_free((void *)edge.arguments); return false; }
            uint32_t offset = lower_invoke_parameter(f, term->targets[e]) != XR_LIR_TYPE_INVALID;
            for (uint32_t a = 0; a < edge.argument_count && good; ++a) {
                XrLirValue source = edge.arguments[a], target = {0};
                if (!source.id || !xr_lir_internal_slice_type(f->owner->module, function->values[source.id - 1].type)) continue;
                good = lower_build(f->owner, xr_lir_block_parameter(f->owner->module, edge.target, offset + a, &target)) &&
                    lower_view_cell_link(f, graph, source.id, target.id);
            }
            xr_free((void *)edge.arguments); if (!good) return false;
        }
    }
    return true;
}

/* Before source terminators are emitted, the ordinary continuation of a
 * failure point is still part of this same source block. */
static uint32_t lower_view_next_piece(const XrLirBlockData *block) {
    if (!block->terminated || !block->instruction_count) return 0;
    const XrLirInstructionView *term = &block->instructions[block->instruction_count - 1].view;
    return term->op == XR_LIR_FAIL_BR ? term->edges[0].target : 0;
}

/* This graph extends physical storage demand only. Read and mutation rights
 * still come from the checked loan verifier, never from this reachability. */
static bool lower_view_cell_demand(LowerFunction *f, LowerViewCellGraph *graph, uint32_t owner) {
    const XrLirFunctionData *function = &f->owner->module->functions[f->function.id - 1];
    uint32_t root = f->array_cells.owners[owner].id;
    size_t head = 0, tail = 1; uint32_t generation = owner + 1; bool borrowed = false;
    graph->queue[0] = root; graph->seen[root] = generation;
    while (head < tail) {
        uint32_t value = graph->queue[head++];
        borrowed |= xr_lir_internal_slice_type(f->owner->module, function->values[value - 1].type);
        for (size_t edge = graph->heads[value]; edge != SIZE_MAX; edge = graph->links[edge].next) {
            uint32_t child = graph->links[edge].value;
            if (graph->seen[child] != generation) { graph->seen[child] = generation; graph->queue[tail++] = child; }
        }
    }
    if (!borrowed) return true;
    uint32_t definition_block = function->values[root - 1].block, source_block = UINT32_MAX;
    for (uint32_t b = 0; source_block == UINT32_MAX && b < f->source->block_count; ++b) {
        uint32_t id = f->blocks[b].id;
        for (uint32_t p = 0; id && p < function->block_count; ++p) {
            if (id == definition_block) { source_block = b; break; }
            id = lower_view_next_piece(&function->blocks[id - 1]);
        }
    }
    if (source_block == UINT32_MAX) return lower_unsupported(f->owner, "Slice source binding block");
    memset(graph->without, 0, f->source->block_count); head = tail = 0;
    if (source_block) { f->stack[tail++] = 0; graph->without[0] = 1; }
    while (head < tail) {
        uint32_t b = f->stack[head++]; const XrXirInstruction *term = lower_term(f->owner, f->source, b);
        if (!term) return false;
        uint32_t edges = lower_edge_count(f->owner, f->source, term), unwind = lower_unwind_target(f, b);
        for (uint32_t e = 0; e < edges + (unwind != 0); ++e) {
            uint32_t target = e < edges ? term->targets[e] : unwind - 1;
            if (target != source_block && !graph->without[target]) { graph->without[target] = 1; f->stack[tail++] = target; }
        }
    }
    for (uint32_t b = 0; b < f->source->block_count; ++b) if (f->reachable[b]) {
        bool needed = false, defined = b != source_block;
        uint32_t id = f->blocks[b].id;
        for (uint32_t piece = 0; id && !needed && piece < function->block_count; ++piece) {
            const XrLirBlockData *block = &function->blocks[id - 1];
            for (uint32_t p = 0; p < block->parameter_count; ++p) needed |= graph->seen[block->parameters[p]] == generation;
            for (uint32_t i = 0; i < block->instruction_count; ++i) {
                const XrLirInstructionView *op = &block->instructions[i].view;
                defined |= op->result == root;
                for (uint32_t a = 0; a < op->operand_count; ++a) needed |= graph->seen[op->operands[a]] == generation;
                if (op->op == XR_LIR_SLICE_CLEANUP && defined && !graph->without[b])
                    needed |= graph->seen[(uint32_t)op->bits] == generation;
            }
            id = lower_view_next_piece(block);
        }
        size_t at = (size_t)b * f->array_cells.count + owner;
        if (needed && !f->array_cells.define[at]) f->array_cells.use[at] = 1;
    }
    return true;
}
static bool lower_view_cell_uses(LowerFunction *f) {
    const XrLirFunctionData *function = &f->owner->module->functions[f->function.id - 1]; bool needed = false;
    for (uint32_t n = 0; n < function->value_count; ++n) needed |= xr_lir_internal_slice_type(f->owner->module, function->values[n].type);
    if (!needed) return true;
    LowerViewCellGraph graph = {0}; bool good = lower_view_cell_graph(f, &graph);
    for (uint32_t owner = 0; owner < f->array_cells.count && good; ++owner) good = lower_view_cell_demand(f, &graph, owner);
    xr_free(graph.heads); xr_free(graph.links); xr_free(graph.queue); xr_free(graph.seen); xr_free(graph.without);
    return good;
}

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
    XrLirSliceCleanupInsertion *items = NULL;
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
            items[count++] = (XrLirSliceCleanupInsertion){.block={c->module,f->function.id,target},
                .target={c->module,f->function.id,n},.formal=value->parameter && !value->block,.source=term->source};
        }
    }
    if (good && count) good = lower_build(c, xr_lir_internal_slice_cleanup_batch(c->module, f->function, items, count));
    xr_free(life);
    xr_free(items);
    return good;
}
