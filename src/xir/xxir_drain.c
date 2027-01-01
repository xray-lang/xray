/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_drain.c - Loops that only end when a channel is closed
 */
#include "xxir_drain.h"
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
    const XrXirFunction *function;
    XrCompileRequestControl *control;
    XrXirStatus status;
    uint8_t *loop;      /* For each block: whether it is in the loop around a receive. */
    uint8_t *reached;   /* For each block: a mark, or what is known where it starts. */
    uint8_t *holds;     /* For each value: whether it can have a sender of CHANNEL. */
    uint32_t channel;   /* The value of the CHANNEL_NEW. */
} DrainBody;

typedef struct DrainStorage {
    uint32_t blocks, values;
    uint8_t *loop, *reached, *holds;
} DrainStorage;

static void drain_storage_free(DrainStorage *storage) {
    xr_compile_resources_free(storage->loop);
    xr_compile_resources_free(storage->reached);
    xr_compile_resources_free(storage->holds);
    *storage = (DrainStorage){0};
}

static XrXirStatus drain_open(const XrXirCompileContext *context, DrainStorage *storage, DrainBody *body,
    const XrXirFunction *function) {
    const uint32_t values = function->parameter_count + function->instruction_count;
    XrXirStatus status = XR_XIR_OK;
    if (storage->blocks < function->block_count || storage->values < values) {
        drain_storage_free(storage);
        storage->loop = xir_compile_calloc(context, function->block_count, 1, &status);
        storage->reached = xir_compile_calloc(context, function->block_count, 1, &status);
        storage->holds = xir_compile_calloc(context, values, 1, &status);
        if (status != XR_XIR_OK) return status;
        storage->blocks = function->block_count;
        storage->values = values;
    }
    body->function = function;
    body->loop = storage->loop;
    body->reached = storage->reached;
    body->holds = storage->holds;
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

/* What the local variable VARIABLE always holds, or UINT32_MAX. */
static uint32_t drain_only_value(const XrXirFunction *function, uint32_t variable) {
    const XrXirInstruction *made = drain_maker(function, variable);
    uint32_t value = made->op == XR_XIR_LOCAL_NEW ? made->args[0] : UINT32_MAX;
    for (uint32_t i = 0; i < function->instruction_count; ++i) {
        const XrXirInstruction *op = &function->instructions[i];
        if ((op->op != XR_XIR_PLACE_WRITE && op->op != XR_XIR_PLACE_INIT) || drain_root(function, op->args[0]) != variable) continue;
        if (value != UINT32_MAX || op->args[0] != variable) return UINT32_MAX;
        value = op->args[1];
    }
    return value;
}
/* The parameter or the CHANNEL_NEW that the endpoint VALUE is from, or UINT32_MAX. */
static uint32_t drain_origin(const XrXirFunction *function, uint32_t value) {
    for (uint32_t steps = 0; steps < DRAIN_NESTED && value != UINT32_MAX; ++steps) {
        const XrXirInstruction *op = drain_maker(function, value);
        if (!op || op->op == XR_XIR_CHANNEL_NEW) return value;
        if (op->op == XR_XIR_PLACE_READ || op->op == XR_XIR_PLACE_TAKE) {
            if (xr_xir_place_kind(function, op->args[0]) != XR_XIR_PLACE_LOCAL) break;
            value = drain_only_value(function, op->args[0]);
        } else if (op->op == XR_XIR_COPY || op->op == XR_XIR_OWNED_RETAIN || op->op == XR_XIR_VALUE_TAKE ||
            op->op == XR_XIR_TUPLE_FIELD) value = op->args[0];
        else break;
    }
    return UINT32_MAX;
}

/* Whether a value of TYPE can have a sender in it. What an object has is not
 * followed, because other code can change it. */
static bool drain_may_hold(const XrXirTypes *types, XrXirType type, uint32_t depth) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    if (!node || depth == DRAIN_NESTED) return false;
    if (xr_xir_type_is_sender(types, type) || xr_xir_type_is_callable(types, type)) return true;
    switch (node->kind) {
    case XR_XIR_TYPE_NULLABLE: case XR_XIR_TYPE_ARRAY: case XR_XIR_TYPE_FIXED_ARRAY: case XR_XIR_TYPE_SET:
        return drain_may_hold(types, node->element, depth + 1);
    case XR_XIR_TYPE_MAP:
        return drain_may_hold(types, node->element, depth + 1) || drain_may_hold(types, node->result, depth + 1);
    case XR_XIR_TYPE_TUPLE: case XR_XIR_TYPE_DATA_UNION:
        for (uint32_t p = 0; p < node->parameter_count; ++p)
            if (drain_may_hold(types, node->parameters[p].type, depth + 1)) return true;
        return false;
    case XR_XIR_TYPE_NOMINAL:
        for (uint32_t f = 0; !xr_xir_type_is_class(types, type) && f < node->nominal.field_count; ++f)
            if (drain_may_hold(types, node->nominal.fields[f], depth + 1)) return true;
        return false;
    default: return false;
    }
}

static bool drain_calls(XrXirOp op) {
    return xr_xir_op_passes_arguments(op) || xr_xir_op_is_requirement(op) || op == XR_XIR_CALL_INDIRECT ||
        op == XR_XIR_INVOKE_INDIRECT || op == XR_XIR_CALL_INTRINSIC || op == XR_XIR_CALL_DEFAULT || op == XR_XIR_INVOKE_DEFAULT;
}
/* Whether an operand of OP from A on has a sender of the channel. A closure
 * names a variable that it captures, and the variable itself counts already. */
static bool drain_operand_holds(const DrainBody *body, const XrXirInstruction *op, uint32_t a) {
    const XrXirFunction *function = body->function;
    for (uint32_t count = xir_instruction_operand_count(function, op, body->module); a < count; ++a) {
        if (op->op == XR_XIR_PHI && !(a & 1u)) continue;
        if (body->holds[drain_root(function, drain_operand(function, op, a))]) return true;
    }
    return false;
}
/* Finds every value of the function that can have a sender of the channel. */
static void drain_holders(DrainBody *body) {
    const XrXirFunction *function = body->function;
    const XrXirTypes *types = body->module->types;
    memset(body->holds, 0, (size_t)function->parameter_count + function->instruction_count);
    body->holds[body->channel] = 1;
    for (bool changed = true; changed && drain_poll(body);) {
        changed = false;
        for (uint32_t i = 0; i < function->instruction_count; ++i) {
            const XrXirInstruction *op = &function->instructions[i];
            const uint32_t value = function->parameter_count + i;
            if (drain_calls(op->op) || !xir_instruction_operand_count(function, op, body->module)) continue;
            const uint32_t into = op->op == XR_XIR_PHI ? value : drain_root(function, drain_operand(function, op, 0));
            if (xr_xir_place_kind(function, into) == XR_XIR_PLACE_LOCAL && !body->holds[into] && into != value &&
                drain_operand_holds(body, op, 1)) body->holds[into] = changed = true;
            const XrXirPlaceKind place = xr_xir_place_kind(function, value);
            if (body->holds[value] || (place != XR_XIR_PLACE_NONE && place != XR_XIR_PLACE_LOCAL) ||
                !drain_may_hold(types, op->type, 0) || !drain_operand_holds(body, op, 0)) continue;
            body->holds[value] = changed = true;
        }
    }
}

/* Whether HOLDER still has the sender after instruction I, given whether it had it before. */
static bool drain_kept(const DrainBody *body, uint32_t holder, uint32_t i, bool kept) {
    const XrXirFunction *function = body->function;
    const XrXirInstruction *op = &function->instructions[i];
    const bool variable = xr_xir_place_kind(function, holder) == XR_XIR_PLACE_LOCAL;
    if (function->parameter_count + i == holder) return !variable || drain_operand_holds(body, op, 0);
    const uint32_t count = xir_instruction_operand_count(function, op, body->module);
    if (!count) return kept;
    if (op->op == XR_XIR_PHI) {
        /* The chosen value goes on as the value of the PHI. */
        for (uint32_t a = 1; a < count; a += 2)
            if (drain_operand(function, op, a) == holder) return false;
        return kept;
    }
    const uint32_t into = drain_operand(function, op, 0);
    if (drain_root(function, into) == holder) {
        if (op->op == XR_XIR_RELEASE || op->op == XR_XIR_VALUE_TAKE || op->op == XR_XIR_PLACE_TAKE) return false;
        if (variable && count > 1 && !drain_calls(op->op)) {
            if (drain_operand_holds(body, op, 1)) return true;
            if (into == holder && (op->op == XR_XIR_PLACE_WRITE || op->op == XR_XIR_PLACE_INIT)) return false;
        }
    }
    /* A variable takes over the value that it starts with. */
    if (xr_xir_op_starts_binding(op->op) && drain_operand(function, op, op->op == XR_XIR_PLACE_INIT) == holder) return false;
    for (uint32_t a = 0; kept && drain_calls(op->op) && a < count; ++a)
        if (drain_operand(function, op, a) == holder && xr_xir_call_consumes(body->module, function, op, a)) return false;
    return kept;
}
/* Whether instruction I closes the channel, which ends for both sides. */
static bool drain_closes(const DrainBody *body, uint32_t i) {
    const XrXirInstruction *op = &body->function->instructions[i];
    return op->op == XR_XIR_CHANNEL_CLOSE && drain_origin(body->function, op->args[0]) == body->channel;
}

/* What can be true of a holder: a set of the states below. */
enum { DRAIN_HELD = 1, DRAIN_CLOSED = 2 };
static uint8_t drain_after(const DrainBody *body, uint32_t holder, uint32_t i, uint8_t states) {
    const bool made = body->function->parameter_count + i == body->channel, closes = drain_closes(body, i);
    uint8_t after = 0;
    for (uint32_t state = 0; state < 4; ++state) {
        if (!(states & (1u << state))) continue;
        uint32_t next = drain_kept(body, holder, i, (state & DRAIN_HELD) != 0) ? DRAIN_HELD : 0;
        if (!made && (closes || (state & DRAIN_CLOSED))) next |= DRAIN_CLOSED;
        after |= (uint8_t)(1u << next);
    }
    return after;
}
/* Whether, on some way to INSTRUCTION, HOLDER has a sender of a channel that nobody closed there. */
static bool drain_holds_open(DrainBody *body, uint32_t holder, uint32_t instruction) {
    const XrXirFunction *function = body->function;
    uint8_t *known = body->reached;
    memset(known, 0, function->block_count);
    known[0] = 1;
    bool open = false;
    for (bool changed = true; changed && drain_poll(body);) {
        changed = false;
        for (uint32_t b = 0; b < function->block_count; ++b) {
            const XrXirBlock *block = &function->blocks[b];
            uint8_t states = known[b];
            if (!states) continue;
            for (uint32_t i = block->first; i < block->first + block->count; ++i) {
                if (i == instruction) open = (states & (1u << DRAIN_HELD)) != 0;
                states = drain_after(body, holder, i, states);
            }
            uint32_t targets[3];
            for (uint32_t n = xr_xir_block_successors(function, b, targets); n-- > 0;) {
                if (!(states & ~known[targets[n]])) continue;
                known[targets[n]] |= states;
                changed = true;
            }
        }
    }
    return open;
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
        const uint32_t origin = receiver == UINT32_MAX ? UINT32_MAX : drain_origin(function, receiver);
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
            if (op->op != XR_XIR_CHANNEL_RECV || drain_origin(function, op->args[0]) >= function->parameter_count) continue;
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
    const XrXirInstruction *op = &function->instructions[instruction];
    drain_holders(body);
    for (uint32_t i = 0; i < function->instruction_count && body->status == XR_XIR_OK; ++i) {
        const uint32_t value = function->parameter_count + i;
        if (!body->holds[value] || !drain_holds_open(body, value, instruction)) continue;
        /* What the call itself takes over is the concern of its function. */
        if (op->op != XR_XIR_CHANNEL_RECV && !drain_kept(body, value, instruction, true)) continue;
        return value;
    }
    return UINT32_MAX;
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
                const uint32_t origin = receiver == UINT32_MAX ? UINT32_MAX : drain_origin(function, receiver);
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
