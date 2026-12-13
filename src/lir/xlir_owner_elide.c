/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_owner_elide.c - One reference for a copy and the owner it outlives
 *
 * KEY CONCEPT:
 *   Verified LIR retires every owner exactly once inside its defining block,
 *   through a drop, a return, an owned String append or an edge. An incoming
 *   parameter stays valid until its call returns. A retain and its source each
 *   have one known end. When the earlier end is a plain drop, the later owner
 *   can carry the source's reference instead of a fresh one. Every other
 *   operand borrows, so substituting the source for the copy only lengthens
 *   borrows the source already covers. Only identity-free owners qualify:
 *   their bindings mutate in place only when they hold the single reference,
 *   and the source still counts one while the shared copy is in use.
 *   A copy that a consuming use retires first may also take the source's
 *   reference when the source's only later event is its own plain drop: the
 *   source is dead from that use on, so nothing can observe the sharing.
 *   A String copy of a borrowed sum field takes the field itself when the sum
 *   is only released afterwards: the read becomes a SUM_TAKE, the copy and
 *   its retain disappear, and the sum's release skips the emptied field.
 */
#include "xlir_owner_elide.h"
#include "xlir_array.h"
#include "xlir_internal.h"
#include "xlir_rebuild_internal.h"
#include "xlir_string.h"
#include "base/xchecks.h"
#include "base/xmalloc.h"

/* An incoming parameter stays valid until its call returns; a sum field read
 * only while its sum is owned, so a copy of one never shares its reference. */
enum { ELIDE_PARAMETER = 1, ELIDE_FIELD = 2 };
/* An owner passed through a status split may have only its plain drop
 * left on each edge. Each uniquely entered parameter has one predecessor
 * value. A join or a cycle without a proven drop blocks the optimization. */
typedef struct {
    uint32_t incoming, child[2], last, alias;
    uint8_t edges, pending;
    bool drop, read_only, blocked, omit;
} ElideFlow;
typedef struct {
    const XrLirModule *input;
    XrLirFunction function;
    XrLirFunctionView view;
    size_t *first;     // flat offset of each one-based block's instructions
    uint8_t *omit;     // flat instructions the projection removes
    uint8_t *borrowed; // ELIDE_PARAMETER or ELIDE_FIELD borrows, never their own owners
    uint32_t *root;    // the value whose reference an elided copy shares
    uint32_t *end;     // one-based ordinal of an owner's consuming instruction
    uint32_t *sum;     // the root sum an ELIDE_FIELD borrow reads from
    uint32_t *read_at; // one-based ordinal of an ELIDE_FIELD borrow's SUM_GET
    ElideFlow *flow;
    uint32_t *work;
    uint8_t *reach;     // blocks still reachable after an eliminated retain
    uint8_t *take;     // flat SUM_GET instructions the projection turns into SUM_TAKE
} Elide;

static void *elide_storage(uint64_t count, size_t size) {
    return count && count <= SIZE_MAX / size ? xr_calloc((size_t)count, size) : NULL;
}
static void elide_end(void *context) {
    Elide *c = context;
    xr_free(c->first); xr_free(c->omit); xr_free(c->borrowed);
    xr_free(c->root); xr_free(c->end);
    xr_free(c->flow); xr_free(c->work); xr_free(c->reach);
    xr_free(c->sum); xr_free(c->read_at); xr_free(c->take);
    *c = (Elide){0};
}
static XrLirInstructionView elide_view(const Elide *c, XrLirBlock block, uint32_t ordinal) {
    XrLirInstructionView view;
    xr_lir_instruction_view(c->input, block, ordinal, &view);
    return view;
}

static XrLirStatus elide_allocate(Elide *c) {
    uint64_t values = (uint64_t)c->view.value_count + 1;
    c->first = elide_storage((uint64_t)c->view.block_count + 1, sizeof(*c->first));
    c->borrowed = elide_storage(values, sizeof(*c->borrowed));
    c->root = elide_storage(values, sizeof(*c->root));
    c->end = elide_storage(values, sizeof(*c->end));
    c->sum = elide_storage(values, sizeof(*c->sum));
    c->read_at = elide_storage(values, sizeof(*c->read_at));
    if (!c->first || !c->borrowed || !c->root || !c->end || !c->sum || !c->read_at) return XR_LIR_OUT_OF_MEMORY;
    uint64_t total = 0;
    for (uint32_t b = 1; b <= c->view.block_count; ++b) {
        XrLirBlockView view;
        xr_lir_block_view(c->input, (XrLirBlock){c->input, c->function.id, b}, &view);
        // A truncated offset is never read: the storage below fails first.
        c->first[b] = (size_t)total;
        total += view.instruction_count;
        for (uint32_t n = 0; n < view.instruction_count; ++n) {
            XrLirInstructionView v;
            xr_lir_instruction_view(c->input, (XrLirBlock){c->input, c->function.id, b}, n, &v);
            if (v.op == XR_LIR_SUM_GET && v.result && xr_lir_block_owner_type(c->input, v.type)) {
                uint32_t sum = v.operands[0];
                c->borrowed[v.result] = ELIDE_FIELD;
                c->sum[v.result] = c->borrowed[sum] == ELIDE_FIELD ? c->sum[sum] : sum;
                c->read_at[v.result] = n + 1;
            }
        }
    }
    XR_DCHECK(total >= c->view.block_count, "every verified block ends in a terminator");
    c->omit = elide_storage(total, sizeof(*c->omit));
    c->take = elide_storage(total, sizeof(*c->take));
    if (!c->omit || !c->take) return XR_LIR_OUT_OF_MEMORY;
    for (uint32_t v = 1; v <= c->view.value_count; ++v) c->root[v] = v;
    for (uint32_t p = 0; p < c->view.parameter_count; ++p) c->borrowed[c->view.parameters[p]] = ELIDE_PARAMETER;
    return XR_LIR_OK;
}

/* The release paired with an elidable retain, or no operation. */
static XrLirOp elide_release(const Elide *c, const XrLirInstructionView *v) {
    XrLirOp release = v->op == XR_LIR_STRING_RETAIN ? XR_LIR_STRING_DROP :
        v->op == XR_LIR_ARRAY_RETAIN ? XR_LIR_ARRAY_DROP : v->op == XR_LIR_MAP_RETAIN ? XR_LIR_MAP_DROP :
        XR_LIR_OP_INVALID;
    if (release == XR_LIR_OP_INVALID || !v->result || v->operand_count != 1) return XR_LIR_OP_INVALID;
    XrLirArrayShape shape = {0};
    if (v->type == XR_LIR_ARRAY && xr_lir_array_shape_view(c->input,
            (XrLirValue){c->input, c->function.id, v->result}, &shape) != XR_LIR_OK) return XR_LIR_OP_INVALID;
    return xr_lir_identity_free_owner(v->type, shape.element) ? release : XR_LIR_OP_INVALID;
}
/* A direct CALL whose callee formal at ordinal a takes the operand's reference,
 * or a SUM_NEW or SUM_WIDEN that moves the owner operand into its payload. */
static bool elide_consumes(const XrLirModule *m, XrLirFunction function, const XrLirInstructionView *v, uint32_t a) {
    if (v->op == XR_LIR_SUM_NEW || v->op == XR_LIR_SUM_WIDEN) {
        XrLirType type = XR_LIR_TYPE_INVALID;
        return xr_lir_value_type(m, (XrLirValue){m, function.id, v->operands[a]}, &type) == XR_LIR_OK &&
            xr_lir_block_owner_type(m, type);
    }
    if (v->op != XR_LIR_CALL) return false;
    XrLirFunctionView callee;
    if (xr_lir_function_view(m, (XrLirFunction){m, v->callee}, &callee) != XR_LIR_OK) return false;
    return xr_lir_function_consumes(&callee, a);
}
/* No kept instruction in [from, to) of this block reads an owner sharing root. */
static bool elide_unread(const Elide *c, XrLirBlock block, uint32_t from, uint32_t to, uint32_t root) {
    const uint8_t *omit = c->omit + c->first[block.id];
    for (uint32_t n = from; n < to; ++n) {
        if (omit[n]) continue;
        XrLirInstructionView v = elide_view(c, block, n);
        for (uint32_t a = 0; a < v.operand_count; ++a)
            if (c->root[v.operands[a]] == root) return false;
        for (uint32_t e = 0; e < v.edge_count; ++e)
            for (uint32_t a = 0; a < v.edges[e].argument_count; ++a)
                if (c->root[v.edges[e].arguments[a]] == root) return false;
    }
    return true;
}
/* No kept instruction in [from, to) of this block reads sum or a borrow from
 * it other than field, the borrow a take turns into an owner. */
static bool elide_sum_unread(const Elide *c, XrLirBlock block, uint32_t from, uint32_t to,
    uint32_t sum, uint32_t field) {
    const uint8_t *omit = c->omit + c->first[block.id];
    for (uint32_t n = from; n < to; ++n) {
        if (omit[n]) continue;
        XrLirInstructionView v = elide_view(c, block, n);
        for (uint32_t a = 0; a < v.operand_count; ++a) {
            uint32_t id = v.operands[a];
            if (id == sum || (id != field && c->borrowed[id] == ELIDE_FIELD && c->sum[id] == sum)) return false;
        }
    }
    return true;
}
/* A String copy of a borrowed field takes the field out of its sum when the
 * sum's only later event is its own plain drop, nothing reads the sum or
 * another borrow from it from the field read on, and the field borrow itself
 * is not read from the copy's end on. The field read then owns the reference
 * the copy would have retained, and the copy shares it. */
static void elide_take(Elide *c, XrLirBlock block, uint32_t last, uint32_t n, uint32_t copy, uint32_t field) {
    uint32_t read = c->read_at[field], sum = c->sum[field];
    if (!read || read > n || !sum || c->borrowed[sum]) return;
    XrLirInstructionView get = elide_view(c, block, read - 1);
    if (get.op != XR_LIR_SUM_GET || get.result != field || get.operands[0] != sum) return;
    uint32_t sum_end = c->end[sum], copy_end = c->end[copy];
    if (sum_end <= n + 1 || sum_end >= last || elide_view(c, block, sum_end - 1).op != XR_LIR_VALUE_DROP) return;
    XR_DCHECK(copy_end > n + 1 && copy_end <= last, "verified owners retire after their copy inside the block");
    if (!elide_sum_unread(c, block, read, sum_end - 1, sum, field) ||
        !elide_unread(c, block, copy_end - 1, last, field)) return;
    c->take[c->first[block.id] + read - 1] = 1;
    c->omit[c->first[block.id] + n] = 1;
    c->borrowed[field] = 0;
    c->root[copy] = field;
    c->end[field] = copy_end;
}
static bool elide_retires(XrLirOp op) {
    return op == XR_LIR_STRING_DROP || op == XR_LIR_ARRAY_DROP || op == XR_LIR_MAP_DROP ||
        op == XR_LIR_SET_DROP || op == XR_LIR_VALUE_DROP;
}

/* Values never outlive their block as owners, so ends recorded here are only
 * read for this block's retains; scalar entries are recorded but never read.
 * Retains are visited in order, so each operand's root is already final. */
static void elide_block(Elide *c, uint32_t id) {
    XrLirBlock block = {c->input, c->function.id, id};
    XrLirBlockView view;
    xr_lir_block_view(c->input, block, &view);
    uint32_t last = view.instruction_count;
    XR_DCHECK(last > 0, "verified blocks end in a terminator");
    for (uint32_t n = 0; n < last; ++n) {
        XrLirInstructionView v = elide_view(c, block, n);
        if (elide_retires(v.op) || v.op == XR_LIR_ARRAY_HOLD || v.op == XR_LIR_ARRAY_UNHOLD ||
            v.op == XR_LIR_STRING_HOLD || v.op == XR_LIR_STRING_UNHOLD || xr_lir_string_role(c->input, &v) == XR_LIR_STRING_OP_APPEND_OWNED ||
            (v.op == XR_LIR_RET && v.operand_count))
            c->end[v.operands[0]] = n + 1;
        for (uint32_t a = 0; a < v.operand_count; ++a)
            if (elide_consumes(c->input, c->function, &v, a)) c->end[v.operands[a]] = n + 1;
        for (uint32_t e = 0; e < v.edge_count; ++e)
            for (uint32_t a = 0; a < v.edges[e].argument_count; ++a)
                c->end[v.edges[e].arguments[a]] = n + 1;
    }
    uint8_t *omit = c->omit + c->first[id];
    for (uint32_t n = 0; n + 1 < last; ++n) {
        XrLirInstructionView v = elide_view(c, block, n);
        XrLirOp release = elide_release(c, &v);
        if (release == XR_LIR_OP_INVALID) continue;
        uint32_t copy = v.result, source = c->root[v.operands[0]];
        if (c->borrowed[source] == ELIDE_FIELD) {
            if (v.op == XR_LIR_STRING_RETAIN) elide_take(c, block, last, n, copy, source);
            continue;
        }
        uint32_t copy_end = c->end[copy];
        uint32_t source_end = c->borrowed[source] ? UINT32_MAX : c->end[source];
        XR_DCHECK(copy_end > n + 1 && copy_end <= last && source_end > n + 1,
            "verified owners retire after their copy inside the block");
        uint32_t earlier = copy_end < source_end ? copy_end : source_end;
        // An owner leaving through the terminator while the other is still
        // live needs its own reference; both leaving there need two.
        if (earlier >= last) continue;
        if (elide_view(c, block, earlier - 1).op != release) {
            /* A read of a snapshot can finish before the original is held
             * for writing, even when the snapshot drop is scheduled later.
             * The hold must see the sole owner in that case. */
            if (earlier == source_end && copy_end < last &&
                elide_view(c, block, source_end - 1).op == XR_LIR_ARRAY_HOLD &&
                elide_view(c, block, copy_end - 1).op == release &&
                elide_unread(c, block, source_end - 1, copy_end - 1, copy)) {
                omit[n] = omit[copy_end - 1] = 1;
                c->root[copy] = source;
                continue;
            }
            // The copy is consumed first. Share only when the source is never
            // read again before its own plain drop, which then disappears.
            if (earlier != copy_end || source_end >= last ||
                elide_view(c, block, source_end - 1).op != release ||
                !elide_unread(c, block, copy_end - 1, source_end - 1, source)) continue;
            omit[n] = omit[source_end - 1] = 1;
            c->root[copy] = source;
            c->end[source] = copy_end;
            continue;
        }
        omit[n] = omit[earlier - 1] = 1;
        c->root[copy] = source;
        if (earlier == source_end) c->end[source] = copy_end;
    }
}

/* The local pass above cannot see a release beyond FAIL_BR. Analyze
 * forwarded owners backwards from their drops. No parameter with a
 * read, a second incoming value, or an implicit edge result can disappear.
 * The queue processes each value once, without following arbitrary paths. */
static void elide_flow_build(Elide *c, const XrLirFunctionData *f) {
    for (uint32_t v = 1; v <= f->value_count; ++v) {
        c->flow[v].read_only = true;
        if (c->root[v] != v) c->flow[c->root[v]].blocked = c->flow[v].blocked = true;
        if (c->borrowed[v] || f->values[v - 1].held) c->flow[v].blocked = true;
    }
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        for (uint32_t i = 0; i < block->instruction_count; ++i) {
            const XrLirInstructionView *op = &block->instructions[i].view;
            for (uint32_t a = 0; a < op->operand_count; ++a) {
                ElideFlow *value = &c->flow[op->operands[a]];
                if (op->op == XR_LIR_STRING_DROP || op->op == XR_LIR_ARRAY_DROP || op->op == XR_LIR_MAP_DROP)
                    value->drop = true;
                else {
                    value->last = i + 1;
                    if (op->op != XR_LIR_PRINT && op->op != XR_LIR_STRING_LEN && op->op != XR_LIR_STRING_BYTE_LEN)
                        value->read_only = false;
                }
            }
            for (uint32_t e = 0; e < op->edge_count; ++e) {
                const XrLirEdgeView *edge = &op->edges[e];
                const XrLirBlockData *next = &f->blocks[edge->target - 1];
                uint32_t offset = xr_lir_edge_parameter_offset(op, e);
                for (uint32_t p = 0; p < offset; ++p) c->flow[next->parameters[p]].blocked = true;
                for (uint32_t a = 0; a < edge->argument_count; ++a) {
                    uint32_t source = edge->arguments[a], parameter = next->parameters[offset + a];
                    XrLirType type = f->values[source - 1].type;
                    if (type != XR_LIR_STRING && type != XR_LIR_ARRAY && type != XR_LIR_MAP_STRING_I64) continue;
                    ElideFlow *from = &c->flow[source], *to = &c->flow[parameter];
                    if (to->incoming || edge->target == f->entry ||
                        (op->op != XR_LIR_FAIL_BR && op->op != XR_LIR_BR)) to->blocked = true;
                    to->incoming = source;
                    if (from->edges == 2) from->blocked = true;
                    else from->child[from->edges++] = parameter;
                    from->pending = from->edges;
                }
            }
        }
    }
    uint32_t count = 0;
    for (uint32_t v = 1; v <= f->value_count; ++v) {
        ElideFlow *use = &c->flow[v];
        if (use->drop && !use->last && !use->blocked) c->work[count++] = v;
    }
    while (count) {
        uint32_t parent = c->flow[c->work[--count]].incoming;
        if (!parent) continue;
        ElideFlow *use = &c->flow[parent];
        if (!use->blocked && !--use->pending && !use->last) c->work[count++] = parent;
    }
}

static bool elide_flow_dead(const ElideFlow *flow) {
    return !flow->blocked && flow->edges && !flow->pending && !flow->omit;
}
static void elide_flow_remove(Elide *c, uint32_t value) {
    uint32_t count = 0;
    c->work[count++] = value;
    while (count) {
        ElideFlow *flow = &c->flow[c->work[--count]];
        for (uint32_t a = 0; a < flow->edges; ++a) {
            uint32_t parameter = flow->child[a];
            c->flow[parameter].omit = true;
            c->work[count++] = parameter;
        }
    }
}
/* A copy made just to borrow an argument to a call or scalar Array read
 * may use the original success parameter. Both owners must reach the
 * operation, the original survives it and only releases follow for the copy.
 * Consuming formals never borrow. */
static bool elide_read_argument(Elide *c, const XrLirFunctionData *f, const ElideFlow *old, const ElideFlow *made) {
    if (old->edges != 2 || made->edges != 1) return false;
    uint32_t source = old->child[0], copy = made->child[0];
    const ElideFlow *owner = &c->flow[source];
    ElideFlow *argument = &c->flow[copy];
    uint32_t block = f->values[copy - 1].block;
    if (!block || f->values[source - 1].block != block || owner->blocked || owner->last || owner->edges != 2 ||
        owner->omit || !argument->last || !elide_flow_dead(argument)) return false;
    const XrLirBlockData *next = &f->blocks[block - 1];
    if (next->instruction_count - argument->last != 2 ||
        next->instructions[next->instruction_count - 1].view.op != XR_LIR_FAIL_BR) return false;
    for (uint32_t i = 0; i < argument->last; ++i) {
        const XrLirInstructionView *op = &next->instructions[i].view;
        for (uint32_t a = 0; a < op->operand_count; ++a) {
            if (op->operands[a] != copy) continue;
            if (i + 1 != argument->last || op->operand_count > f->value_count) return false;
            if (op->op == XR_LIR_CALL && !elide_consumes(c->input, c->function, op, a)) continue;
            const XrLirArrayIntrinsic *array = op->op == XR_LIR_CALL_INTRINSIC ?
                xr_lir_internal_array_intrinsic(c->input, op->intrinsic) : NULL;
            if (a || !array || array->operation != XR_LIR_ARRAY_OP_GET) return false;
        }
    }
    argument->alias = source;
    return true;
}

static XrLirStatus elide_flow(Elide *c) {
    const XrLirFunctionData *f = &c->input->functions[c->function.id - 1];
    if (!f->may_cancel || f->has_cleanups || f->cleanup_owner || f->block_count < 2) return XR_LIR_OK;
    bool changed = false;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        for (uint32_t i = 0; i + 1 < block->instruction_count; ++i) {
            const XrLirInstructionView *op = &block->instructions[i].view;
            size_t at = c->first[b + 1] + i;
            if (c->omit[at] || (op->op != XR_LIR_STRING_RETAIN && op->op != XR_LIR_ARRAY_RETAIN &&
                !(op->op == XR_LIR_MAP_RETAIN && op->type == XR_LIR_MAP_STRING_I64))) continue;
            bool landed = block->instructions[i + 1].view.op == XR_LIR_FAIL_STATUS;
            if (landed && (i + 3 != block->instruction_count || block->instructions[i + 2].view.op != XR_LIR_FAIL_BR))
                continue;
            if (op->op == XR_LIR_ARRAY_RETAIN && !xr_lir_array_holdable(f->values[op->result - 1].array_element))
                continue;
            if (!c->flow) {
                uint64_t count = (uint64_t)f->value_count + 1;
                c->flow = elide_storage(count, sizeof(*c->flow));
                c->work = elide_storage(count > f->block_count ? count : f->block_count, sizeof(*c->work));
                if (!c->flow || !c->work) return XR_LIR_OUT_OF_MEMORY;
                elide_flow_build(c, f);
            }
            uint32_t source = op->operands[0], copy = op->result;
            ElideFlow *old = &c->flow[source], *made = &c->flow[copy];
            if (old->blocked || made->blocked) continue;
            /* Hand over the original owner after its final read, or borrow
             * it for a local observation with no escaping copy. */
            if (old->last == i + 1 && elide_flow_dead(old)) elide_flow_remove(c, source);
            else if (old->edges && made->read_only && elide_flow_dead(made)) elide_flow_remove(c, copy);
            else if (landed && elide_read_argument(c, f, old, made)) elide_flow_remove(c, copy);
            else continue;
            c->omit[at] = 1;
            /* No reference was acquired. The removed operation therefore
             * has no physical failure, but every surviving retain still
             * owns its original status point and both transfers. */
            if (landed) {
                c->omit[at + 1] = c->omit[at + 2] = 1;
                changed = true;
            }
        }
    }
    if (changed) {
        c->reach = elide_storage((uint64_t)f->block_count + 1, sizeof(*c->reach));
        if (!c->reach) return XR_LIR_OUT_OF_MEMORY;
        uint32_t count = 0;
        c->work[count++] = f->entry;
        c->reach[f->entry] = 1;
        while (count) {
            uint32_t b = c->work[--count];
            const XrLirBlockData *block = &f->blocks[b - 1];
            uint32_t at = block->instruction_count - 1;
            const XrLirInstructionView *term = &block->instructions[at].view;
            uint32_t edges = c->omit[c->first[b] + at] ? 1u : term->edge_count;
            for (uint32_t e = 0; e < edges; ++e) {
                uint32_t next = term->edges[e].target;
                if (c->reach[next]) continue;
                c->reach[next] = 1;
                c->work[count++] = next;
            }
        }
    }
    return XR_LIR_OK;
}
static bool elide_omit_parameter(void *context, uint32_t parameter) {
    const Elide *c = context;
    return c->flow && c->flow[parameter].omit;
}

static XrLirStatus elide_begin(void *context, const XrLirModule *input, XrLirFunction function) {
    Elide *c = context;
    XR_DCHECK(!c->first && !c->omit, "the preceding function released its scratch");
    c->input = input;
    c->function = function;
    xr_lir_function_view(input, function, &c->view);
    XrLirStatus status = elide_allocate(c);
    if (status != XR_LIR_OK) return status;
    for (uint32_t b = 1; b <= c->view.block_count; ++b) elide_block(c, b);
    return elide_flow(c);
}
static bool elide_keep(void *context, uint32_t block) {
    const Elide *c = context;
    return !c->reach || c->reach[block];
}
static void elide_project(void *context, uint32_t block, uint32_t ordinal,
    XrLirInstructionView *v) {
    const Elide *c = context;
    XR_DCHECK(block && block <= c->view.block_count, "projection visits verified blocks");
    if (c->omit[c->first[block] + ordinal] && v->op == XR_LIR_FAIL_BR) {
        v->op = XR_LIR_BR;
        v->operand_count = 0;
        v->edge_count = 1;
    } else if (c->omit[c->first[block] + ordinal] ||
        (elide_retires(v->op) && elide_omit_parameter(context, v->operands[0])))
        v->op = XR_LIR_OP_INVALID;
    else if (c->take[c->first[block] + ordinal]) v->op = XR_LIR_SUM_TAKE;
    else if ((v->op == XR_LIR_CALL || v->op == XR_LIR_CALL_INTRINSIC) && c->flow &&
        v->operand_count <= c->view.value_count) {
        for (uint32_t a = 0; a < v->operand_count; ++a) {
            uint32_t alias = c->flow[v->operands[a]].alias;
            c->work[a] = alias ? alias : v->operands[a];
        }
        if (v->operand_count) v->operands = c->work;
    }
}

XR_FUNC XrLirStatus xr_lir_owner_elide(const XrLirModule *input, XrLirModule **output) {
    Elide c = {0};
    const XrLirCopyPlan plan = {&c, elide_begin, elide_keep, elide_project, elide_end, NULL, NULL, NULL, elide_omit_parameter};
    return xr_lir_internal_copy(input, output, &plan);
}
