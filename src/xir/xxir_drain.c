/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_drain.c - Loops that only end when a channel is closed
 */
#include "xxir_drain.h"
#include "xxir_constraint_proof.h"
#include "xxir_instruction_flow.h"
#include "xxir_operand_roles.h"
#include "../base/xchecks.h"
#include "../types/xty_copy_control.h"
#include <string.h>

#define DRAIN_NESTED 64u

/* One function while it is read. The tables are allocated for the first
 * receive in the module and then used again. */
typedef struct DrainBody {
    const XrXirModule *module;
    const XrXirCompileContext *context;
    const XrXirFunction *function;
    XrCompileRequestControl *control;
    XrXirStatus status;
    uint8_t *loop;      /* For each block: whether it is in the loop around a receive. */
    uint8_t *reached;   /* For each block: a mark, or what is known where it starts. */
    uint64_t *holds;
    size_t words;
    uint32_t *next;    /* Type queue links, indexed by node offset plus one. */
    XrXirType sender;
    uint32_t channel;   /* The value of the CHANNEL_NEW. */
} DrainBody;

typedef struct DrainStorage {
    uint32_t blocks;
    uint8_t *loop, *reached;
} DrainStorage;

static void drain_storage_free(DrainStorage *storage) {
    xr_compile_resources_free(storage->loop);
    xr_compile_resources_free(storage->reached);
    *storage = (DrainStorage){0};
}

static XrXirStatus drain_open(const XrXirCompileContext *context, DrainStorage *storage, DrainBody *body,
    const XrXirFunction *function) {
    XrXirStatus status = XR_XIR_OK;
    if (storage->blocks < function->block_count) {
        drain_storage_free(storage);
        storage->loop = xir_compile_calloc(context, function->block_count, 1, &status);
        storage->reached = xir_compile_calloc(context, function->block_count, 1, &status);
        if (status != XR_XIR_OK) return status;
        storage->blocks = function->block_count;
    }
    body->context = context;
    body->function = function;
    body->loop = storage->loop;
    body->reached = storage->reached;
    body->channel = UINT32_MAX;
    body->status = XR_XIR_OK;
    return XR_XIR_OK;
}

static bool drain_poll(DrainBody *body) {
    if (body->status == XR_XIR_OK) body->status = xir_type_copy_poll(body->control);
    return body->status == XR_XIR_OK;
}
static const XrXirInstruction *drain_maker(const XrXirFunction *function, uint32_t value) {
    return value < function->parameter_count ? NULL : &function->instructions[value - function->parameter_count];
}
static uint32_t drain_operand(const XrXirFunction *function, const XrXirInstruction *op, uint32_t a) {
    return xr_xir_op_uses_operand_table(op->op) ? function->operands[op->args[0] + a] : op->args[a];
}
static const XrXirInstruction *drain_end(const XrXirFunction *function, uint32_t block) {
    return &function->instructions[function->blocks[block].first + function->blocks[block].count - 1];
}
/* The variable or the value around the part that VALUE names. */
static uint32_t drain_root(const XrXirFunction *function, uint32_t value) {
    while (xr_xir_place_is_projection(xr_xir_place_kind(function, value))) value = drain_maker(function, value)->args[0];
    return value;
}

/* Marks the smallest loop around BLOCK. Blocks stand in the order of the
 * source, so the jump back to the head of a loop comes from BLOCK or later. */
static bool drain_loop(DrainBody *body, uint32_t block) {
    const XrXirFunction *function = body->function;
    for (uint32_t limit = block + 1; drain_poll(body);) {
        uint32_t head = UINT32_MAX;
        for (uint32_t b = block; b < function->block_count; ++b) {
            const XrXirInstruction *end = drain_end(function, b);
            for (uint32_t e = 0; e < xr_xir_op_shapes[end->op].edges; ++e)
                if (end->targets[e] < limit && (head == UINT32_MAX || end->targets[e] > head)) head = end->targets[e];
        }
        if (head == UINT32_MAX) return false;
        limit = head;
        memset(body->loop, 0, function->block_count);
        for (bool changed = true; changed;) {
            changed = false;
            for (uint32_t b = function->block_count; b-- > 0;) {
                const XrXirInstruction *end = drain_end(function, b);
                for (uint32_t e = 0; !body->loop[b] && e < xr_xir_op_shapes[end->op].edges; ++e)
                    if (end->targets[e] == head ? b >= head : body->loop[end->targets[e]]) body->loop[b] = changed = true;
            }
            body->loop[head] = true;
        }
        /* A way in beside the head makes this no loop of its own. */
        if (body->loop[block] && (!head || !body->loop[0])) return true;
    }
    return false;
}

/* Whether from BLOCK on the function can only end with an error or a panic. */
static bool drain_fails(DrainBody *body, uint32_t block) {
    const XrXirFunction *function = body->function;
    memset(body->reached, 0, function->block_count);
    body->reached[block] = 1;
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t b = 0; b < function->block_count; ++b) {
            if (body->reached[b] != 1) continue;
            const XrXirInstruction *end = drain_end(function, b);
            if (end->op == XR_XIR_RETURN || body->loop[b]) return false;
            body->reached[b] = 2;
            for (uint32_t e = 0; e < xr_xir_op_shapes[end->op].edges; ++e)
                if (!body->reached[end->targets[e]]) body->reached[end->targets[e]] = changed = true;
        }
    }
    return true;
}

/* Whether VALUE only says which kind of answer the receive RECEIVED gave. */
static bool drain_asks(const XrXirFunction *function, uint32_t value, uint32_t received, uint32_t depth) {
    const XrXirInstruction *op = drain_maker(function, value);
    if (value == received) return true;
    if (!op || depth == DRAIN_NESTED) return false;
    switch (op->op) {
    case XR_XIR_COPY: case XR_XIR_ENUM_TAG:
        return drain_asks(function, op->args[0], received, depth + 1);
    case XR_XIR_EQ_INT: case XR_XIR_EQUAL: {
        bool asks = false;
        for (uint32_t a = 0; a < 2; ++a) {
            const XrXirInstruction *side = drain_maker(function, op->args[a]);
            if (side && (side->op == XR_XIR_CONST_INT || side->op == XR_XIR_CONST_BOOL)) continue;
            if (!drain_asks(function, op->args[a], received, depth + 1)) return false;
            asks = true;
        }
        return asks;
    }
    default: return false;
    }
}

/* Whether the receive at INSTRUCTION is in a loop that only the end of the
 * channel ends. A way out that only leads to an error or a panic of the
 * function is no plan to end it. */
static bool drain_receives_all(DrainBody *body, uint32_t instruction) {
    const XrXirFunction *function = body->function;
    uint32_t block = 0;
    while (instruction - function->blocks[block].first >= function->blocks[block].count) ++block;
    if (!drain_loop(body, block)) return false;
    bool ends = false;
    for (uint32_t b = 0; b < function->block_count; ++b) {
        if (!body->loop[b]) continue;
        const XrXirInstruction *end = drain_end(function, b);
        for (uint32_t e = 0; e < xr_xir_op_shapes[end->op].edges; ++e) {
            if (body->loop[end->targets[e]]) continue;
            /* `while (true)` has no way out at its head. */
            const XrXirInstruction *condition = end->op == XR_XIR_BRANCH ? drain_maker(function, end->args[0]) : NULL;
            if (condition && condition->op == XR_XIR_CONST_BOOL && (condition->immediate != 0) == (e == 1)) continue;
            if (end->op == XR_XIR_BRANCH && drain_asks(function, end->args[0], function->parameter_count + instruction, 0)) ends = true;
            else if (!drain_fails(body, end->targets[e])) return false;
        }
    }
    return ends;
}

/* The receiver need only be a possible source. Closing an endpoint needs
 * proof that its name still denotes the same channel or the same value. */
typedef enum DrainTrace { DRAIN_RECEIVER, DRAIN_CHANNEL, DRAIN_ALIAS } DrainTrace;

/* A write can affect a read in another block only if control can get
 * from the write to that read. A later write in the same block needs a
 * back edge. The loop search has finished with MARKS at this point. */
static bool drain_reaches_read(const XrXirFunction *function, uint8_t *marks, uint32_t write, uint32_t read) {
    uint32_t from = 0, to = 0;
    while (write - function->blocks[from].first >= function->blocks[from].count) ++from;
    while (read - function->blocks[to].first >= function->blocks[to].count) ++to;
    if (from == to && write < read) return true;
    memset(marks, 0, function->block_count);
    marks[from] = 1;
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t b = 0; b < function->block_count; ++b) {
            if (marks[b] != 1) continue;
            marks[b] = 2;
            uint32_t targets[3];
            for (uint32_t n = xr_xir_block_successors(function, b, targets); n-- > 0;) {
                if (targets[n] == to) return true;
                if (!marks[targets[n]]) marks[targets[n]] = changed = true;
            }
        }
    }
    return false;
}

static uint32_t drain_only_value(const XrXirFunction *function, uint32_t variable, DrainTrace trace,
    uint32_t read, uint8_t *marks) {
    const XrXirInstruction *made = drain_maker(function, variable);
    uint32_t value = made->op == XR_XIR_LOCAL_NEW ? made->args[0] : UINT32_MAX;
    for (uint32_t i = 0; i < function->instruction_count; ++i) {
        const XrXirInstruction *op = &function->instructions[i];
        if (op->op != XR_XIR_PLACE_WRITE && op->op != XR_XIR_PLACE_INIT &&
            !(op->op == XR_XIR_PLACE_BORROW && trace != DRAIN_RECEIVER)) continue;
        if (drain_root(function, op->args[0]) != variable) continue;
        if (marks && read != variable && !drain_reaches_read(function, marks, i, read - function->parameter_count)) continue;
        if (op->op == XR_XIR_PLACE_BORROW || value != UINT32_MAX || op->args[0] != variable) return UINT32_MAX;
        value = op->args[1];
    }
    return value;
}

/* Both fields of CHANNEL_NEW name the same channel. The fields of a tuple
 * returned by a call need not be aliases, even if both are senders. */
static uint32_t drain_origin(const XrXirFunction *function, uint32_t value, DrainTrace trace, uint8_t *marks) {
    for (uint32_t steps = 0; steps < DRAIN_NESTED && value != UINT32_MAX; ++steps) {
        const XrXirInstruction *op = drain_maker(function, value);
        if (!op || op->op == XR_XIR_CHANNEL_NEW) return value;
        if (op->op == XR_XIR_PLACE_READ || op->op == XR_XIR_PLACE_TAKE || xr_xir_op_is_binding(op->op)) {
            const uint32_t variable = xr_xir_op_is_binding(op->op) ? value : op->args[0];
            if (xr_xir_place_kind(function, variable) != XR_XIR_PLACE_LOCAL) break;
            value = drain_only_value(function, variable, trace, value, marks);
        } else if (op->op == XR_XIR_COPY || op->op == XR_XIR_OWNED_RETAIN || op->op == XR_XIR_VALUE_TAKE ||
            (op->op == XR_XIR_TUPLE_FIELD && trace != DRAIN_ALIAS)) value = op->args[0];
        else return trace == DRAIN_ALIAS ? value : UINT32_MAX;
    }
    return UINT32_MAX;
}

/* A callback can hide a sender behind a type parameter. Traverse shared
 * components once per query, stopping at object identity boundaries. */
static bool drain_component(DrainBody *body, XrXirType type, uint32_t *tail) {
    if (type == body->sender) return true;
    if (xr_xir_type_is_parameter(type)) {
        const uint32_t f = (uint32_t)(body->function - body->module->functions);
        const XrXirProofContext proof = {body->module, {XR_XIR_CONTEXT_FUNCTION, f, 0}};
        return xir_parameter_may_hold_values(body->context, &proof, type);
    }
    const XrXirTypes *types = body->module->types;
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    if (!node) return false;
    if (xr_xir_type_is_sender(types, type)) return node->parameter_span || xr_xir_type_node(types, body->sender)->parameter_span;
    if (xr_xir_type_is_callable(types, type) || node->kind == XR_XIR_TYPE_ITERATOR) return true;
    if (xr_xir_type_is_class(types, type)) return false;
    const uint32_t index = (uint32_t)(node - types->nodes) + 1;
    if (!body->next[index]) {
        body->next[*tail] = index;
        body->next[index] = UINT32_MAX;
        *tail = index;
    }
    return false;
}

static bool drain_may_hold(DrainBody *body, XrXirType type) {
    uint32_t tail = 0;
    bool found = drain_component(body, type, &tail);
    for (uint32_t at = body->next[0]; at && at != UINT32_MAX && !found; at = body->next[at]) {
        if (!drain_poll(body)) break;
        const XrXirTypeNode *node = &body->module->types->nodes[at - 1];
        switch (node->kind) {
        case XR_XIR_TYPE_MAP:
            found = drain_component(body, node->result, &tail) || drain_component(body, node->element, &tail);
            break;
        case XR_XIR_TYPE_ARRAY: case XR_XIR_TYPE_SET: case XR_XIR_TYPE_TASK:
            found = drain_component(body, node->element, &tail);
            break;
        default:
            for (uint32_t p = 0; !found && p < xr_xir_inline_component_count(node); ++p)
                found = drain_component(body, xr_xir_inline_component(node, p), &tail);
        }
    }
    for (uint32_t at = body->next[0]; at && at != UINT32_MAX;) {
        const uint32_t next = body->next[at];
        body->next[at] = 0;
        at = next;
    }
    body->next[0] = 0;
    return found;
}

/* The bit describes the current contents of a local, never a previous assignment. */
static bool drain_has(const DrainBody *body, uint32_t value) {
    return (body->holds[value / 64] >> (value % 64)) & 1u;
}

static void drain_set(DrainBody *body, uint32_t value, bool held) {
    const uint64_t mask = UINT64_C(1) << (value % 64);
    if (held) body->holds[value / 64] |= mask;
    else body->holds[value / 64] &= ~mask;
}

static bool drain_calls(XrXirOp op) {
    return xr_xir_op_passes_arguments(op) || xr_xir_op_is_requirement(op) || op == XR_XIR_CALL_INDIRECT ||
        op == XR_XIR_INVOKE_INDIRECT || op == XR_XIR_CALL_INTRINSIC || op == XR_XIR_CALL_DEFAULT || op == XR_XIR_INVOKE_DEFAULT;
}
/* A ref argument reads and writes its original place. Releasing the
 * temporary ref leaves that place alive. */
static uint32_t drain_argument_root(const XrXirFunction *function, uint32_t value) {
    const XrXirInstruction *made = drain_maker(function, value);
    return drain_root(function, made && made->op == XR_XIR_PLACE_BORROW ? made->args[0] : value);
}

static bool drain_inputs(const DrainBody *body, const XrXirInstruction *op, uint32_t start, uint32_t count) {
    const XrXirFunction *f = body->function;
    if ((op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT) && drain_has(body, (uint32_t)op->immediate))
        return true;
    for (uint32_t a = start; a < count; ++a) {
        if (op->op == XR_XIR_PHI && !(a & 1u)) continue;
        if (drain_has(body, drain_argument_root(f, drain_operand(f, op, a)))) return true;
    }
    return false;
}

/* Closing a sender field discharges its record only when no other field
 * could keep this channel open. Two senders of one type need not be aliases. */
static uint32_t drain_owner(DrainBody *body, uint32_t value) {
    const XrXirFunction *f = body->function;
    for (;;) {
        const XrXirInstruction *op = drain_maker(f, value);
        if (!op || (op->op != XR_XIR_STRUCT_GET && op->op != XR_XIR_TUPLE_FIELD)) return value;
        const XrXirTypeNode *node = xr_xir_type_node(body->module->types, xr_xir_operand_type(f, op->args[0]));
        if (!node) return value;
        for (uint32_t i = 0; i < xr_xir_inline_component_count(node); ++i)
            if (i != op->immediate && drain_may_hold(body, xr_xir_inline_component(node, i))) return value;
        value = op->args[0];
    }
}

static void drain_close(DrainBody *body, uint32_t endpoint) {
    const XrXirFunction *f = body->function;
    if (drain_origin(f, endpoint, DRAIN_CHANNEL, body->loop) == body->channel) {
        memset(body->holds, 0, body->words * sizeof(*body->holds));
        return;
    }
    /* A call result might be an unrelated sender. Only aliases of the
     * result are known closed, even if the call took the original sender. */
    const uint32_t owner = drain_owner(body, endpoint);
    const XrXirInstruction *op = drain_maker(f, owner);
    if (op && op->op == XR_XIR_PLACE_READ) drain_set(body, op->args[0], false);
    const uint32_t alias = drain_origin(f, owner, DRAIN_ALIAS, body->loop);
    drain_set(body, owner, false);
    if (alias == UINT32_MAX) return;
    for (uint32_t i = 0; i < f->instruction_count; ++i) {
        const uint32_t v = f->parameter_count + i;
        if (drain_has(body, v) && drain_origin(f, v, DRAIN_ALIAS, body->loop) == alias) drain_set(body, v, false);
    }
}

/* A callee can write a sender into a ref before returning or throwing. */
static void drain_call(DrainBody *body, const XrXirInstruction *op, uint32_t count, bool supplied) {
    const XrXirFunction *f = body->function;
    for (uint32_t a = 0; a < count; ++a) {
        const uint32_t value = drain_operand(f, op, a);
        const XrXirInstruction *arg = drain_maker(f, value);
        if (supplied && arg && arg->op == XR_XIR_PLACE_BORROW) {
            const uint32_t local = drain_root(f, arg->args[0]);
            if (xr_xir_place_kind(f, local) == XR_XIR_PLACE_LOCAL &&
                drain_may_hold(body, xr_xir_place_type(body->module->types, f, arg->args[0])))
                drain_set(body, local, true);
        }
        if (xr_xir_call_consumes(body->module, f, op, a)) drain_set(body, value, false);
    }
}

static bool drain_pending(XrXirOp op) {
    return xr_xir_op_is_call_invoke(op) || op == XR_XIR_TASK_AWAIT || op == XR_XIR_TASK_AWAIT_RESULT;
}

/* Read the arguments before any of them move. Only the normal successor
 * takes a pending result, and only if its type can contain this sender. */
static void drain_transfer(DrainBody *body, uint32_t i) {
    const XrXirFunction *f = body->function;
    const XrXirInstruction *op = &f->instructions[i];
    const uint32_t value = f->parameter_count + i;
    if (value == body->channel) {
        memset(body->holds, 0, body->words * sizeof(*body->holds));
        drain_set(body, value, true);
        return;
    }
    if (op->op == XR_XIR_CHANNEL_CLOSE) {
        drain_close(body, op->args[0]);
        return;
    }
    const uint32_t count = xir_instruction_operand_count(f, op, body->module);
    bool supplied = drain_inputs(body, op, 0, count);
    if (op->op == XR_XIR_INVOKE_RESULT) {
        const uint32_t producer = f->parameter_count + (uint32_t)op->immediate;
        supplied = drain_has(body, producer);
        drain_set(body, producer, false);
    }
    const XrXirPlaceKind place = xr_xir_place_kind(f, value);
    const bool result = supplied && (drain_pending(op->op) ||
        ((place == XR_XIR_PLACE_NONE || place == XR_XIR_PLACE_LOCAL) && drain_may_hold(body, op->type)));
    if (drain_calls(op->op)) drain_call(body, op, count, supplied);
    else if (op->op == XR_XIR_PHI) {
        for (uint32_t a = 1; a < count; a += 2) drain_set(body, drain_operand(f, op, a), false);
    } else if (count) {
        const uint32_t first = drain_operand(f, op, 0);
        const uint32_t into = drain_root(f, first);
        if (op->op == XR_XIR_RELEASE || op->op == XR_XIR_VALUE_TAKE || op->op == XR_XIR_PLACE_TAKE)
            drain_set(body, into, false);
        else if (count > 1 && xr_xir_place_kind(f, into) == XR_XIR_PLACE_LOCAL) {
            if (drain_inputs(body, op, 1, count)) drain_set(body, into, true);
            else if (first == into && xr_xir_op_stores_contents(op->op)) drain_set(body, into, false);
        }
        if (xr_xir_op_starts_binding(op->op)) drain_set(body, op->args[op->op == XR_XIR_PLACE_INIT], false);
    }
    drain_set(body, value, result);
}

/* What the draining call takes over is the concern of its callee. */
static uint32_t drain_remaining(const DrainBody *body, const XrXirInstruction *op) {
    const XrXirFunction *f = body->function;
    for (uint32_t n = 0; n < f->instruction_count; ++n) {
        const uint32_t value = f->parameter_count + n;
        if (!drain_has(body, value) || drain_pending(f->instructions[n].op)) continue;
        bool taken = false;
        for (uint32_t a = 0; drain_calls(op->op) && a < op->args[1]; ++a)
            if (drain_operand(f, op, a) == value && xr_xir_call_consumes(body->module, f, op, a)) taken = true;
        if (!taken) return value;
    }
    return UINT32_MAX;
}

/* Each block starts with the union of its predecessors' open senders. */
static uint32_t drain_flow(DrainBody *body, uint32_t instruction, uint64_t *inputs) {
    const XrXirFunction *f = body->function;
    uint8_t *reached = body->reached;
    memset(reached, 0, f->block_count);
    reached[0] = 1;
    for (bool changed = true; changed && drain_poll(body);) {
        changed = false;
        for (uint32_t b = 0; b < f->block_count; ++b) {
            if (reached[b] != 1) continue;
            reached[b] = 2;
            const XrXirBlock *block = &f->blocks[b];
            memcpy(body->holds, inputs + b * body->words, body->words * sizeof(*inputs));
            for (uint32_t i = block->first; i < block->first + block->count; ++i) {
                if (i == instruction) {
                    const uint32_t holder = drain_remaining(body, &f->instructions[i]);
                    if (holder != UINT32_MAX) return holder;
                }
                drain_transfer(body, i);
            }
            uint32_t targets[3];
            for (uint32_t n = xr_xir_block_successors(f, b, targets); n-- > 0;) {
                const uint32_t target = targets[n];
                uint64_t *row = inputs + target * body->words;
                bool update = !reached[target];
                for (size_t w = 0; w < body->words; ++w) {
                    if (body->holds[w] & ~row[w]) update = true;
                    row[w] |= body->holds[w];
                }
                if (update) {
                    reached[target] = 1;
                    changed = true;
                }
            }
        }
    }
    return UINT32_MAX;
}

/* The receiver ARGUMENT of a loop or a call at INSTRUCTION that only ends with the channel. */
static uint32_t drain_receiver(const XirDrains *drains, const XrXirFunction *function, const XrXirInstruction *op,
    uint32_t argument) {
    if (op->op == XR_XIR_CHANNEL_RECV) return argument ? UINT32_MAX : op->args[0];
    return argument < op->args[1] && xir_drains_parameter(drains, (uint32_t)op->immediate, argument) ?
        function->operands[op->args[0] + argument] : UINT32_MAX;
}
static bool drain_site(const XirDrains *drains, const XrXirInstruction *op) {
    return op->op == XR_XIR_CHANNEL_RECV || (drains->first && (op->op == XR_XIR_CALL || op->op == XR_XIR_INVOKE));
}
static uint32_t drain_arguments(const XrXirInstruction *op) { return op->op == XR_XIR_CHANNEL_RECV ? 1 : op->args[1]; }

XR_FUNC void xir_compile_drains_free(XirDrains *drains) {
    xr_compile_resources_free(drains->first);
    xr_compile_resources_free(drains->parameters);
    *drains = (XirDrains){0};
}

static XrXirStatus drains_open(const XrXirCompileContext *context, const XrXirModule *module, XirDrains *drains) {
    XrXirStatus status = XR_XIR_OK;
    uint64_t total = 0;
    drains->first = xir_compile_calloc(context, module->function_count, sizeof(*drains->first), &status);
    for (uint32_t f = 0; status == XR_XIR_OK && f < module->function_count; ++f) {
        if (total > UINT32_MAX) return XR_XIR_OVERFLOW;
        drains->first[f] = (uint32_t)total;
        total += module->functions[f].parameter_count;
    }
    drains->parameters = xir_compile_calloc(context, (size_t)total, 1, &status);
    return status;
}

/* Marks each parameter that a loop or a call of the function F drains. */
static void drain_mark(DrainBody *body, XirDrains *drains, uint32_t f, uint32_t i, bool *changed) {
    const XrXirFunction *function = body->function;
    const XrXirInstruction *op = &function->instructions[i];
    for (uint32_t a = 0; a < drain_arguments(op); ++a) {
        const uint32_t receiver = drain_receiver(drains, function, op, a);
        const uint32_t origin = receiver == UINT32_MAX ? UINT32_MAX : drain_origin(function, receiver, DRAIN_RECEIVER, NULL);
        if (origin >= function->parameter_count) continue;
        uint8_t *mark = &drains->parameters[drains->first[f] + origin];
        if (*mark) continue;
        *mark = 1;
        *changed = true;
    }
}

XR_FUNC XrXirStatus xir_compile_drains_find(const XrXirCompileContext *context, const XrXirModule *module,
    XrCompileRequestControl *control, XirDrains *output) {
    DrainStorage storage = {0};
    DrainBody body = {.module = module, .control = control};
    bool changed = false;
    XrXirStatus status = XR_XIR_OK;
    for (uint32_t f = 0; status == XR_XIR_OK && f < module->function_count; ++f) {
        const XrXirFunction *function = &module->functions[f];
        for (uint32_t i = 0; status == XR_XIR_OK && i < function->instruction_count; ++i) {
            const XrXirInstruction *op = &function->instructions[i];
            if (op->op != XR_XIR_CHANNEL_RECV || drain_origin(function, op->args[0], DRAIN_RECEIVER, NULL) >= function->parameter_count) continue;
            status = drain_open(context, &storage, &body, function);
            if (status != XR_XIR_OK || !drain_receives_all(&body, i)) continue;
            if (!output->first) status = drains_open(context, module, output);
            if (status == XR_XIR_OK) drain_mark(&body, output, f, i, &changed);
        }
        if (status == XR_XIR_OK) status = body.status;
    }
    while (status == XR_XIR_OK && changed) {
        changed = false;
        for (uint32_t f = 0; status == XR_XIR_OK && f < module->function_count; ++f) {
            const XrXirFunction *function = &module->functions[f];
            body.function = function;
            for (uint32_t i = 0; i < function->instruction_count; ++i)
                if (function->instructions[i].op == XR_XIR_CALL || function->instructions[i].op == XR_XIR_INVOKE)
                    drain_mark(&body, output, f, i, &changed);
            status = xir_type_copy_poll(control);
        }
    }
    drain_storage_free(&storage);
    if (status != XR_XIR_OK) xir_compile_drains_free(output);
    return status;
}

/* The value that still has a sender of the channel where INSTRUCTION starts, or UINT32_MAX. */
static uint32_t drain_holder(DrainBody *body, uint32_t instruction) {
    const XrXirFunction *function = body->function;
    const XrXirTypes *types = body->module->types;
    body->sender = xr_xir_tuple_signature(types, xr_xir_operand_type(function, body->channel))->parameters[0].type;
    const uint64_t values = (uint64_t)function->parameter_count + function->instruction_count;
    body->words = (size_t)((values + 63) / 64);
    const uint64_t cells = ((uint64_t)function->block_count + 1) * body->words;
    const uint64_t types_count = (uint64_t)types->count + 1;
    const uint64_t bytes = cells * sizeof(*body->holds) + types_count * sizeof(*body->next);
    if (bytes > SIZE_MAX || bytes > body->context->limits.frame_bytes) {
        body->status = XR_XIR_BUDGET;
        return UINT32_MAX;
    }
    body->holds = xir_compile_calloc(body->context, (size_t)cells, sizeof(*body->holds), &body->status);
    body->next = xir_compile_calloc(body->context, (size_t)types_count, sizeof(*body->next), &body->status);
    const uint32_t holder = body->status == XR_XIR_OK ? drain_flow(body, instruction, body->holds + body->words) : UINT32_MAX;
    xr_compile_resources_free(body->next);
    xr_compile_resources_free(body->holds);
    return holder;
}

XR_FUNC XrXirStatus xir_compile_drains_check(const XrXirCompileContext *context, const XrXirModule *module,
    XrCompileRequestControl *control, XrXirDiagnostic *diagnostic) {
    XirDrains drains = {0};
    DrainStorage storage = {0};
    DrainBody body = {.module = module, .control = control};
    XrXirStatus status = xir_compile_drains_find(context, module, control, &drains);
    for (uint32_t f = 0; status == XR_XIR_OK && f < module->function_count; ++f) {
        const XrXirFunction *function = &module->functions[f];
        for (uint32_t i = 0; status == XR_XIR_OK && i < function->instruction_count; ++i) {
            const XrXirInstruction *op = &function->instructions[i];
            if (!drain_site(&drains, op)) continue;
            for (uint32_t a = 0; status == XR_XIR_OK && a < drain_arguments(op); ++a) {
                const uint32_t receiver = drain_receiver(&drains, function, op, a);
                const uint32_t origin = receiver == UINT32_MAX ? UINT32_MAX : drain_origin(function, receiver, DRAIN_RECEIVER, NULL);
                if (origin == UINT32_MAX || origin < function->parameter_count) continue;
                status = drain_open(context, &storage, &body, function);
                if (status != XR_XIR_OK || (op->op == XR_XIR_CHANNEL_RECV && !drain_receives_all(&body, i))) continue;
                body.channel = origin;
                const uint32_t holder = drain_holder(&body, i);
                status = body.status;
                if (status != XR_XIR_OK || holder == UINT32_MAX) continue;
                uint32_t block = 0;
                while (i - function->blocks[block].first >= function->blocks[block].count) ++block;
                status = XR_XIR_BAD_TYPE;
                if (diagnostic) *diagnostic = (XrXirDiagnostic){status, f, block, i, XR_XIR_DIAGNOSTIC_DRAIN_HOLDS_SENDER,
                    holder - function->parameter_count + 1};
            }
        }
    }
    drain_storage_free(&storage);
    xir_compile_drains_free(&drains);
    return status;
}
