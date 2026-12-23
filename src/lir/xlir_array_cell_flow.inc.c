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
 *   A take leaves the instance vacant: only a write or its release may follow.
 */
enum { LIR_ARRAY_CELL_EMPTY = 1, LIR_ARRAY_CELL_OWNED = 2, LIR_ARRAY_CELL_VACANT = 4 };
static bool lir_cfg_cell(const XrLirModule *m, XrLirType type) {
    return type == XR_LIR_ARRAY_CELL || xr_lir_map_local_cell(m, type) || type==XR_LIR_SET_I64_CELL;
}
static bool lir_cfg_cell_value(const XrLirModule *m, const XrLirFunctionData *f, const XrLirValueData *value) {
    const XrLirInstructionView *producer = xr_lir_class_ref_payload(m, value->type) ?
        xr_lir_internal_value_definition(f, (uint32_t)(value - f->values) + 1) : NULL;
    return lir_cfg_cell(m, value->type) || (value->type == XR_LIR_STRING_CELL && value->block) ||
        (producer && producer->op == XR_LIR_CELL_NEW);
}
static bool lir_cfg_cell_release(XrLirOp op) {
    return op == XR_LIR_ARRAY_CELL_DROP || op == XR_LIR_MAP_CELL_DROP || op == XR_LIR_SET_CELL_DROP ||
        op == XR_LIR_STRING_CELL_DROP || op == XR_LIR_CLASS_CELL_DROP;
}
static bool lir_cfg_reference(const XrLirModule *m, XrLirType type) {
    return type == XR_LIR_ARRAY_REF || type == XR_LIR_MAP_STRING_I64_REF || type==XR_LIR_SET_I64_REF ||
        xr_lir_class_ref_payload(m, type);
}
typedef struct LirArrayCellFlow {
    const XrLirModule *module;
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
static void lir_array_cell_transfer(LirArrayCellFlow *flow, uint32_t block) {
    const XrLirBlockData *body = &flow->function->blocks[block];
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        const XrLirInstructionView *v = &body->instructions[i].view;
        if (v->op == XR_LIR_CELL_NEW && flow->owners[v->result - 1])
            flow->current[flow->owners[v->result - 1] - 1] = LIR_ARRAY_CELL_OWNED;
        else if (lir_cfg_cell_release(v->op) && flow->owners[v->operands[0] - 1])
            flow->current[flow->owners[v->operands[0] - 1] - 1] = LIR_ARRAY_CELL_EMPTY;
        else if (v->op == XR_LIR_CELL_TAKE || v->op == XR_LIR_CELL_WRITE) {
            uint32_t owner = flow->owners[v->operands[0] - 1];
            if (owner) flow->current[owner - 1] = v->op == XR_LIR_CELL_TAKE ? LIR_ARRAY_CELL_VACANT : LIR_ARRAY_CELL_OWNED;
        }
    }
}
static bool lir_cfg_string_use(const XrLirModule *m, const XrLirInstructionView *v,
    uint32_t argument, XrLirType type) {
    XrLirStringOperation role = xr_lir_string_role(m, v);
    if (type == XR_LIR_STRING_REF)
        return v->op == XR_LIR_CALL || v->op == XR_LIR_INVOKE || role == XR_LIR_STRING_OP_READ_REF ||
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
    if (xr_lir_class_ref_payload(m, type))
        return v->op == XR_LIR_CALL || (v->op == XR_LIR_CALL_INDIRECT && argument > 0) || (argument == 0 &&
            (xr_lir_cell_load(v->op) || v->op == XR_LIR_CELL_WRITE || v->op == XR_LIR_CLASS_CELL_DROP));
    if (lir_cfg_reference(m, type))
        return v->op == XR_LIR_ARRAY_REF_READ || v->op == XR_LIR_ARRAY_REF_WRITE ||
            v->op == XR_LIR_MAP_REF_READ || v->op == XR_LIR_MAP_REF_WRITE ||
            v->op == XR_LIR_SET_REF_READ || v->op == XR_LIR_SET_REF_WRITE ||
            v->op == XR_LIR_SET_ADD || v->op == XR_LIR_SET_REMOVE || v->op == XR_LIR_SET_CLEAR ||
            (xr_lir_parallel_map_into(v->op) && argument + 1 == v->operand_count && type == XR_LIR_ARRAY_REF) ||
            (v->op == XR_LIR_NET_READ_INTO && argument == 1 && type == XR_LIR_ARRAY_REF) ||
            (v->op == XR_LIR_INVOKE && type == XR_LIR_ARRAY_REF &&
                xr_lir_invoke_array_ref_element(value->array_element)) ||
            v->op == XR_LIR_CALL || v->op == XR_LIR_CALL_INTRINSIC;
    if (v->op == XR_LIR_NET_READ_INTO) return argument == 1 && type == XR_LIR_ARRAY_CELL;
    return xr_lir_cell_load(v->op) || v->op == XR_LIR_CELL_WRITE || v->op == XR_LIR_CALL ||
        v->op == XR_LIR_CALL_INTRINSIC || v->op == XR_LIR_ARRAY_CELL_DROP || v->op == XR_LIR_ARRAY_BORROW || v->op == XR_LIR_MAP_CELL_DROP ||
        v->op == XR_LIR_SET_CELL_DROP || v->op == XR_LIR_MAP_BORROW || v->op == XR_LIR_SET_BORROW ||
        v->op == XR_LIR_SET_ADD || v->op == XR_LIR_SET_REMOVE || v->op == XR_LIR_SET_CLEAR;
}

/* A checked State borrow is adjacent to its consumer across the success
 * edge only. No join, intervening use or alternate input may carry it. */
static bool lir_class_borrow_adjacent(const LirArrayCellFlow *flow, uint32_t id, uint32_t block, uint32_t i) {
    const XrLirFunctionData *f = flow->function;
    if (i) return f->values[id - 1].block == block + 1 && f->blocks[block].instructions[i - 1].view.result == id;
    const LirGraph *g = flow->graph;
    if (block == g->entry || g->offsets[block + 1] - g->offsets[block] != 1) return false;
    uint32_t pred = g->predecessors[g->offsets[block]];
    const XrLirBlockData *source = &f->blocks[pred];
    uint32_t count = source->instruction_count;
    if (f->values[id - 1].block != pred + 1 || count < 3) return false;
    const XrLirInstructionView *borrow = &source->instructions[count - 3].view;
    const XrLirInstructionView *status = &source->instructions[count - 2].view;
    const XrLirInstructionView *branch = &source->instructions[count - 1].view;
    return borrow->op == XR_LIR_CLASS_REF_STATE && borrow->result == id &&
        status->op == XR_LIR_FAIL_STATUS && branch->op == XR_LIR_FAIL_BR &&
        branch->operands[0] == status->result && branch->edges[0].target == block + 1;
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
            /* Only a write and a release accept a Cell whose owner left. */
            uint8_t ready = lir_cfg_cell_release(v->op) || (v->op == XR_LIR_CELL_WRITE && !a) ?
                LIR_ARRAY_CELL_OWNED | LIR_ARRAY_CELL_VACANT : LIR_ARRAY_CELL_OWNED;
            if (owner && (!flow->current[owner - 1] || (flow->current[owner - 1] & ~ready)))
                return xr_lir_internal_error(d, "Managed Cell use follows release or precedes initialization",
                    function, block + 1, i + 1, &v->source);
            if (!lir_cfg_cell_use(flow->module, v, a, value))
                return xr_lir_internal_error(d, "Managed Cell handle cannot escape its activation",
                    function, block + 1, i + 1, &v->source);
            if (xr_lir_class_ref_payload(flow->module, type) && !owner) {
                if (v->op == XR_LIR_CALL_INDIRECT)
                    return xr_lir_internal_error(d, "indirect Class borrow requires its local owning binding",
                        function, block + 1, i + 1, &v->source);
                if (v->op == XR_LIR_CALL && v->callee &&
                    xr_lir_scoped_class_ref_target(flow->module, &flow->module->functions[v->callee - 1]))
                    return xr_lir_internal_error(d, "suspending Class ref requires its local owning binding",
                        function, block + 1, i + 1, &v->source);
            }
            if (xr_lir_class_ref_payload(flow->module, type) && !value->parameter && !owner &&
                (v->op != XR_LIR_CALL || !lir_class_borrow_adjacent(flow, id, block, i)))
                return xr_lir_internal_error(d, "Class State borrow requires its immediate direct call",
                    function, block + 1, i + 1, &v->source);
            if (lir_cfg_cell_release(v->op) || v->op == XR_LIR_CELL_TAKE) {
                if (!owner)
                    return xr_lir_internal_error(d, "incoming Managed Cell borrow cannot be released",
                        function, block + 1, i + 1, &v->source);
                flow->current[owner - 1] = v->op == XR_LIR_CELL_TAKE ? LIR_ARRAY_CELL_VACANT : LIR_ARRAY_CELL_EMPTY;
            } else if (v->op == XR_LIR_CELL_WRITE && !a && owner) flow->current[owner - 1] = LIR_ARRAY_CELL_OWNED;
        }
        if (v->op == XR_LIR_CELL_NEW && flow->owners[v->result - 1]) {
            uint32_t owner = flow->owners[v->result - 1] - 1;
            if (flow->current[owner] != LIR_ARRAY_CELL_EMPTY)
                return xr_lir_internal_error(d, "Managed Cell reconstruction requires an empty lifetime",
                    function, block + 1, i + 1, &v->source);
            flow->current[owner] = LIR_ARRAY_CELL_OWNED;
        }
        for (uint32_t e = 0; e < v->edge_count; ++e)
            for (uint32_t a = 0; a < v->edges[e].argument_count; ++a)
                if (lir_cfg_cell_value(flow->module, f, &f->values[v->edges[e].arguments[a] - 1]) ||
                    lir_cfg_reference(flow->module, f->values[v->edges[e].arguments[a] - 1].type))
                    return xr_lir_internal_error(d, "Managed Cell handle cannot transfer on an edge",
                        function, block + 1, i + 1, &v->source);
        if (v->op == XR_LIR_RET)
            for (uint32_t c = 0; c < flow->count; ++c)
                if (flow->current[c] != LIR_ARRAY_CELL_EMPTY)
                    return xr_lir_internal_error(d, "Managed Cell owner requires release on each normal exit",
                        function, block + 1, i + 1, &v->source);
        if (v->op == XR_LIR_FAIL_RETURN)
            for (uint32_t c = 0; c < flow->count; ++c)
                if (flow->current[c] != LIR_ARRAY_CELL_EMPTY)
                    return xr_lir_internal_error(d, "Managed Cell owner requires release on each failure exit",
                        function, block + 1, i + 1, &v->source);
        if (v->op == XR_LIR_RETURN_ERROR) {
            for (uint32_t id = 0; id < f->value_count; ++id) {
                if (flow->owners[id] && xr_lir_class_ref_payload(flow->module, f->values[id].type) &&
                    flow->current[flow->owners[id] - 1] != LIR_ARRAY_CELL_EMPTY)
                    return xr_lir_internal_error(d, "Class Cell requires release before returning a business error",
                        function, block + 1, i + 1, &v->source);
                if (xr_lir_late_string_cell(f, &f->values[id]) &&
                    flow->current[flow->owners[id] - 1] != LIR_ARRAY_CELL_EMPTY)
                    return xr_lir_internal_error(d, "String Cell requires release before returning a business error",
                        function, block + 1, i + 1, &v->source);
            }
        }
    }
    return XR_LIR_OK;
}

/* A recovered activation may check its initializer before allocating
 * the Class binding. No loop, join or exceptional edge can enter this
 * straight-line continuation of the activation entry. */
static bool lir_class_cell_entry(const XrLirFunctionData *f, const LirGraph *g, uint32_t block) {
    while (block != g->entry) {
        if (!f->may_suspend || g->offsets[block + 1] - g->offsets[block] != 1) return false;
        uint32_t pred = g->predecessors[g->offsets[block]];
        if (g->rank[pred] >= g->rank[block]) return false;
        const XrLirInstructionView *branch = lir_terminator(f, pred);
        if (branch->op != XR_LIR_FAIL_BR || branch->edges[0].target != block + 1) return false;
        block = pred;
    }
    return true;
}

static XrLirStatus lir_array_cells(const XrLirModule *m, const XrLirFunctionData *f, uint32_t function,
    const LirGraph *g, XrLirDiagnostic *d) {
    uint32_t count = 0;
    for (uint32_t v = 0; v < f->value_count; ++v) {
        bool cell = lir_cfg_cell_value(m, f, &f->values[v]);
        if (!cell && !lir_cfg_reference(m, f->values[v].type)) continue;
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, v + 1);
        if (cell && definition && definition->op == XR_LIR_CELL_NEW) {
            if (xr_lir_class_ref_payload(m, f->values[v].type) &&
                !lir_class_cell_entry(f, g, f->values[v].block - 1))
                return xr_lir_internal_error(d, "Class Cell requires the activation entry or its checked continuation",
                    function, f->values[v].block, 0, &definition->source);
            ++count;
        } else if (lir_cfg_reference(m, f->values[v].type) && definition &&
            (definition->op == XR_LIR_ARRAY_BORROW || definition->op == XR_LIR_MAP_BORROW ||
             definition->op == XR_LIR_SET_BORROW || definition->op == XR_LIR_CLASS_REF_STATE))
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
    LirArrayCellFlow flow = {.module = m, .function = f, .graph = g, .count = count};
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
            definition->op == XR_LIR_SET_BORROW || xr_lir_string_role(m, definition) == XR_LIR_STRING_OP_BORROW_CELL))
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
