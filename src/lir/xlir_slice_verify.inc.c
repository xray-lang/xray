/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_slice_verify.inc.c - Where a Slice may stand and how long it lives
 *
 * KEY CONCEPT:
 *   The checked program decides which loans may overlap. Here every Slice has
 *   one definition, one end on each path and no use after that end.
 */
typedef struct LirSliceFlow {
    uint32_t *values, *queue; /* The one-based row of a value, or zero for anything but a Slice. */
    uint8_t *inputs, *scratch, *edge, *queued;
    size_t count, head, tail, pending;
} LirSliceFlow;
enum { LIR_SLICE_ENDED = 1, LIR_SLICE_LIVE = 2 };
static bool lir_slice_extent(uint64_t count, size_t stride) { return stride && count <= SIZE_MAX / stride; }
static void lir_slice_flow_drop(LirSliceFlow *flow) {
    xr_free(flow->values); xr_free(flow->queue); xr_free(flow->inputs);
    xr_free(flow->scratch); xr_free(flow->edge); xr_free(flow->queued);
}
static bool lir_exclusive_window(const XrLirModule *m, XrLirType type) {
    return xr_lir_internal_slice_type(m, type) && m->types[type - XR_LIR_TYPE_COUNT].shape.count == 1;
}

static bool lir_buffer_scoped_indirect(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *call) {
    if ((call->op != XR_LIR_CALL_INDIRECT && call->op != XR_LIR_INVOKE_INDIRECT) ||
        call->operand_count != 2 || call->type != XR_LIR_UNIT)
        return false;
    const XrLirInstructionView *begin = xr_lir_internal_value_definition(f, call->operands[1]);
    XrLirSliceIntrinsic role;
    if (!begin || begin->op != XR_LIR_CALL_INTRINSIC ||
        xr_lir_slice_intrinsic_view(m, begin->intrinsic, &role) != XR_LIR_OK ||
        role.operation != XR_LIR_SLICE_OP_BUFFER_MUT_NEW) return false;
    return lir_known_call_target(f, call) != 0;
}

static XrLirStatus lir_buffer_scope_uses(const XrLirModule *m, const XrLirFunctionData *f,
    uint32_t function, XrLirDiagnostic *diagnostic) {
    enum { BUFFER_SCOPE = 1, BUFFER_CALL = 2, BUFFER_END = 4 };
    uint8_t *uses = NULL;
    for (uint32_t i = 0; i < f->value_count; ++i) {
        if (!lir_exclusive_window(m, f->values[i].type)) continue;
        const uint32_t v = i + 1;
        const XrLirInstructionView *producer = xr_lir_internal_value_definition(f, v);
        XrLirSliceIntrinsic role;
        if (!producer || producer->op != XR_LIR_CALL_INTRINSIC ||
            xr_lir_slice_intrinsic_view(m, producer->intrinsic, &role) != XR_LIR_OK ||
            role.operation != XR_LIR_SLICE_OP_BUFFER_MUT_NEW) continue;
        if (!uses) uses = xr_calloc((size_t)f->value_count + 1, 1);
        if (!uses) return XR_LIR_OUT_OF_MEMORY;
        uses[v] = BUFFER_SCOPE;
    }
    if (!uses) return XR_LIR_OK;
    XrLirStatus status = XR_LIR_OK;
    for (uint32_t b = 0; b < f->block_count && status == XR_LIR_OK; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        for (uint32_t i = 0; i < block->instruction_count && status == XR_LIR_OK; ++i) {
            const XrLirInstructionView *op = &block->instructions[i].view;
            if (op->op == XR_LIR_SLICE_CLEANUP && op->bits <= f->value_count && uses[op->bits]) uses[op->bits] |= BUFFER_END;
            for (uint32_t a = 0; a < op->operand_count && status == XR_LIR_OK; ++a) {
                uint8_t *use = &uses[op->operands[a]];
                if (!*use) continue;
                if (a == 1 && !(*use & BUFFER_CALL) && lir_buffer_scoped_indirect(m, f, op)) *use |= BUFFER_CALL;
                else status = xr_lir_internal_error(diagnostic, "Buffer loan escaped its callback",
                    function, b + 1, i + 1, &op->source);
            }
            for (uint32_t e = 0; e < op->edge_count && status == XR_LIR_OK; ++e)
                for (uint32_t a = 0; a < op->edges[e].argument_count && status == XR_LIR_OK; ++a)
                    if (uses[op->edges[e].arguments[a]])
                        status = xr_lir_internal_error(diagnostic, "Buffer loan crossed an edge as a value",
                            function, b + 1, i + 1, &op->source);
        }
    }
    for (uint32_t i = 0; i < f->value_count && status == XR_LIR_OK; ++i)
        if (uses[i + 1] && uses[i + 1] != (BUFFER_SCOPE | BUFFER_CALL | BUFFER_END))
            status = xr_lir_internal_error(diagnostic, "Buffer loan requires one callback and an end",
                function, 0, 0, NULL);
    xr_free(uses);
    return status;
}

static bool lir_slice_admitted(const XrLirModule *m, const XrLirFunctionData *f, const XrLirInstructionView *v) {
    XrLirSliceIntrinsic role;
    switch (v->op) {
    case XR_LIR_CALL_INTRINSIC: return xr_lir_slice_intrinsic_view(m, v->intrinsic, &role) == XR_LIR_OK;
    case XR_LIR_RET: return xr_lir_internal_slice_type(m, f->result);
    case XR_LIR_STRING_DECODE: return true;
    case XR_LIR_CALL: case XR_LIR_INVOKE: case XR_LIR_CALL_INDIRECT: case XR_LIR_INVOKE_INDIRECT:
        return !xr_lir_internal_slice_type(m, v->type) || xr_lir_internal_call_lender(m, f, v) != UINT32_MAX;
    default: return false;
    }
}
static XrLirStatus lir_slice_frontier(const XrLirModule *m, const XrLirFunctionData *f,
    uint32_t function, XrLirDiagnostic *d) {
    XrLirStatus buffer_scope = lir_buffer_scope_uses(m, f, function, d);
    if (buffer_scope != XR_LIR_OK) return buffer_scope;
    bool signature = xr_lir_internal_slice_type(m, f->result);
    if (lir_exclusive_window(m, f->result) ||
        (signature && f->result_lender <= f->closure.capture_count)) return XR_LIR_UNSUPPORTED;
    for (uint32_t n = 0; n < f->value_count; ++n) {
        const XrLirValueData *value = &f->values[n];
        if (value->parameter && lir_exclusive_window(m, value->type) &&
            (value->block || value->instruction < f->closure.capture_count)) return XR_LIR_UNSUPPORTED;
    }
    for (uint32_t p = 0; p < f->parameter_count; ++p) {
        XrLirType type = f->parameter_types[p];
        if (lir_exclusive_window(m, type) && m->types[type - XR_LIR_TYPE_COUNT].shape.element == XR_LIR_I64) {
            xr_lir_internal_error(d, "MutSlice<i64> requires a local Array loan", function, 0, 0, NULL);
            if (d) d->status = XR_LIR_UNSUPPORTED;
            return XR_LIR_UNSUPPORTED;
        }
        signature |= xr_lir_internal_slice_type(m, type);
    }
    if (signature && f->kind == XR_LIR_FUNCTION_EXTERNAL) {
        xr_lir_internal_error(d, "an external function cannot take or return a Slice", function, 0, 0, NULL);
        if (d) d->status = XR_LIR_UNSUPPORTED;
        return XR_LIR_UNSUPPORTED;
    }
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        for (uint32_t i = 0; i < block->instruction_count; ++i) {
            const XrLirInstructionView *v = &block->instructions[i].view;
            bool slice = xr_lir_internal_slice_type(m, v->type);
            for (uint32_t a = 0; a < v->operand_count; ++a)
                slice |= xr_lir_internal_slice_type(m, f->values[v->operands[a] - 1].type);
            if (slice && !lir_slice_admitted(m, f, v)) {
                xr_lir_internal_error(d, "this operation cannot take or give a Slice", function, b + 1, i + 1, &v->source);
                if (d) d->status = XR_LIR_UNSUPPORTED;
                return XR_LIR_UNSUPPORTED;
            }
        }
    }
    return XR_LIR_OK;
}
static bool lir_slice_flow_create(const XrLirModule *m, const XrLirFunctionData *f, LirSliceFlow *flow) {
    if (!lir_slice_extent((uint64_t)f->value_count + 1, sizeof(*flow->values))) return false;
    flow->values = xr_calloc((size_t)f->value_count + 1, sizeof(*flow->values));
    if (!flow->values) return false;
    for (uint32_t n = 0; n < f->value_count; ++n)
        if (xr_lir_internal_slice_type(m, f->values[n].type)) flow->values[n + 1] = (uint32_t)++flow->count;
    if (!flow->count) return true;
    if (!lir_slice_extent(f->block_count, flow->count) ||
        !lir_slice_extent(f->block_count, sizeof(*flow->queue))) return false;
    flow->inputs = xr_calloc(f->block_count, flow->count);
    flow->scratch = xr_malloc(flow->count); flow->edge = xr_malloc(flow->count);
    flow->queued = xr_calloc(f->block_count, 1);
    flow->queue = xr_malloc((size_t)f->block_count * sizeof(*flow->queue));
    return flow->inputs && flow->scratch && flow->edge && flow->queued && flow->queue;
}
static void lir_slice_enqueue(LirSliceFlow *flow, uint32_t block, uint32_t blocks) {
    if (flow->queued[block]) return;
    flow->queue[flow->tail] = block; flow->tail = (flow->tail + 1) % blocks;
    ++flow->pending; flow->queued[block] = 1;
}
static XrLirStatus lir_slice_block(const XrLirModule *m, const XrLirFunctionData *f,
    uint32_t function, uint32_t b, LirSliceFlow *flow, bool check, XrLirDiagnostic *d) {
    memcpy(flow->scratch, flow->inputs + (size_t)b * flow->count, flow->count);
    const XrLirBlockData *block = &f->blocks[b];
    for (uint32_t i = 0; i < block->instruction_count; ++i) {
        const XrLirInstructionView *v = &block->instructions[i].view;
        if (v->op == XR_LIR_SLICE_CLEANUP) {
            flow->scratch[flow->values[(uint32_t)v->bits] - 1] = LIR_SLICE_ENDED;
            continue;
        }
        for (uint32_t a = 0; check && a < v->operand_count; ++a) {
            const uint32_t row = flow->values[v->operands[a]];
            if (row && flow->scratch[row - 1] != LIR_SLICE_LIVE)
                return xr_lir_internal_error(d, "Slice use is outside its live loan", function, b + 1, i + 1, &v->source);
        }
        XrLirSliceIntrinsic role;
        if (v->op == XR_LIR_CALL_INTRINSIC && xr_lir_slice_intrinsic_view(m, v->intrinsic, &role) == XR_LIR_OK &&
            role.operation == XR_LIR_SLICE_OP_MUT_MOVE)
            flow->scratch[flow->values[v->operands[0]] - 1] = LIR_SLICE_ENDED;
        if (v->result && flow->values[v->result]) flow->scratch[flow->values[v->result] - 1] = LIR_SLICE_LIVE;
    }
    const XrLirInstructionView *term = lir_terminator(f, b);
    for (uint32_t e = 0; check && e < term->edge_count; ++e)
        for (uint32_t a = 0; a < term->edges[e].argument_count; ++a) {
            const uint32_t row = flow->values[term->edges[e].arguments[a]];
            if (row && flow->scratch[row - 1] != LIR_SLICE_LIVE)
                return xr_lir_internal_error(d, "selected edge requires a live Slice source", function, b + 1, block->instruction_count, &term->source);
        }
    return XR_LIR_OK;
}
static void lir_slice_successors(const XrLirFunctionData *f, uint32_t b, LirSliceFlow *flow) {
    const XrLirInstructionView *term = lir_terminator(f, b);
    for (uint32_t e = 0; e < term->edge_count; ++e) {
        const XrLirEdgeView *edge = &term->edges[e];
        const XrLirBlockData *target = &f->blocks[edge->target - 1];
        memcpy(flow->edge, flow->scratch, flow->count);
        const uint32_t offset = xr_lir_edge_parameter_offset(term, e);
        /* The first formal of the edge that an Invoke leaves by is its result. */
        const uint32_t given = offset ? flow->values[target->parameters[0]] : 0;
        if (given) flow->edge[given - 1] = LIR_SLICE_LIVE;
        for (uint32_t a = 0; a < edge->argument_count; ++a) {
            const uint32_t row = flow->values[target->parameters[a + offset]];
            if (row) flow->edge[row - 1] = flow->scratch[flow->values[edge->arguments[a]] - 1];
        }
        uint8_t *input = flow->inputs + (size_t)(edge->target - 1) * flow->count;
        bool changed = false;
        for (size_t n = 0; n < flow->count; ++n) {
            const uint8_t joined = input[n] | flow->edge[n];
            changed |= joined != input[n]; input[n] = joined;
        }
        if (changed) lir_slice_enqueue(flow, edge->target - 1, f->block_count);
    }
}
static XrLirStatus lir_slice_function(const XrLirModule *m, const XrLirFunctionData *f,
    uint32_t function, XrLirDiagnostic *d) {
    XrLirStatus status = lir_slice_frontier(m, f, function, d);
    if (status != XR_LIR_OK || f->kind == XR_LIR_FUNCTION_EXTERNAL) return status;
    LirSliceFlow flow = {0};
    const bool created = lir_slice_flow_create(m, f, &flow);
    if (!created || !flow.count) { lir_slice_flow_drop(&flow); return created ? XR_LIR_OK : XR_LIR_OUT_OF_MEMORY; }
    uint8_t *entry = flow.inputs + (size_t)(f->entry - 1) * flow.count;
    memset(entry, LIR_SLICE_ENDED, flow.count);
    for (uint32_t p = 0; p < f->parameter_count; ++p) {
        const uint32_t row = flow.values[f->parameters[p]];
        if (row) entry[row - 1] = LIR_SLICE_LIVE;
    }
    lir_slice_enqueue(&flow, f->entry - 1, f->block_count);
    while (flow.pending) {
        const uint32_t b = flow.queue[flow.head]; flow.head = (flow.head + 1) % f->block_count;
        --flow.pending; flow.queued[b] = 0;
        (void)lir_slice_block(m, f, function, b, &flow, false, NULL);
        lir_slice_successors(f, b, &flow);
    }
    for (uint32_t b = 0; b < f->block_count && status == XR_LIR_OK; ++b)
        status = lir_slice_block(m, f, function, b, &flow, true, d);
    lir_slice_flow_drop(&flow);
    return status;
}
