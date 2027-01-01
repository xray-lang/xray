/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_array_cell_flow.inc.c - Managed Cell availability through actual CFG edges
 *
 * KEY CONCEPT:
 *   The storage of a Cell lives as long as its frame. What it holds does not:
 *   a constructor and a write fill it, a take and a release empty it, and every
 *   exit or reconstruction needs it empty. Synchronous parameters borrow the
 *   storage, and an empty Cell admits only a write, a release and a take that
 *   expects it. A function may take out the Array that its caller lends; the
 *   place then admits only a write, and every exit needs an Array in it.
 */
enum { LIR_ARRAY_CELL_EMPTY = 1, LIR_ARRAY_CELL_OWNED = 2 };
static bool lir_cfg_cell(XrLirType type) {
    return type == XR_LIR_STRING_CELL || type == XR_LIR_ARRAY_CELL || type == XR_LIR_MAP_STRING_I64_CELL;
}
static bool lir_cfg_cell_value(const XrLirModule *m, const XrLirFunctionData *f, const XrLirValueData *value) {
    const XrLirInstructionView *producer = xr_lir_value_ref_payload(m, value->type) ?
        xr_lir_internal_value_definition(f, (uint32_t)(value - f->values) + 1) : NULL;
    return lir_cfg_cell(value->type) || (producer && producer->op == XR_LIR_CELL_NEW);
}
static bool lir_cfg_reference(const XrLirModule *m, XrLirType type) {
    return type == XR_LIR_ARRAY_REF || type == XR_LIR_MAP_STRING_I64_REF ||
        xr_lir_value_ref_payload(m, type);
}
typedef struct LirArrayCellFlow {
    const XrLirModule *module;
    const XrLirFunctionData *function;
    const LirGraph *graph;
    uint32_t *owners;
    uint8_t *out, *current;
    uint32_t count, cells; /* behind the Cells come the places of the caller */
} LirArrayCellFlow;

static void lir_array_cell_input(LirArrayCellFlow *flow, uint32_t block) {
    if (!flow->count) return;
    const LirGraph *g = flow->graph;
    memset(flow->current, block == g->entry ? LIR_ARRAY_CELL_EMPTY : 0, flow->cells);
    memset(flow->current + flow->cells, block == g->entry ? LIR_ARRAY_CELL_OWNED : 0, flow->count - flow->cells);
    for (uint32_t p = g->offsets[block]; p < g->offsets[block + 1]; ++p) {
        uint32_t predecessor = g->predecessors[p];
        const uint8_t *out = &flow->out[(size_t)predecessor * flow->count];
        const XrLirBlockData *body = &flow->function->blocks[predecessor];
        /* A constructor only produces the Cell on the normal edge. Keep
         * the failure edge empty even when the target has other inputs. */
        uint32_t failed = 0;
        if (body->instruction_count >= 3) {
            const XrLirInstructionView *term = &body->instructions[body->instruction_count - 1].view;
            const XrLirInstructionView *point = &body->instructions[body->instruction_count - 3].view;
            if (term->op == XR_LIR_FAIL_BR && term->edges[1].target == block + 1 &&
                point->op == XR_LIR_CELL_NEW) failed = flow->owners[point->result - 1];
        }
        for (uint32_t c = 0; c < flow->count; ++c)
            flow->current[c] |= c + 1 == failed ? LIR_ARRAY_CELL_EMPTY : out[c];
    }
}
static uint8_t lir_cfg_cell_filled(const LirArrayCellFlow *flow, const XrLirInstructionView *v) {
    return xr_lir_internal_cell_fills(flow->function, v) ? LIR_ARRAY_CELL_OWNED : LIR_ARRAY_CELL_EMPTY;
}
static void lir_array_cell_transfer(LirArrayCellFlow *flow, uint32_t block) {
    const XrLirBlockData *body = &flow->function->blocks[block];
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        const XrLirInstructionView *v = &body->instructions[i].view;
        if (v->op == XR_LIR_CELL_NEW && flow->owners[v->result - 1])
            flow->current[flow->owners[v->result - 1] - 1] = lir_cfg_cell_filled(flow, v);
        else if (xr_lir_internal_cell_release(v->op) && flow->owners[v->operands[0] - 1])
            flow->current[flow->owners[v->operands[0] - 1] - 1] = LIR_ARRAY_CELL_EMPTY;
        else if (v->op == XR_LIR_CELL_TAKE || v->op == XR_LIR_CELL_WRITE || v->op == XR_LIR_ARRAY_REF_WRITE) {
            uint32_t owner = flow->owners[v->operands[0] - 1];
            if (owner) flow->current[owner - 1] = v->op == XR_LIR_CELL_TAKE ? LIR_ARRAY_CELL_EMPTY : lir_cfg_cell_filled(flow, v);
        }
    }
}
/* Whether operand ARGUMENT of a call goes to a formal; the first operand of an
 * indirect call is the function value itself. */
static bool lir_cfg_call_argument(const XrLirInstructionView *v, uint32_t argument) {
    return v->op == XR_LIR_CALL || v->op == XR_LIR_INVOKE ||
        ((v->op == XR_LIR_CALL_INDIRECT || v->op == XR_LIR_INVOKE_INDIRECT) && argument);
}
static bool lir_cfg_string_use(const XrLirModule *m, const XrLirInstructionView *v,
    uint32_t argument, XrLirType type) {
    XrLirStringOperation role = xr_lir_string_role(m, v);
    if (type == XR_LIR_STRING_REF)
        return lir_cfg_call_argument(v, argument) || role == XR_LIR_STRING_OP_READ_REF ||
            role == XR_LIR_STRING_OP_WRITE_REF || role == XR_LIR_STRING_OP_APPEND_REF;
    if (xr_lir_cell_load(v->op) || v->op == XR_LIR_CELL_WRITE || v->op == XR_LIR_CALL ||
        v->op == XR_LIR_STRING_CELL_DROP || role == XR_LIR_STRING_OP_APPEND_CELL || role == XR_LIR_STRING_OP_BORROW_CELL)
        return true;
    XrLirSliceIntrinsic slice;
    return argument == 0 && v->op == XR_LIR_CALL_INTRINSIC &&
        xr_lir_slice_intrinsic_view(m, v->intrinsic, &slice) == XR_LIR_OK &&
        slice.operation == XR_LIR_SLICE_OP_NEW && slice.binding_type == XR_LIR_STRING_CELL;
}

static bool lir_cfg_cell_use(const XrLirModule *m, const XrLirInstructionView *v,
    uint32_t argument, const XrLirValueData *value) {
    XrLirType type = value->type;
    if (type == XR_LIR_STRING_CELL || type == XR_LIR_STRING_REF)
        return lir_cfg_string_use(m, v, argument, type);
    if (argument == 0 && v->op == XR_LIR_CALL_INTRINSIC &&
        xr_lir_internal_fixed_array_type(m, xr_lir_inline_ref_payload(m, type))) {
        XrLirSliceIntrinsic slice;
        return xr_lir_slice_intrinsic_view(m, v->intrinsic, &slice) == XR_LIR_OK &&
            slice.operation == XR_LIR_SLICE_OP_NEW && slice.binding_type == type;
    }
    if (xr_lir_value_ref_payload(m, type))
        return lir_cfg_call_argument(v, argument) || (argument == 0 &&
            (xr_lir_cell_load(v->op) || v->op == XR_LIR_CELL_WRITE || v->op == XR_LIR_VALUE_CELL_DROP ||
                (xr_lir_hash_ref_payload(m, type) && xr_lir_internal_map_role(m, v)) ||
                xr_lir_field_access(v->op) || v->op == XR_LIR_PART || v->op == XR_LIR_FIXED_ARRAY_GET || v->op == XR_LIR_FIXED_ARRAY_UPDATE));
    if (lir_cfg_reference(m, type))
        return v->op == XR_LIR_ARRAY_REF_READ || v->op == XR_LIR_ARRAY_REF_WRITE || v->op == XR_LIR_ARRAY_CUT ||
            (v->op == XR_LIR_CELL_TAKE && type == XR_LIR_ARRAY_REF) ||
            v->op == XR_LIR_MAP_REF_READ || v->op == XR_LIR_MAP_REF_WRITE ||
            (v->op == XR_LIR_PARALLEL_FILL && type == XR_LIR_ARRAY_REF) ||
            lir_cfg_call_argument(v, argument) || v->op == XR_LIR_CALL_INTRINSIC;
    return xr_lir_cell_load(v->op) || v->op == XR_LIR_CELL_WRITE || v->op == XR_LIR_CALL ||
        v->op == XR_LIR_CALL_INTRINSIC || v->op == XR_LIR_ARRAY_CELL_DROP || v->op == XR_LIR_ARRAY_BORROW ||
        v->op == XR_LIR_ARRAY_CUT || v->op == XR_LIR_MAP_CELL_DROP ||
        v->op == XR_LIR_MAP_BORROW;
}

static XrLirStatus lir_array_cell_block(LirArrayCellFlow *flow, uint32_t function,
    uint32_t block, XrLirDiagnostic *d) {
    const XrLirFunctionData *f = flow->function;
    const XrLirBlockData *body = &f->blocks[block];
    lir_array_cell_input(flow, block);
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        const XrLirInstructionView *v = &body->instructions[i].view;
        for (uint32_t a = 0; a < v->operand_count; ++a) {
            uint32_t id = v->operands[a];
            const XrLirValueData *value = &f->values[id - 1];
            XrLirType type = value->type;
            uint32_t owner = flow->owners[id - 1];
            if (!lir_cfg_cell_value(flow->module, f, value) && !lir_cfg_reference(flow->module, type) &&
                (type != XR_LIR_STRING_REF || !owner)) continue;
            /* Only a write, a release and the take that expects it accept a
             * Cell whose owner left. */
            const bool written = (v->op == XR_LIR_CELL_WRITE || v->op == XR_LIR_ARRAY_REF_WRITE) && !a;
            uint8_t ready = xr_lir_internal_cell_release(v->op) || written ||
                    (v->op == XR_LIR_CELL_TAKE && v->bits) ?
                LIR_ARRAY_CELL_OWNED | LIR_ARRAY_CELL_EMPTY : LIR_ARRAY_CELL_OWNED;
            if (owner && (!flow->current[owner - 1] || (flow->current[owner - 1] & ~ready)))
                return xr_lir_internal_error(d, "Managed Cell use follows release or precedes initialization",
                    function, block + 1, i + 1, &v->source);
            if (!lir_cfg_cell_use(flow->module, v, a, value))
                return xr_lir_internal_error(d, "Managed Cell handle cannot escape its activation",
                    function, block + 1, i + 1, &v->source);
            if (xr_lir_internal_cell_release(v->op) || v->op == XR_LIR_CELL_TAKE) {
                if (!owner)
                    return xr_lir_internal_error(d, "incoming Managed Cell borrow cannot be released",
                        function, block + 1, i + 1, &v->source);
                flow->current[owner - 1] = LIR_ARRAY_CELL_EMPTY;
            } else if (written && owner) flow->current[owner - 1] = lir_cfg_cell_filled(flow, v);
        }
        if (v->op == XR_LIR_CELL_NEW && flow->owners[v->result - 1]) {
            uint32_t owner = flow->owners[v->result - 1] - 1;
            if (flow->current[owner] != LIR_ARRAY_CELL_EMPTY)
                return xr_lir_internal_error(d, "Managed Cell reconstruction requires an empty lifetime",
                    function, block + 1, i + 1, &v->source);
            flow->current[owner] = lir_cfg_cell_filled(flow, v);
        }
        for (uint32_t e = 0; e < v->edge_count; ++e)
            for (uint32_t a = 0; a < v->edges[e].argument_count; ++a)
                if (lir_cfg_cell_value(flow->module, f, &f->values[v->edges[e].arguments[a] - 1]) ||
                    lir_cfg_reference(flow->module, f->values[v->edges[e].arguments[a] - 1].type))
                    return xr_lir_internal_error(d, "Managed Cell handle cannot transfer on an edge",
                        function, block + 1, i + 1, &v->source);
        const char *exit = v->op == XR_LIR_RET ? "Managed Cell owner requires release on each normal exit" :
            v->op == XR_LIR_FAIL_RETURN ? "Managed Cell owner requires release on each failure exit" :
            v->op == XR_LIR_RETURN_ERROR ? "Managed Cell owner requires release before returning a business error" : NULL;
        for (uint32_t c = 0; exit && c < flow->count; ++c)
            if (flow->current[c] != (c < flow->cells ? LIR_ARRAY_CELL_EMPTY : LIR_ARRAY_CELL_OWNED))
                return xr_lir_internal_error(d, c < flow->cells ? exit : "a lent Array has to be back on each exit",
                    function, block + 1, i + 1, &v->source);
    }
    return XR_LIR_OK;
}

/* Walks the takes from places of the caller and returns their number. Gives
 * each of these places its flow owner behind the Cells, with OWNERS. */
static uint32_t lir_array_places(const XrLirFunctionData *f, uint32_t *owners, uint32_t cells) {
    uint32_t takes = 0, places = 0;
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
            const XrLirInstructionView *v = &f->blocks[b].instructions[i].view;
            if (v->op != XR_LIR_CELL_TAKE || f->values[v->operands[0] - 1].type != XR_LIR_ARRAY_REF) continue;
            ++takes;
            if (owners && !owners[v->operands[0] - 1]) owners[v->operands[0] - 1] = cells + ++places;
        }
    return takes;
}

static XrLirStatus lir_array_cells(const XrLirModule *m, const XrLirFunctionData *f, uint32_t function,
    const LirGraph *g, XrLirDiagnostic *d) {
    uint32_t count = 0;
    for (uint32_t v = 0; v < f->value_count; ++v) {
        bool cell = lir_cfg_cell_value(m, f, &f->values[v]);
        if (!cell && !lir_cfg_reference(m, f->values[v].type)) continue;
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, v + 1);
        if (cell && definition && definition->op == XR_LIR_CELL_NEW) {
            ++count;
        } else if (lir_cfg_reference(m, f->values[v].type) && definition &&
            (definition->op == XR_LIR_ARRAY_BORROW || definition->op == XR_LIR_MAP_BORROW ||
             definition->op == XR_LIR_VALUE_REF_STATE))
            continue;
        else if (!f->values[v].parameter || f->values[v].block)
            return xr_lir_internal_error(d, "Managed Cell requires a real constructor or incoming borrow",
                function, f->values[v].block, 0, definition ? &definition->source : NULL);
    }
    const uint32_t cells = count;
    count += lir_array_places(f, NULL, cells);
    size_t owner_bytes = (size_t)f->value_count * sizeof(uint32_t);
    size_t pairs = (size_t)f->block_count * count;
    if ((f->value_count && owner_bytes / sizeof(uint32_t) != f->value_count) ||
        (count && pairs / count != f->block_count))
        return lir_status_error(d, XR_LIR_OUT_OF_MEMORY, "Array Cell flow allocation size overflow");
    LirArrayCellFlow flow = {.module = m, .function = f, .graph = g, .count = count, .cells = cells};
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
        if (definition && definition->op == XR_LIR_CELL_NEW && lir_cfg_cell_value(m, f, &f->values[v]))
            flow.owners[v] = ++owner;
    }
    for (uint32_t v = 0; v < f->value_count; ++v) {
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, v + 1);
        if (definition && (definition->op == XR_LIR_ARRAY_BORROW || definition->op == XR_LIR_MAP_BORROW ||
            xr_lir_string_role(m, definition) == XR_LIR_STRING_OP_BORROW_CELL))
            flow.owners[v] = flow.owners[definition->operands[0] - 1];
    }
    lir_array_places(f, flow.owners, cells);
    XR_DCHECK(owner == cells, "each managed Cell constructor has one flow owner");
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
