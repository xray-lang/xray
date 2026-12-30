/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_slice_verify.inc.c - Logical loans independent of private keeper slots
 */
/* A known root names its value or State slot. STATE_ANY may carry the
 * storage type of its grounded reference. JOIN indexes a list of roots. */
typedef struct LirSliceRoot { uint32_t kind, identity; } LirSliceRoot;
enum { LIR_SLICE_ROOT_LOCAL=1, LIR_SLICE_ROOT_FORMAL, LIR_SLICE_ROOT_STATE,
    LIR_SLICE_ROOT_UNKNOWN, LIR_SLICE_ROOT_STATE_ANY, LIR_SLICE_ROOT_INPUT, LIR_SLICE_ROOT_JOIN };
typedef struct LirSliceChoice { LirSliceRoot first, rest; } LirSliceChoice;
typedef struct LirSliceFlow {
    const XrLirModule *module;
    const XrLirFunctionData *function;
    uint32_t *values, *queue;
    uint8_t *inputs, *scratch, *edge, *queued, *exclusive;
    LirSliceRoot *bindings, *input_roots, *roots, *edge_roots;
    LirSliceChoice *choices;
    uint32_t choice_count, choice_capacity;
    uint32_t *origins; /* The definition that a function or Array value stands for. */
    uint32_t *callable_queue;
    uint8_t *callable_seen;
    size_t count, head, tail, pending;
    bool checked_inputs;
} LirSliceFlow;
static bool lir_slice_extent(uint64_t count, size_t stride) { return stride && count <= SIZE_MAX / stride; }
static void lir_slice_flow_drop(LirSliceFlow *flow) {
    xr_free(flow->values); xr_free(flow->queue); xr_free(flow->inputs);
    xr_free(flow->scratch); xr_free(flow->edge); xr_free(flow->queued); xr_free(flow->exclusive);
    xr_free(flow->bindings); xr_free(flow->input_roots); xr_free(flow->roots); xr_free(flow->edge_roots);
    xr_free(flow->choices);
    xr_free(flow->callable_queue); xr_free(flow->callable_seen); xr_free(flow->origins);
}
static bool lir_slice_value_alias(XrLirOp op) {
    return lir_callable_alias(op) || op == XR_LIR_ARRAY_RETAIN ||
        op == XR_LIR_ARRAY_HOLD || op == XR_LIR_ARRAY_UNHOLD;
}
/* An alias has the origin of its operand, and a block parameter the one that
 * all of its arguments share. Anything else stands for itself. */
static void lir_slice_value_origins(const XrLirModule *m, const XrLirFunctionData *f, uint32_t *origins) {
    for (uint32_t v = 1; v <= f->value_count; ++v) {
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, v);
        XrLirType type = f->values[v - 1].type;
        if (type != XR_LIR_ARRAY && !xr_lir_function_owner_type(m, type)) continue;
        if (definition ? !lir_slice_value_alias(definition->op) : !f->values[v - 1].block) origins[v] = v;
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t b = 0; b < f->block_count; ++b) {
            const XrLirBlockData *block = &f->blocks[b];
            for (uint32_t i = 0; i < block->instruction_count; ++i) {
                const XrLirInstructionView *v = &block->instructions[i].view;
                if (!v->result || !lir_slice_value_alias(v->op) || origins[v->result] == origins[v->operands[0]]) continue;
                origins[v->result] = origins[v->operands[0]];
                changed = true;
            }
            const XrLirInstructionView *term = lir_terminator(f, b);
            for (uint32_t e = 0; e < term->edge_count; ++e) {
                const uint32_t *formals = f->blocks[term->edges[e].target - 1].parameters;
                uint32_t first = xr_lir_edge_parameter_offset(term, e);
                /* The result supplied by an invoke or await has no explicit
                 * operand. A second edge cannot give it a local constructor. */
                if (first && f->values[formals[0] - 1].type == XR_LIR_ARRAY && origins[formals[0]] != formals[0]) {
                    origins[formals[0]] = formals[0];
                    changed = true;
                }
                for (uint32_t a = 0; a < term->edges[e].argument_count; ++a) {
                    uint32_t formal = formals[first + a], origin = origins[term->edges[e].arguments[a]];
                    if (!origin || origins[formal] == origin || origins[formal] == formal) continue;
                    origins[formal] = origins[formal] ? formal : origin;
                    changed = true;
                }
            }
        }
    }
}
/* Only distinct alternatives need a list. Each immutable node holds one
 * concrete root and an older tail. Copies of a loan share the same tail
 * and no loop can introduce a cycle or add an existing root twice. */
static LirSliceRoot lir_slice_next_root(const LirSliceFlow *flow, LirSliceRoot *roots) {
    LirSliceRoot first = *roots;
    if (first.kind == LIR_SLICE_ROOT_JOIN) {
        const LirSliceChoice pair = flow->choices[first.identity];
        *roots = pair.rest;
        return pair.first;
    }
    *roots = (LirSliceRoot){0};
    return first;
}
static bool lir_slice_contains(const LirSliceFlow *flow, LirSliceRoot roots, LirSliceRoot candidate) {
    while (roots.kind) {
        const LirSliceRoot root = lir_slice_next_root(flow, &roots);
        if (root.kind == candidate.kind && root.identity == candidate.identity) return true;
    }
    return false;
}
static bool lir_slice_root_join(LirSliceFlow *flow, LirSliceRoot *into, LirSliceRoot other) {
    if (!other.kind || (into->kind == other.kind && into->identity == other.identity) ||
        into->kind == LIR_SLICE_ROOT_UNKNOWN) return true;
    if (!into->kind || other.kind == LIR_SLICE_ROOT_UNKNOWN) {
        *into = other;
        return true;
    }
    while (other.kind) {
        const LirSliceRoot candidate = lir_slice_next_root(flow, &other);
        if (lir_slice_contains(flow, *into, candidate)) continue;
        if (flow->choice_count == flow->choice_capacity) {
            uint64_t capacity = flow->choice_capacity ? (uint64_t)flow->choice_capacity * 2 : 8;
            if (capacity > UINT32_MAX) capacity = UINT32_MAX;
            if (capacity == flow->choice_count || !lir_slice_extent(capacity, sizeof(*flow->choices))) return false;
            void *grown = xr_realloc(flow->choices, (size_t)capacity * sizeof(*flow->choices));
            if (!grown) return false;
            flow->choices = grown;
            flow->choice_capacity = (uint32_t)capacity;
        }
        flow->choices[flow->choice_count] = (LirSliceChoice){candidate, *into};
        *into = (LirSliceRoot){LIR_SLICE_ROOT_JOIN,flow->choice_count++};
    }
    return true;
}
static XrLirType lir_slice_storage(const LirSliceFlow *flow, LirSliceRoot root) {
    const XrLirModule *m = flow->module;
    switch (root.kind) {
    case LIR_SLICE_ROOT_STATE_ANY:
        return root.identity;
    case LIR_SLICE_ROOT_STATE:
        return root.identity < m->state_layout.slot_count ?
            m->state_layout.slots[root.identity].payload : XR_LIR_TYPE_INVALID;
    case LIR_SLICE_ROOT_FORMAL: {
        const XrLirType type = flow->function->values[root.identity - 1].type;
        if (type == XR_LIR_ARRAY || type == XR_LIR_ARRAY_CELL || type == XR_LIR_ARRAY_REF) return XR_LIR_ARRAY;
        if (type == XR_LIR_STRING || type == XR_LIR_STRING_CELL || type == XR_LIR_STRING_REF) return XR_LIR_STRING;
        return xr_lir_inline_ref_payload(m, type);
    }
    default:
        /* A Slice parameter alone does not tell which storage it borrows. */
        return XR_LIR_TYPE_INVALID;
    }
}
/* A fixed array reference identifies the whole array, including its
 * length. Distinct proven storage types cannot name that same array. */
static bool lir_slice_storage_alias(const LirSliceFlow *flow, LirSliceRoot a, LirSliceRoot b) {
    const XrLirType left = lir_slice_storage(flow, a), right = lir_slice_storage(flow, b);
    if (!left || !right || left == right) return true;
    return !xr_lir_internal_fixed_array_type(flow->module, left) &&
        !xr_lir_internal_fixed_array_type(flow->module, right);
}
static bool lir_slice_single_alias(const LirSliceFlow *flow, LirSliceRoot a, LirSliceRoot b, bool checked_inputs) {
    if (a.kind == LIR_SLICE_ROOT_UNKNOWN || b.kind == LIR_SLICE_ROOT_UNKNOWN) return true;
    if (a.kind == LIR_SLICE_ROOT_LOCAL || b.kind == LIR_SLICE_ROOT_LOCAL)
        return a.kind == b.kind && a.identity == b.identity;
    /* No call lends one place to two of its ref formals. */
    if (a.kind == LIR_SLICE_ROOT_FORMAL && b.kind == LIR_SLICE_ROOT_FORMAL) return a.identity == b.identity;
    /* Completed call obligations separate borrowed inputs from State and
     * other input roots. Actual arguments are substituted at every call. */
    if (checked_inputs && (a.kind == LIR_SLICE_ROOT_INPUT || b.kind == LIR_SLICE_ROOT_INPUT))
        return a.kind == b.kind && a.identity == b.identity;
    if (a.kind == LIR_SLICE_ROOT_STATE && b.kind == LIR_SLICE_ROOT_STATE) return a.identity == b.identity;
    return lir_slice_storage_alias(flow, a, b);
}
static bool lir_slice_root_alias(const LirSliceFlow *flow, LirSliceRoot a, LirSliceRoot b, bool checked_inputs) {
    while (a.kind) {
        const LirSliceRoot left = lir_slice_next_root(flow, &a);
        for (LirSliceRoot rest = b; rest.kind;)
            if (lir_slice_single_alias(flow, left, lir_slice_next_root(flow, &rest), checked_inputs)) return true;
    }
    return false;
}
static bool lir_slice_fixed_ref(const XrLirModule *m, XrLirType type) {
    return type >= XR_LIR_TYPE_COUNT && xr_lir_internal_fixed_array_type(m, xr_lir_inline_ref_payload(m, type));
}
static bool lir_slice_slot_payload(const XrLirModule *m, XrLirType payload) {
    return payload == XR_LIR_ARRAY || payload == XR_LIR_STRING || xr_lir_internal_fixed_array_type(m, payload);
}
static void lir_slice_binding_roots(const XrLirModule *m, const XrLirFunctionData *f, LirSliceRoot *roots) {
    for (uint32_t n = 0; n < f->value_count; ++n) {
        XrLirType type = f->values[n].type;
        if (type != XR_LIR_ARRAY_CELL && type != XR_LIR_ARRAY_REF && type != XR_LIR_STATE_REF &&
            type != XR_LIR_STRING_CELL && type != XR_LIR_STRING_REF && !lir_slice_fixed_ref(m, type)) continue;
        if (type == XR_LIR_STATE_REF && !lir_slice_slot_payload(m, f->values[n].state_reference.payload)) continue;
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, n + 1);
        LirSliceRoot root = type == XR_LIR_STATE_REF ?
            (LirSliceRoot){LIR_SLICE_ROOT_STATE_ANY,f->values[n].state_reference.payload} :
            (LirSliceRoot){LIR_SLICE_ROOT_UNKNOWN,0};
        if (f->values[n].parameter && !f->values[n].block) root = (LirSliceRoot){LIR_SLICE_ROOT_FORMAL,n + 1};
        else if (definition && definition->op == XR_LIR_CELL_NEW) root = (LirSliceRoot){LIR_SLICE_ROOT_LOCAL,n + 1};
        else if (definition && (definition->op == XR_LIR_STATE_REFERENCE || definition->op == XR_LIR_STATE_CONSTRUCT))
            root = (LirSliceRoot){LIR_SLICE_ROOT_STATE,(uint32_t)definition->bits};
        else if (definition) {
            uint32_t role = xr_lir_string_role(m, definition);
            if ((definition->op == XR_LIR_ARRAY_BORROW || definition->op == XR_LIR_VALUE_REF_STATE ||
                 role == XR_LIR_STRING_OP_BORROW_CELL ||
                 role == XR_LIR_STRING_OP_BORROW_STATE) && roots[definition->operands[0]].kind)
                root = roots[definition->operands[0]];
        }
        roots[n + 1] = root;
    }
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
    uint32_t callback = lir_known_call_target(f, call);
    XrLirSliceFunctionFact target;
    return callback && xr_lir_internal_slice_function_fact(m, callback, &target) == XR_LIR_OK && target.available;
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

static XrLirStatus lir_slice_frontier(const XrLirModule *m, const XrLirFunctionData *f,
    uint32_t function, XrLirDiagnostic *d) {
    XrLirStatus buffer_scope = lir_buffer_scope_uses(m, f, function, d);
    if (buffer_scope != XR_LIR_OK) return buffer_scope;
    bool signature = xr_lir_internal_slice_type(m, f->result);
    if (lir_exclusive_window(m, f->result)) return XR_LIR_UNSUPPORTED;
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
    XrLirSliceFunctionFact contract = {0};
    bool checked = xr_lir_internal_slice_function_fact(m, function, &contract) == XR_LIR_OK && contract.available;
    if (signature && (!checked || f->kind == XR_LIR_FUNCTION_EXTERNAL ||
        (xr_lir_internal_slice_type(m, f->result) && contract.result_parameter == UINT32_MAX))) {
        xr_lir_internal_error(d, "Slice parameters and returns require a checked caller loan", function, 0, 0, NULL);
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
            XrLirSliceIntrinsic role;
            bool admitted = v->op == XR_LIR_CALL_INTRINSIC &&
                xr_lir_slice_intrinsic_view(m, v->intrinsic, &role) == XR_LIR_OK;
            if (v->op == XR_LIR_RET && checked && xr_lir_internal_slice_type(m, f->result)) admitted = true;
            admitted |= v->op == XR_LIR_STRING_DECODE;
            if (v->op == XR_LIR_CALL || v->op == XR_LIR_INVOKE) {
                XrLirSliceFunctionFact callee;
                admitted = xr_lir_internal_slice_function_fact(m, v->callee, &callee) == XR_LIR_OK && callee.available &&
                    (!xr_lir_internal_slice_type(m, v->type) || callee.result_parameter < v->operand_count);
            }
            if (slice && !admitted && !lir_buffer_scoped_indirect(m, f, v)) {
                xr_lir_internal_error(d, "Slice use requires a closed readonly loan operation", function, b + 1, i + 1, &v->source);
                if (d) d->status = XR_LIR_UNSUPPORTED;
                return XR_LIR_UNSUPPORTED;
            }
        }
    }
    return XR_LIR_OK;
}
static bool lir_slice_flow_create(const XrLirModule *m, const XrLirFunctionData *f, LirSliceFlow *flow) {
    if (!lir_slice_extent((uint64_t)f->value_count + 1, sizeof(*flow->values))) return false;
    size_t values = (size_t)f->value_count + 1;
    flow->values = xr_calloc(values, sizeof(*flow->values));
    if (!flow->values) return false;
    for (uint32_t n = 0; n < f->value_count; ++n)
        if (xr_lir_internal_slice_type(m, f->values[n].type)) flow->values[n + 1] = (uint32_t)++flow->count;
    if (!flow->count) return true;
    for (uint32_t n = 0; n < f->value_count; ++n) {
        if (!lir_exclusive_window(m, f->values[n].type)) continue;
        if (!flow->exclusive) flow->exclusive = xr_calloc(flow->count, 1);
        if (!flow->exclusive) return false;
        flow->exclusive[flow->values[n + 1] - 1] = 1;
    }
    flow->origins = xr_calloc(values, sizeof(*flow->origins));
    flow->callable_queue = xr_malloc(values * sizeof(*flow->callable_queue));
    flow->callable_seen = xr_calloc(values, 1);
    if (!flow->origins || !flow->callable_queue || !flow->callable_seen) return false;
    lir_slice_value_origins(m, f, flow->origins);
    if (!lir_slice_extent(f->block_count, flow->count) ||
        !lir_slice_extent(f->block_count, sizeof(*flow->queue))) return false;
    flow->inputs = xr_calloc(f->block_count, flow->count);
    flow->scratch = xr_malloc(flow->count); flow->edge = xr_malloc(flow->count);
    flow->queued = xr_calloc(f->block_count, 1);
    flow->queue = xr_malloc((size_t)f->block_count * sizeof(*flow->queue));
    if (!lir_slice_extent(values, sizeof(*flow->bindings)) ||
        !lir_slice_extent((uint64_t)f->block_count * flow->count, sizeof(*flow->input_roots)) ||
        !lir_slice_extent(flow->count, sizeof(*flow->roots))) return false;
    flow->bindings = xr_calloc(values, sizeof(*flow->bindings));
    flow->input_roots = xr_calloc((size_t)f->block_count * flow->count, sizeof(*flow->input_roots));
    flow->roots = xr_malloc(flow->count * sizeof(*flow->roots));
    flow->edge_roots = xr_malloc(flow->count * sizeof(*flow->edge_roots));
    if (flow->bindings) lir_slice_binding_roots(m, f, flow->bindings);
    return flow->inputs && flow->scratch && flow->edge && flow->queued && flow->queue &&
        flow->bindings && flow->input_roots && flow->roots && flow->edge_roots;
}
static void lir_slice_enqueue(LirSliceFlow *flow, uint32_t block, uint32_t blocks) {
    if (flow->queued[block]) return;
    flow->queue[flow->tail] = block; flow->tail = (flow->tail + 1) % blocks;
    ++flow->pending; flow->queued[block] = 1;
}
static bool lir_slice_write_conflict(const LirSliceFlow *flow, LirSliceRoot root) {
    for (size_t n = 0; n < flow->count; ++n)
        if ((flow->scratch[n] & 2u) && lir_slice_root_alias(flow, flow->roots[n], root, flow->checked_inputs)) return true;
    return false;
}
static bool lir_slice_callable_frontier(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *v, const LirSliceFlow *flow) {
    if (v->op != XR_LIR_CALL && v->op != XR_LIR_CALL_INDIRECT && v->op != XR_LIR_INVOKE_INDIRECT) return false;
    bool has_live_slice = false;
    for (size_t n = 0; n < flow->count; ++n) has_live_slice |= (flow->scratch[n] & 2u) != 0;
    if (!has_live_slice) return false;
    if (v->op == XR_LIR_CALL_INDIRECT || v->op == XR_LIR_INVOKE_INDIRECT) return true;
    for (uint32_t a = 0; a < v->operand_count; ++a) {
        XrLirCallableType signature;
        if (xr_lir_callable_type_view(m, f->values[v->operands[a] - 1].type, &signature) == XR_LIR_OK) return true;
    }
    return false;
}
static bool lir_slice_call_conflict(const XrLirModule *m, const XrLirInstructionView *v, const LirSliceFlow *flow) {
    /* A ref formal receives exclusive access even if the module WRITE set
     * is empty. Check the actual root before consulting that summary. */
    const XrLirFunctionData *target = &m->functions[v->callee - 1];
    for (uint32_t p = 0; p < target->parameter_count; ++p)
        if (lir_slice_fixed_ref(m, target->parameter_types[p]) &&
            (p >= v->operand_count || lir_slice_write_conflict(flow, flow->bindings[v->operands[p]]))) return true;
    if (m->functions[v->callee - 1].kind == XR_LIR_FUNCTION_EXTERNAL) {
        XrLirExternKind kind = m->functions[v->callee - 1].extern_kind;
        if (kind == XR_LIR_EXTERN_NATIVE || kind == XR_LIR_EXTERN_OVERFLOW_CHECK) return false;
    }
    XrLirSliceFunctionFact callee; XrLirSliceFactsView facts;
    if (xr_lir_internal_slice_function_fact(m, v->callee, &callee) != XR_LIR_OK || !callee.available ||
        xr_lir_slice_facts_view(m->slice_facts, &facts) != XR_LIR_OK) {
        /* No summary is not an empty WRITE set, including a zero-arg call. */
        return lir_slice_write_conflict(flow, (LirSliceRoot){LIR_SLICE_ROOT_UNKNOWN,0});
    }
    for (size_t n = 0; n < callee.write.count; ++n) {
        XrLirSliceEffect term = facts.terms[callee.write.first + n];
        LirSliceRoot root = {LIR_SLICE_ROOT_UNKNOWN,0};
        /* No window here names the field of an object by its binding. */
        if (term.kind == XR_LIR_SLICE_EFFECT_FIELD) continue;
        if (term.kind == XR_LIR_SLICE_EFFECT_SLOT) root = (LirSliceRoot){LIR_SLICE_ROOT_STATE,term.identity};
        else if (term.kind == XR_LIR_SLICE_EFFECT_PARAMETER || term.kind == XR_LIR_SLICE_EFFECT_CAPTURE) {
            if (term.identity >= v->operand_count) return true;
            uint32_t actual = v->operands[term.identity], slice = flow->values[actual];
            root = slice ? flow->roots[slice - 1] : flow->bindings[actual];
            if (!root.kind) root = (LirSliceRoot){LIR_SLICE_ROOT_UNKNOWN,0};
        }
        if (lir_slice_write_conflict(flow, root)) return true;
    }
    return false;
}
#include "xlir_slice_callable.inc.c"
static bool lir_slice_instruction_conflict(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *v, const LirSliceFlow *flow) {
    if (v->op == XR_LIR_INVOKE || (v->op == XR_LIR_CALL && m->slice_facts))
        return lir_slice_call_conflict(m, v, flow);
    if (v->op == XR_LIR_CALL || v->op == XR_LIR_CALL_INDIRECT || v->op == XR_LIR_INVOKE_INDIRECT ||
        v->op == XR_LIR_FUNCTION_REF) {
        for (uint32_t a = 0; a < v->operand_count; ++a) {
            uint32_t value = v->operands[a];
            LirSliceRoot root = f->values[value - 1].type == XR_LIR_STATE ?
                (LirSliceRoot){LIR_SLICE_ROOT_STATE_ANY,0} : flow->bindings[value];
            if (lir_slice_write_conflict(flow, root)) return true;
        }
        return false;
    }
    if (v->op == XR_LIR_STATE_CONSTRUCT || v->op == XR_LIR_STATE_INITIALIZE) {
        LirSliceRoot root = {LIR_SLICE_ROOT_STATE,(uint32_t)v->bits};
        XrLirType payload = m->state_layout.slots[v->bits].payload;
        return lir_slice_slot_payload(m, payload) && lir_slice_write_conflict(flow, root);
    }
    if (v->op == XR_LIR_CELL_NEW && lir_slice_fixed_ref(m, v->type))
        return lir_slice_write_conflict(flow, flow->bindings[v->result]);
    bool write = v->op == XR_LIR_CELL_WRITE || v->op == XR_LIR_CELL_TAKE || v->op == XR_LIR_ARRAY_REF_WRITE ||
        v->op == XR_LIR_ARRAY_CUT || v->op == XR_LIR_VALUE_CELL_DROP ||
        (v->op == XR_LIR_FIXED_ARRAY_UPDATE && v->type == XR_LIR_UNIT) ||
        v->op == XR_LIR_ARRAY_CELL_DROP || v->op == XR_LIR_STRING_CELL_DROP ||
        v->op == XR_LIR_STATE_WRITE || v->op == XR_LIR_STATE_PUBLISH;
    const XrLirArrayIntrinsic *array = v->op == XR_LIR_CALL_INTRINSIC ? xr_lir_internal_array_intrinsic(m, v->intrinsic) : NULL;
    write |= array && xr_lir_array_binding_update(array->operation);
    uint32_t string = xr_lir_string_role(m, v);
    write |= string == XR_LIR_STRING_OP_APPEND_CELL || string == XR_LIR_STRING_OP_APPEND_STATE ||
        string == XR_LIR_STRING_OP_APPEND_REF || string == XR_LIR_STRING_OP_WRITE_REF;
    return write && v->operand_count && lir_slice_write_conflict(flow, flow->bindings[v->operands[0]]);
}
static XrLirStatus lir_slice_block(const XrLirModule *m, const XrLirFunctionData *f,
    uint32_t function, uint32_t b, LirSliceFlow *flow, bool check, XrLirDiagnostic *d) {
    memcpy(flow->scratch, flow->inputs + (size_t)b * flow->count, flow->count);
    memcpy(flow->roots, flow->input_roots + (size_t)b * flow->count, flow->count * sizeof(*flow->roots));
    const XrLirBlockData *block = &f->blocks[b];
    for (uint32_t i = 0; i < block->instruction_count; ++i) {
        const XrLirInstructionView *v = &block->instructions[i].view;
        if (v->op == XR_LIR_SLICE_CLEANUP) {
            flow->scratch[flow->values[(uint32_t)v->bits] - 1] = 1;
            continue;
        }
        bool callable_checked = check && lir_slice_callable_frontier(m, f, v, flow);
        LirSliceCallableCheck callable = callable_checked ? lir_slice_callable_check(m, f, function, v, flow) : LIR_SLICE_CALLABLE_SAFE;
        if (callable_checked && callable == LIR_SLICE_CALLABLE_UNKNOWN) {
            const char *message = v->op == XR_LIR_CALL_INDIRECT ?
                "indirect call with a live Slice requires captured binding effect facts" :
                "callable arguments with a live Slice require captured binding effect facts";
            xr_lir_internal_error(d, message, function, b + 1, i + 1, &v->source);
            if (d) d->status = XR_LIR_UNSUPPORTED;
            return XR_LIR_UNSUPPORTED;
        }
        if (check && (callable == LIR_SLICE_CALLABLE_CONFLICT ||
            (!callable_checked && lir_slice_instruction_conflict(m, f, v, flow))))
            return xr_lir_internal_error(d, "Array binding write conflicts with a live readonly Slice loan", function, b + 1, i + 1, &v->source);
        if (check && flow->exclusive)
            for (uint32_t a = 0; a < v->operand_count; ++a) {
                LirSliceRoot binding = flow->bindings[v->operands[a]];
                if (!binding.kind) continue;
                for (size_t row = 0; row < flow->count; ++row)
                    if (flow->exclusive[row] && (flow->scratch[row] & 2) &&
                        lir_slice_root_alias(flow, binding, flow->roots[row], flow->checked_inputs))
                        return xr_lir_internal_error(d, "owner access conflicts with a live exclusive view",
                            function, b + 1, i + 1, &v->source);
            }
        if (check && flow->exclusive && (v->op == XR_LIR_CALL || v->op == XR_LIR_INVOKE))
            for (uint32_t a = 0; a < v->operand_count; ++a) {
                uint32_t left = flow->values[v->operands[a]];
                if (!left) continue;
                for (uint32_t q = a + 1; q < v->operand_count; ++q) {
                    uint32_t right = flow->values[v->operands[q]];
                    if (right && (flow->exclusive[left - 1] || flow->exclusive[right - 1]) &&
                        lir_slice_root_alias(flow, flow->roots[left - 1], flow->roots[right - 1], flow->checked_inputs))
                        return xr_lir_internal_error(d, "exclusive view arguments overlap",
                            function, b + 1, i + 1, &v->source);
                }
            }
        for (uint32_t a = 0; check && a < v->operand_count; ++a) {
            uint32_t row = flow->values[v->operands[a]];
            if (row && flow->scratch[row - 1] != 2)
                return xr_lir_internal_error(d, "Slice use is outside its live loan", function, b + 1, i + 1, &v->source);
        }
        if (v->op == XR_LIR_CALL && v->result && flow->values[v->result]) {
            XrLirSliceFunctionFact callee;
            if (xr_lir_internal_slice_function_fact(m, v->callee, &callee) != XR_LIR_OK ||
                !callee.available || callee.result_parameter >= v->operand_count) return XR_LIR_UNSUPPORTED;
            uint32_t source = flow->values[v->operands[callee.result_parameter]];
            if (!source) return XR_LIR_VERIFY_ERROR;
            uint32_t row = flow->values[v->result] - 1;
            flow->scratch[row] = 2; flow->roots[row] = flow->roots[source - 1];
        }
        if (check && v->op == XR_LIR_RET && v->operand_count && flow->values[v->operands[0]]) {
            XrLirSliceFunctionFact own;
            uint32_t row = flow->values[v->operands[0]] - 1;
            if (xr_lir_internal_slice_function_fact(m, function, &own) != XR_LIR_OK || !own.available ||
                own.result_parameter >= f->parameter_count || flow->roots[row].kind != LIR_SLICE_ROOT_INPUT ||
                flow->roots[row].identity != f->parameters[own.result_parameter])
                return xr_lir_internal_error(d, "Slice return is not the verified borrowed input origin", function, b + 1, i + 1, &v->source);
        }
        XrLirSliceIntrinsic role;
        if (v->op != XR_LIR_CALL_INTRINSIC || xr_lir_slice_intrinsic_view(m, v->intrinsic, &role) != XR_LIR_OK) continue;
        if (role.operation == XR_LIR_SLICE_OP_MUT_NEW && check) {
            uint32_t input = v->operands[0];
            LirSliceRoot binding = flow->bindings[input];
            if ((role.binding_type == XR_LIR_ARRAY_REF ? binding.kind != LIR_SLICE_ROOT_FORMAL :
                    binding.kind != LIR_SLICE_ROOT_LOCAL || binding.identity != input) ||
                f->values[input - 1].array_element != role.element ||
                (!role.part && lir_slice_write_conflict(flow, binding)))
                return xr_lir_internal_error(d, "exclusive view requires an unborrowed Array of the same element type",
                    function, b + 1, i + 1, &v->source);
        }
        if (v->result && flow->values[v->result]) {
            uint32_t row = flow->values[v->result] - 1;
            flow->scratch[row] = 2;
            uint32_t input = v->operands[0];
            if (role.operation == XR_LIR_SLICE_OP_MUT_MOVE) flow->scratch[flow->values[input] - 1] = 1;
            if (role.operation == XR_LIR_SLICE_OP_BUFFER_MUT_NEW || role.operation == XR_LIR_SLICE_OP_BUFFER_NEW ||
                role.binding_type == XR_LIR_STRING || role.binding_type == XR_LIR_ARRAY)
                flow->roots[row] = (LirSliceRoot){LIR_SLICE_ROOT_LOCAL,input};
            /* The Cell gives the part back, so no binding here stands for it. */
            else if (role.part) flow->roots[row] = (LirSliceRoot){LIR_SLICE_ROOT_LOCAL,v->result};
            else if (role.operation != XR_LIR_SLICE_OP_NEW && role.operation != XR_LIR_SLICE_OP_MUT_NEW)
                flow->roots[row] = flow->roots[flow->values[input] - 1];
            else flow->roots[row] = flow->bindings[input];
        }
    }
    const XrLirInstructionView *term = lir_terminator(f, b);
    for (uint32_t e = 0; check && e < term->edge_count; ++e)
        for (uint32_t a = 0; a < term->edges[e].argument_count; ++a) {
            uint32_t row = flow->values[term->edges[e].arguments[a]];
            if (row && flow->scratch[row - 1] != 2)
                return xr_lir_internal_error(d, "selected edge requires a live Slice source", function, b + 1, block->instruction_count, &term->source);
        }
    return XR_LIR_OK;
}
static bool lir_slice_successors(const XrLirFunctionData *f, uint32_t b, LirSliceFlow *flow) {
    const XrLirInstructionView *term = lir_terminator(f, b);
    for (uint32_t e = 0; e < term->edge_count; ++e) {
        const XrLirEdgeView *edge = &term->edges[e];
        const XrLirBlockData *target = &f->blocks[edge->target - 1];
        memcpy(flow->edge, flow->scratch, flow->count);
        memcpy(flow->edge_roots, flow->roots, flow->count * sizeof(*flow->edge_roots));
        uint32_t offset = xr_lir_edge_parameter_offset(term, e);
        for (uint32_t a = 0; a < edge->argument_count; ++a) {
            uint32_t row = flow->values[target->parameters[a + offset]];
            if (row) {
                flow->edge[row - 1] = flow->scratch[flow->values[edge->arguments[a]] - 1];
                flow->edge_roots[row - 1] = flow->roots[flow->values[edge->arguments[a]] - 1];
            }
        }
        uint8_t *input = flow->inputs + (size_t)(edge->target - 1) * flow->count;
        LirSliceRoot *roots = flow->input_roots + (size_t)(edge->target - 1) * flow->count;
        bool changed = false;
        for (size_t n = 0; n < flow->count; ++n) {
            uint8_t joined = input[n] | flow->edge[n];
            changed |= joined != input[n]; input[n] = joined;
            const LirSliceRoot before = roots[n];
            if (!lir_slice_root_join(flow, &roots[n], flow->edge_roots[n])) return false;
            changed |= before.kind != roots[n].kind || before.identity != roots[n].identity;
        }
        if (changed) lir_slice_enqueue(flow, edge->target - 1, f->block_count);
    }
    return true;
}
static XrLirStatus lir_slice_function(const XrLirModule *m, const XrLirFunctionData *f,
    uint32_t function, XrLirDiagnostic *d) {
    XrLirStatus status = lir_slice_frontier(m, f, function, d);
    if (status != XR_LIR_OK || f->kind == XR_LIR_FUNCTION_EXTERNAL) return status;
    bool needed = false;
    for (uint32_t n = 0; n < f->value_count; ++n) needed |= xr_lir_internal_slice_type(m, f->values[n].type);
    if (!needed) return XR_LIR_OK;
    LirSliceFlow flow = {.module=m, .function=f};
    if (!lir_slice_flow_create(m, f, &flow)) { lir_slice_flow_drop(&flow); return XR_LIR_OUT_OF_MEMORY; }
    XrLirSliceFunctionFact contract;
    flow.checked_inputs = xr_lir_internal_slice_function_fact(m, function, &contract) == XR_LIR_OK && contract.available;
    memset(flow.inputs + (size_t)(f->entry - 1) * flow.count, 1, flow.count);
    for (uint32_t p = 0; p < f->parameter_count; ++p) {
        uint32_t value = f->parameters[p], row = flow.values[value];
        if (!row) continue;
        flow.inputs[(size_t)(f->entry - 1) * flow.count + row - 1] = 2;
        flow.input_roots[(size_t)(f->entry - 1) * flow.count + row - 1] = (LirSliceRoot){LIR_SLICE_ROOT_INPUT,value};
    }
    lir_slice_enqueue(&flow, f->entry - 1, f->block_count);
    while (flow.pending) {
        uint32_t b = flow.queue[flow.head]; flow.head = (flow.head + 1) % f->block_count;
        --flow.pending; flow.queued[b] = 0;
        (void)lir_slice_block(m, f, function, b, &flow, false, NULL);
        if (!lir_slice_successors(f, b, &flow)) {
            status = XR_LIR_OUT_OF_MEMORY;
            break;
        }
    }
    for (uint32_t b = 0; b < f->block_count && status == XR_LIR_OK; ++b)
        status = lir_slice_block(m, f, function, b, &flow, true, d);
    lir_slice_flow_drop(&flow);
    return status;
}
