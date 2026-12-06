/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_array_cell_flow.inc.c - Managed Cell availability through actual CFG edges
 *
 * KEY CONCEPT:
 *   A constructor creates one active instance. Synchronous parameters borrow
 *   that instance, and every normal exit or reconstruction consumes its owner.
 */
enum { LIR_ARRAY_CELL_EMPTY = 1, LIR_ARRAY_CELL_OWNED = 2 };
static bool lir_cfg_cell(XrLirType type) {
    return type == XR_LIR_ARRAY_CELL || type == XR_LIR_MAP_STRING_I64_CELL || type==XR_LIR_SET_I64_CELL;
}
static bool lir_cfg_reference(XrLirType type) {
    return type == XR_LIR_ARRAY_REF || type == XR_LIR_MAP_STRING_I64_REF || type==XR_LIR_SET_I64_REF;
}
typedef struct LirArrayCellFlow {
    const XrLirFunctionData *function;
    const LirGraph *graph;
    uint32_t *owners;
    uint8_t *out, *current;
    uint32_t count;
} LirArrayCellFlow;

static void lir_array_cell_input(LirArrayCellFlow *flow, uint32_t block) {
    if (!flow->count) return;
    const LirGraph *g = flow->graph;
    memset(flow->current, block == g->entry ? LIR_ARRAY_CELL_EMPTY : 0, flow->count);
    for (uint32_t p = g->offsets[block]; p < g->offsets[block + 1]; ++p) {
        const uint8_t *out = &flow->out[(size_t)g->predecessors[p] * flow->count];
        for (uint32_t c = 0; c < flow->count; ++c) flow->current[c] |= out[c];
    }
}
static void lir_array_cell_transfer(LirArrayCellFlow *flow, uint32_t block) {
    const XrLirBlockData *body = &flow->function->blocks[block];
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        const XrLirInstructionView *v = &body->instructions[i].view;
        if (v->op == XR_LIR_CELL_NEW && lir_cfg_cell(v->type))
            flow->current[flow->owners[v->result - 1] - 1] = LIR_ARRAY_CELL_OWNED;
        else if ((v->op == XR_LIR_ARRAY_CELL_DROP || v->op == XR_LIR_MAP_CELL_DROP || v->op==XR_LIR_SET_CELL_DROP) && flow->owners[v->operands[0] - 1])
            flow->current[flow->owners[v->operands[0] - 1] - 1] = LIR_ARRAY_CELL_EMPTY;
    }
}
static XrLirStatus lir_array_cell_block(LirArrayCellFlow *flow, uint32_t function,
    uint32_t block, XrLirDiagnostic *d) {
    const XrLirFunctionData *f = flow->function;
    const XrLirBlockData *body = &f->blocks[block];
    lir_array_cell_input(flow, block);
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        const XrLirInstructionView *v = &body->instructions[i].view;
        uint32_t directory_owner = 0;
        for (uint32_t a = 0; a < v->operand_count; ++a) {
            uint32_t id = v->operands[a];
            XrLirType type = f->values[id - 1].type;
            if (!lir_cfg_cell(type) && !lir_cfg_reference(type)) continue;
            uint32_t owner = flow->owners[id - 1];
            if (owner && flow->current[owner - 1] != LIR_ARRAY_CELL_OWNED)
                return xr_lir_internal_error(d, "Managed Cell use follows release or precedes initialization",
                    function, block + 1, i + 1, &v->source);
            if (v->op == XR_LIR_HOST_DIRECTORY_RETURN_GUARD && a == 0 &&
                type == XR_LIR_ARRAY_CELL && owner) {
                /* The guard drops this one owner only on its terminating failure path. */
                directory_owner = owner;
                continue;
            }
            /* A synchronous checked call can borrow its Array binding
             * for the call. The reference still cannot cross either edge. */
            bool allowed = lir_cfg_reference(type) ?
                v->op == XR_LIR_ARRAY_REF_READ || v->op == XR_LIR_ARRAY_REF_WRITE ||
                v->op == XR_LIR_MAP_REF_READ || v->op == XR_LIR_MAP_REF_WRITE ||
                v->op == XR_LIR_SET_REF_READ || v->op == XR_LIR_SET_REF_WRITE ||
                v->op == XR_LIR_SET_ADD || v->op == XR_LIR_SET_REMOVE || v->op == XR_LIR_SET_CLEAR ||
                (v->op == XR_LIR_INVOKE && type == XR_LIR_ARRAY_REF &&
                    xr_lir_invoke_array_ref_element(f->values[id - 1].array_element)) ||
                (xr_lir_parallel_map_into(v->op) && a + 1 == v->operand_count && type == XR_LIR_ARRAY_REF &&
                    f->values[id - 1].array_element == XR_LIR_I64) ||
                v->op == XR_LIR_CALL || v->op == XR_LIR_CALL_INTRINSIC :
                v->op == XR_LIR_CELL_READ || v->op == XR_LIR_CELL_WRITE || v->op == XR_LIR_CALL ||
                v->op == XR_LIR_CALL_INTRINSIC || v->op == XR_LIR_CHECKED_ARRAY_PUSH ||
                v->op == XR_LIR_ARRAY_CELL_DROP || v->op == XR_LIR_ARRAY_BORROW ||
                v->op == XR_LIR_MAP_CELL_DROP || v->op == XR_LIR_SET_CELL_DROP || v->op == XR_LIR_MAP_BORROW || v->op == XR_LIR_SET_BORROW ||
                v->op == XR_LIR_SET_ADD || v->op == XR_LIR_SET_REMOVE || v->op == XR_LIR_SET_CLEAR;
            if (!allowed)
                return xr_lir_internal_error(d, "Managed Cell handle cannot escape its activation",
                    function, block + 1, i + 1, &v->source);
            if (v->op == XR_LIR_ARRAY_CELL_DROP || v->op == XR_LIR_MAP_CELL_DROP || v->op==XR_LIR_SET_CELL_DROP) {
                if (!owner)
                    return xr_lir_internal_error(d, "incoming Managed Cell borrow cannot be released",
                        function, block + 1, i + 1, &v->source);
                flow->current[owner - 1] = LIR_ARRAY_CELL_EMPTY;
            }
        }
        if (v->op == XR_LIR_CELL_NEW && lir_cfg_cell(v->type)) {
            uint32_t owner = flow->owners[v->result - 1] - 1;
            if (flow->current[owner] != LIR_ARRAY_CELL_EMPTY)
                return xr_lir_internal_error(d, "Managed Cell reconstruction requires an empty lifetime",
                    function, block + 1, i + 1, &v->source);
            flow->current[owner] = LIR_ARRAY_CELL_OWNED;
        }
        for (uint32_t e = 0; e < v->edge_count; ++e)
            for (uint32_t a = 0; a < v->edges[e].argument_count; ++a)
                if (lir_cfg_cell(f->values[v->edges[e].arguments[a] - 1].type) ||
                    lir_cfg_reference(f->values[v->edges[e].arguments[a] - 1].type))
                    return xr_lir_internal_error(d, "Managed Cell handle cannot transfer on an edge",
                        function, block + 1, i + 1, &v->source);
        if (v->op == XR_LIR_HOST_DIRECTORY_FAIL || v->op == XR_LIR_HOST_DIRECTORY_RETURN_GUARD ||
            v->op == XR_LIR_MANAGED_FAILURE)
            for (uint32_t c = 0; c < flow->count; ++c)
                if (c + 1 != directory_owner && flow->current[c] != LIR_ARRAY_CELL_EMPTY)
                    return xr_lir_internal_error(d, "directory exit requires retired Managed Cells",
                        function, block + 1, i + 1, &v->source);
        if (v->op == XR_LIR_RET)
            for (uint32_t c = 0; c < flow->count; ++c)
                if (flow->current[c] != LIR_ARRAY_CELL_EMPTY)
                    return xr_lir_internal_error(d, "Managed Cell owner requires release on each normal exit",
                        function, block + 1, i + 1, &v->source);
    }
    return XR_LIR_OK;
}

static XrLirStatus lir_array_cells(const XrLirFunctionData *f, uint32_t function,
    const LirGraph *g, XrLirDiagnostic *d) {
    uint32_t count = 0;
    for (uint32_t v = 0; v < f->value_count; ++v) {
        if (!lir_cfg_cell(f->values[v].type) && !lir_cfg_reference(f->values[v].type)) continue;
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, v + 1);
        if (lir_cfg_cell(f->values[v].type) && definition && definition->op == XR_LIR_CELL_NEW) ++count;
        else if (lir_cfg_reference(f->values[v].type) && definition &&
            (definition->op == XR_LIR_ARRAY_BORROW || definition->op == XR_LIR_MAP_BORROW || definition->op == XR_LIR_SET_BORROW))
            continue;
        else if (!f->values[v].parameter || f->values[v].block)
            return xr_lir_internal_error(d, "Managed Cell requires a real constructor or incoming borrow",
                function, f->values[v].block, 0, definition ? &definition->source : NULL);
    }
    size_t owner_bytes = (size_t)f->value_count * sizeof(uint32_t);
    size_t pairs = (size_t)f->block_count * count;
    if ((f->value_count && owner_bytes / sizeof(uint32_t) != f->value_count) ||
        (count && pairs / count != f->block_count))
        return lir_status_error(d, XR_LIR_OUT_OF_MEMORY, "Array Cell flow allocation size overflow");
    LirArrayCellFlow flow = {.function = f, .graph = g, .count = count};
    flow.owners = f->value_count ? xr_malloc(owner_bytes) : NULL;
    flow.out = pairs ? xr_malloc(pairs) : NULL;
    flow.current = count ? xr_malloc(count) : NULL;
    if ((f->value_count && !flow.owners) || (pairs && !flow.out) || (count && !flow.current)) {
        xr_free(flow.current); xr_free(flow.out); xr_free(flow.owners);
        return lir_status_error(d, XR_LIR_OUT_OF_MEMORY, "Array Cell flow allocation failed");
    }
    if (owner_bytes) memset(flow.owners, 0, owner_bytes);
    if (pairs) memset(flow.out, 0, pairs);
    uint32_t owner = 0;
    for (uint32_t v = 0; v < f->value_count; ++v) {
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, v + 1);
        if (definition && definition->op == XR_LIR_CELL_NEW && lir_cfg_cell(definition->type))
            flow.owners[v] = ++owner;
    }
    for (uint32_t v = 0; v < f->value_count; ++v) {
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, v + 1);
        if (definition && (definition->op == XR_LIR_ARRAY_BORROW || definition->op == XR_LIR_MAP_BORROW || definition->op == XR_LIR_SET_BORROW))
            flow.owners[v] = flow.owners[definition->operands[0] - 1];
    }
    XR_DCHECK(owner == count, "each managed Cell constructor has one flow owner");
    bool changed = count != 0;
    while (changed) {
        changed = false;
        for (uint32_t r = 0; r < g->count; ++r) {
            uint32_t block = g->order[r];
            lir_array_cell_input(&flow, block);
            lir_array_cell_transfer(&flow, block);
            uint8_t *out = &flow.out[(size_t)block * count];
            if (memcmp(out, flow.current, count)) { memcpy(out, flow.current, count); changed = true; }
        }
    }
    XrLirStatus status = XR_LIR_OK;
    for (uint32_t b = 0; b < f->block_count && status == XR_LIR_OK; ++b)
        status = lir_array_cell_block(&flow, function, b, d);
    xr_free(flow.current); xr_free(flow.out); xr_free(flow.owners);
    return status;
}
