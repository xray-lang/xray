/*
 * xray - Lightweight typed scripting with native concurrency
 * https://xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_cleanup_lower.inc.c - Lower checked synchronous cleanup frontiers
 */

#include "../xir/xxir_task_local_type.h"
static bool lower_cleanup_scalar(XrXirType type) {
    return type == XR_XIR_I64 || type == XR_XIR_BOOL;
}

static bool lower_cleanup_cell(const Lower *c, XrXirType type) {
    return xr_xir_cell_element(c->source->types, type) == XR_XIR_I64;
}

static bool lower_cleanup_owner(const Lower *c, XrXirType type) {
    XrLirType mapped = lower_type(c, type);
    return mapped == XR_LIR_STRING || mapped == XR_LIR_ARRAY;
}

static bool lower_cleanup_ref(const Lower *c, XrXirType type) {
    XrLirType mapped = lower_type(c, type);
    return mapped == XR_LIR_STRING_CELL || mapped == XR_LIR_ARRAY_CELL;
}

/* A registered helper may read its owning method's existing class receiver.
 * The method's caller keeps that receiver live through each cleanup edge. */
static bool lower_cleanup_class_receiver(const Lower *c, const XrXirFunction *f) {
    const XrXirFunctionIdentity *identities = c->source->declarations->functions;
    const XrXirFunctionIdentity *identity = &identities[f - c->source->functions];
    const XrXirFunctionIdentity *method = identity;
    if (identity->cleanup_owner) {
        method = &identities[identity->cleanup_owner - 1];
        if (identity->method_kind != XR_XIR_MEMBER_HELPER ||
            method->nominal_owner != identity->nominal_owner) return false;
    }
    if (method->method_kind != XR_XIR_READ_METHOD || !f->parameter_count) return false;
    XrXirType type = f->parameters[0];
    if (!xr_xir_type_is_class(c->source->types, type) ||
        xr_xir_declared_parameter_mode(c->source->types, type, f->consume_parameters,
            f->consume_parameter_count, 0) != XR_PARAM_READ) return false;
    const XrXirTypeNode *receiver = xr_xir_type_node(c->source->types, type);
    return receiver->nominal.declaration + 1 == method->nominal_owner;
}

static bool lower_cleanup_receiver_capture(const Lower *c, const XrXirFunction *owner,
    const XrXirInstruction *registration) {
    const XrXirFunction *target = &c->source->functions[registration->immediate];
    return registration->args[1] && !owner->operands[registration->args[0]] &&
        lower_cleanup_class_receiver(c, target) && lower_cleanup_class_receiver(c, owner) &&
        owner->parameters[0] == target->parameters[0];
}

/* Closing a borrowed endpoint preserves the scope's original channel owner. */
static bool lower_cleanup_channel_closer(const Lower *c, const XrXirFunction *f) {
    if (f->block_count != 1 || f->instruction_count != 2 || f->parameter_count != 1 ||
        f->blocks[0].frontier || f->result != XR_XIR_UNIT ||
        !lower_empty_error(f->error_type) || f->consume_parameter_count)
        return false;
    XrLirType endpoint = lower_type(c, f->parameters[0]);
    return xr_lir_channel_endpoint(endpoint) && !xr_lir_channel_byte_array_endpoint(endpoint) &&
        f->instructions[0].op == XR_XIR_CHANNEL_CLOSE && !f->instructions[0].args[0] &&
        f->instructions[1].op == XR_XIR_RETURN;
}

/* Recognize the complete Checked body, including the actual constant
 * ordering operand. No new Source name or callable classification is used. */
static bool lower_class_atomic_release(const Lower *c, const XrXirFunction *f, uint32_t *field, bool *counted) {
    if (!lower_cleanup_class_receiver(c, f) || f->parameter_count != 1 ||
        f->result != XR_XIR_UNIT || !lower_empty_error(f->error_type) || f->block_count != 1 ||
        f->blocks[0].frontier || f->instruction_count != 6 ||
        f->operand_count != 3 || !f->operands) return false;
    const XrXirInstruction *body = f->instructions;
    if (body[0].op != XR_XIR_CLASS_GET || body[0].args[0] || body[0].immediate < 0 ||
        (uint64_t)body[0].immediate > UINT32_MAX ||
        body[2].op != XR_XIR_ENUM_NEW || body[3].op != XR_XIR_NULLABLE_SOME ||
        body[3].args[0] != 3 ||
        body[4].args[0] || body[4].args[1] != 3 || body[5].op != XR_XIR_RETURN ||
        f->operands[0] != 1 || f->operands[1] != 2 || f->operands[2] != 4) return false;
    int order = -1;
    XrXirType element = xr_xir_atomic_element(c->source->types, body[0].type);
    if (xr_xir_atomic_known_ordering(f, c->source->types, body[3].type, 4, &order) != XR_XIR_OK) return false;
    *counted = element == XR_XIR_I64 && body[1].op == XR_XIR_CONST_INT && body[1].type == XR_XIR_I64 &&
        body[1].immediate == 1 && body[4].op == XR_XIR_ATOMIC_FETCH_SUB && order == XR_ORDER_ACQUIRE_RELEASE;
    if (!*counted && !(element == XR_XIR_BOOL && body[1].op == XR_XIR_CONST_BOOL && !body[1].immediate &&
        body[4].op == XR_XIR_ATOMIC_STORE && order == XR_ORDER_RELEASE)) return false;
    *field = (uint32_t)body[0].immediate;
    return true;
}

static bool lower_class_guard_cleanup(const Lower *c, const XrXirFunction *f, uint64_t *path, bool *counted) {
    const XrXirFunctionIdentity *ids = c->source->declarations->functions;
    uint32_t id = (uint32_t)(f - c->source->functions);
    if (!ids[id].cleanup_owner || !lower_cleanup_class_receiver(c, f) || f->parameter_count != 1 ||
        f->result != XR_XIR_UNIT || !lower_empty_error(f->error_type) || f->block_count != 1 ||
        f->blocks[0].frontier) return false;
    uint32_t nested = 0, field;
    if (!lower_class_atomic_release(c, f, &field, counted)) {
        const XrXirInstruction *body = f->instructions;
        if (f->instruction_count != 3 || f->operand_count != 1 || f->operands[0] != 1 ||
            body[0].op != XR_XIR_CLASS_GET || body[0].args[0] || body[0].immediate < 0 ||
            (uint64_t)body[0].immediate >= UINT32_MAX || body[1].op != XR_XIR_CALL ||
            body[1].args[0] || body[1].args[1] != 1 || body[1].immediate < 0 ||
            (uint64_t)body[1].immediate >= c->source->function_count || body[2].op != XR_XIR_RETURN) return false;
        uint32_t method = (uint32_t)body[1].immediate;
        const XrXirFunction *target = &c->source->functions[method];
        if (ids[method].cleanup_owner || ids[method].module != ids[id].module ||
            !lower_class_atomic_release(c, target, &field, counted) || target->parameters[0] != body[0].type) return false;
        nested = (uint32_t)body[0].immediate + 1;
    }
    *path = ((uint64_t)nested << 32) | field;
    return xr_lir_class_release_shape(c->module, lower_type(c, f->parameters[0]), *path, *counted);
}

static bool lower_class_release_chain(const Lower *c, const XrXirFunction *f, uint32_t frontier, bool allow_counted) {
    while (frontier) {
        uint32_t parent;
        if (xr_xir_cleanup_frontier(f, frontier, &parent) != XR_XIR_OK ||
            f->instructions[frontier - 1].op != XR_XIR_CLEANUP_REGISTER) return false;
        const XrXirInstruction *registration = &f->instructions[frontier - 1];
        uint64_t path;
        bool counted;
        if (registration->immediate < 0 || (uint64_t)registration->immediate >= c->source->function_count ||
            registration->args[0] >= f->operand_count || !lower_cleanup_receiver_capture(c, f, registration) ||
            !lower_class_guard_cleanup(c, &c->source->functions[registration->immediate], &path, &counted) ||
            (counted && !allow_counted)) return false;
        frontier = parent;
    }
    return true;
}

static bool lower_class_bool_cleanup_chain(const Lower *c, const XrXirFunction *f, uint32_t frontier) {
    return lower_class_release_chain(c, f, frontier, false);
}

static bool lower_cleanup_atomic_field(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    if (!op || op->op != XR_XIR_CLASS_GET || op->args[0]) return false;
    XrXirType element = xr_xir_atomic_element(c->source->types, op->type);
    return lower_cleanup_scalar(element) && lower_cleanup_class_receiver(c, f);
}

/* A captured binding is read in the callback, after all intervening stores. */
static const XrXirInstruction *lower_directory_cleanup_call(const Lower *c, uint32_t function) {
    const XrXirFunctionIdentity *ids = c->source->declarations->functions;
    if (function >= c->source->function_count || !ids[function].cleanup_owner) return NULL;
    const XrXirFunction *body = &c->source->functions[function];
    if (body->block_count != 1 || body->blocks[0].frontier ||
        body->parameter_count != 1 || body->result != XR_XIR_UNIT || !lower_empty_error(body->error_type))
        return NULL;
    bool read = lower_cleanup_cell(c, body->parameters[0]);
    if ((!read && body->parameters[0] != XR_XIR_I64) || body->instruction_count != 2u + read ||
        body->operand_count != 1 || body->operands[0] != (uint32_t)read)
        return NULL;
    const XrXirInstruction *op = &body->instructions[read];
    if ((read && (body->instructions[0].op != XR_XIR_CELL_READ || body->instructions[0].args[0] ||
                    body->instructions[0].type != XR_XIR_I64)) ||
        op[1].op != XR_XIR_RETURN || op->op != XR_XIR_CALL || op->type != XR_XIR_BOOL ||
        op->args[0] || op->args[1] != 1 || op->immediate < 0 ||
        (uint64_t)op->immediate >= c->source->function_count)
        return NULL;
    uint32_t callee = (uint32_t)op->immediate;
    uint32_t fields[2];
    return ids[callee].native_callable == XR_NATIVE_CALLABLE_IO_DIR_CLOSE &&
        lower_host_abi(c, callee, fields) == XR_NATIVE_HOST_DIRECTORY ? op : NULL;
}

/* Registration arity belongs to the target declaration. In particular an
 * iterator cleanup has one capture, even on a failure-only path. */
static bool lower_cleanup_registration_valid(Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    if (op->op != XR_XIR_CLEANUP_REGISTER || op->immediate < 0 ||
        (uint64_t)op->immediate >= c->source->function_count || !c->source->functions ||
        !xr_xir_operand_table_range_valid(f, op) ||
        c->source->functions[op->immediate].parameter_count != op->args[1]) {
        lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked cleanup registration or capture range");
        return false;
    }
    return true;
}

/* A full body must supply the registration before any caller reads its
 * captures. Publish the parent only after validating the entire step. */
static bool lower_cleanup_parent(LowerFunction *f, uint32_t frontier, uint32_t *parent) {
    uint32_t next;
    if (!f->source->instructions || xr_xir_cleanup_frontier(f->source, frontier, &next) != XR_XIR_OK) {
        lower_error(f->owner, XR_LIR_VERIFY_ERROR, "invalid Checked cleanup frontier");
        return false;
    }
    if (!lower_cleanup_registration_valid(f->owner, f->source, &f->source->instructions[frontier - 1]))
        return false;
    *parent = next;
    return true;
}

static bool lower_cleanup_admit(Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    if (!lower_cleanup_registration_valid(c, f, op)) return false;
    uint32_t index = (uint32_t)op->immediate;
    const XrXirFunctionIdentity *ids = c->source->declarations->functions;
    const XrXirFunction *target = &c->source->functions[index];
    if (ids[index].cleanup_owner != c->function + 1 || ids[index].module != ids[c->function].module ||
        target->result != XR_XIR_UNIT || !lower_empty_error(target->error_type) ||
        !target->block_count)
        return lower_unsupported(c, "invalid cleanup body role");
    if (lower_iterator_cleanup_helper(c, index)) return lower_mark(c, index);
    if (lower_cleanup_channel_closer(c, target)) return lower_mark(c, index);
    bool receiver = lower_cleanup_receiver_capture(c, f, op);
    for (uint32_t p = 0; p < target->parameter_count; ++p) {
        const XrXirType type = target->parameters[p];
        bool binding = lower_cleanup_cell(c, type);
        /* A defer may join a Thread: the body borrows the handle its scope owns. */
        if (!binding && !(receiver && p == 0) && !lower_cleanup_scalar(type) &&
            (receiver || (!lower_cleanup_owner(c, type) && !lower_cleanup_ref(c, type) &&
                !xr_xir_type_is_thread(c->source->types, type))))
            return lower_unsupported(c, "cleanup capture is not a scalar or live scalar binding");
        c->scalar_bindings |= binding;
    }
    return lower_mark(c, index);
}

/* A registration borrows the binding, not its payload. The same reference
 * dominates every cleanup call and never moves through an edge parameter. */
static bool lower_cleanup_refs(LowerFunction *f, uint32_t b) {
    Lower *c = f->owner;
    const XrXirBlock *block = &f->source->blocks[b];
    uint32_t i = block->first + block->count - 1;
    const XrXirInstruction *term = &f->source->instructions[i];
    if (term->op != XR_XIR_CLEANUP_REGISTER) return true;
    c->instruction = i;
    for (uint32_t a = 0; a < term->args[1]; ++a) {
        uint32_t at = term->args[0] + a;
        uint32_t value = f->source->operands[at];
        XrXirType type = xr_xir_operand_type(f->source, value);
        if (!lower_cleanup_ref(c, type)) continue;
        if (!f->cleanup_refs) {
            f->cleanup_refs = lower_alloc(c, f->source->instruction_count, sizeof(*f->cleanup_refs));
            if (!f->cleanup_refs) return false;
        }
        if (!f->cleanup_refs[i]) {
            f->cleanup_refs[i] = lower_alloc(c, term->args[1], sizeof(*f->cleanup_refs[i]));
            if (!f->cleanup_refs[i]) return false;
        }
        XrLirValue *ref = &f->cleanup_refs[i][a];
        if (!lower_value(f, value, ref) ||
            !(lower_type(c, type) == XR_LIR_STRING_CELL ? lower_string_borrow(f, b, ref) :
                lower_array_borrow(f, b, ref))) return false;
    }
    return true;
}

static bool lower_cleanup_arguments(LowerFunction *f, const XrXirInstruction *registration,
    XrLirValue **output,uint32_t *physical_count) {
    uint32_t count = registration->args[1];
    uint32_t hidden=lower_hidden_state(f->owner,(uint32_t)registration->immediate);
    if (count>UINT32_MAX-hidden || (hidden && !f->state.id))
        return lower_unsupported(f->owner,"cleanup module-state operand is missing");
    *physical_count=count+hidden;
    if (!*physical_count) return true;
    XrLirValue *arguments = lower_alloc(f->owner, *physical_count, sizeof(*arguments));
    if (!arguments) return false;
    bool receiver = lower_cleanup_receiver_capture(f->owner, f->source, registration);
    const XrLirValue *refs = f->cleanup_refs ? f->cleanup_refs[registration - f->source->instructions] : NULL;
    for (uint32_t a = 0; a < count; ++a) {
        uint32_t value = f->source->operands[registration->args[0] + a];
        if (refs && refs[a].id) {
            arguments[a] = refs[a];
            continue;
        }
        bool good = receiver && a == 0 ? lower_build(f->owner, xr_lir_function_parameter(
            f->owner->module, f->function, 0, &arguments[a])) : lower_value(f, value, &arguments[a]);
        if (!good) { xr_free(arguments); return false; }
    }
    if(hidden) arguments[count]=f->state;
    *output = arguments;
    return true;
}

static XrLirFunction lower_cleanup_target(const LowerFunction *f, const XrXirInstruction *registration) {
    return f->owner->functions[registration->immediate];
}

static uint32_t lower_cleanup_role(const LowerFunction *f, uint32_t frontier) {
    return frontier ? lower_cleanup_target(f, &f->source->instructions[frontier - 1]).id : 0;
}

static bool lower_cleanup_block(LowerFunction *f, uint32_t block, const XrXirInstruction *term) {
    Lower *c = f->owner;
    const XrXirFunction *source = f->source;
    uint32_t frontier = source->blocks[block].frontier;
    uint32_t role = lower_cleanup_role(f, frontier);
    if (term->op != XR_XIR_CLEANUP_REGISTER)
        return !frontier || lower_build(c,
            xr_lir_internal_cleanup_block(c->module, f->blocks[block], role, 0, NULL, 0));
    XrLirValue *arguments = NULL;
    uint32_t count=0;
    if (!lower_cleanup_arguments(f, term, &arguments,&count)) return false;
    XrLirFunction target = lower_cleanup_target(f, term);
    bool good = lower_build(c, xr_lir_internal_cleanup_block(c->module, f->blocks[block],
        role, target.id, arguments, count));
    xr_free(arguments);
    return good;
}

/* An unwind landing borrows the owners transferred to its block parameters.
 * Ordinary exits still have the owners of the current block. */
typedef struct LowerCleanupTransfer {
    const XrLirValue *sources;
    uint32_t count, offset;
} LowerCleanupTransfer;
static bool lower_cleanup_call(LowerFunction *f, XrLirBlock block, uint32_t frontier, LowerCleanupTransfer transfer) {
    Lower *c = f->owner;
    const XrXirInstruction *registration = &f->source->instructions[frontier - 1];
    XrLirValue *arguments = NULL;
    uint32_t count=0;
    if (!lower_cleanup_arguments(f, registration, &arguments,&count)) return false;
    for (uint32_t a = 0; a < count; ++a) {
        uint32_t k = 0;
        while (k < transfer.count && transfer.sources[k].id != arguments[a].id) ++k;
        if (k < transfer.count && !lower_build(c, xr_lir_block_parameter(c->module, block,
                k + transfer.offset, &arguments[a]))) {
            xr_free(arguments);
            return false;
        }
    }
    uint32_t at = c->instruction;
    c->instruction = frontier - 1;
    XrLirInstruction invoke = {.op = XR_LIR_CALL, .type = XR_LIR_UNIT,
        .callee = lower_cleanup_target(f, registration), .operands = arguments,
        .operand_count = count, .source = lower_source(c)};
    bool good = lower_build(c, xr_lir_emit_effect(c->module, block, &invoke));
    c->instruction = at;
    xr_free(arguments);
    return good;
}

/* The registration owns its closed Iterator unless the caller lent it a
 * formal. Retirement follows the cleanup calls, outside any unwind bracket. */
static bool lower_cleanup_retire_iterator(LowerFunction *f, XrLirBlock block, uint32_t frontier) {
    Lower *c = f->owner;
    const XrXirInstruction *registration = &f->source->instructions[frontier - 1];
    if (!lower_iterator_cleanup_helper(c, (uint32_t)registration->immediate)) return true;
    XrLirValue value = {0};
    if (!lower_value(f, f->source->operands[registration->args[0]], &value)) return false;
    const XrLirValueData *captured = &c->module->functions[f->function.id - 1].values[value.id - 1];
    if (captured->parameter && !captured->block) return true;
    uint32_t at = c->instruction;
    c->instruction = frontier - 1;
    XrLirInstruction retire = {.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,.operands=&value,
        .operand_count=1,.source=lower_source(c)};
    c->instruction = at;
    return lower_build(c, xr_lir_emit_effect(c->module, block, &retire));
}

/* A normal return and a failure can leave several nested loops at once.
 * Close in cleanup order, then retire the registrations in that same order. */
static bool lower_cleanup_retire_iterators(LowerFunction *f, XrLirBlock block, uint32_t retire, uint32_t target) {
    while (retire && retire != target) {
        uint32_t parent = 0;
        if (!lower_cleanup_parent(f, retire, &parent) ||
            !lower_cleanup_retire_iterator(f, block, retire)) return false;
        retire = parent;
    }
    return true;
}

static bool lower_fail_cleanup(LowerFunction *, uint32_t, uint32_t, uint32_t);
static bool lower_continue_cleanup(LowerFunction *, uint32_t, uint32_t);
/* Runs the cleanup code from FRONTIER up to TARGET. On an exit of source
 * block LANDED - 1 a body that lands its own failures returns them to a
 * failure edge that escalates OUTER, the exit's status; LANDED 0 runs the
 * calls without edges. */
static bool lower_cleanup_unwind_from(LowerFunction *f, XrLirBlock block, uint32_t frontier, uint32_t target,
    uint32_t landed, uint32_t outer) {
    uint32_t retire = 0;
    while (frontier != target) {
        uint32_t parent;
        /* A registration inside a try body leaves normally as any other. */
        if (!lower_cleanup_parent(f, frontier, &parent)) return false;
        const XrXirInstruction *registration = &f->source->instructions[frontier - 1];
        bool directory = lower_directory_cleanup_call(f->owner, (uint32_t)registration->immediate) != NULL;
        uint32_t body = (uint32_t)registration->immediate;
        bool splits = landed && !directory && body < f->owner->source->function_count && lower_may_cancel(f->owner, body);
        if (splits && retire) {
            if (!lower_cleanup_retire_iterators(f, block, retire, frontier) ||
                !lower_continue_cleanup(f, landed - 1, frontier)) return false;
            block = f->blocks[landed - 1];
            retire = 0;
        }
        if (!lower_cleanup_call(f, block, frontier, (LowerCleanupTransfer){0})) return false;
        if (!retire && lower_iterator_cleanup_helper(f->owner, body)) retire = frontier;
        if (splits) {
            if (!lower_fail_cleanup(f, landed - 1, parent, outer)) return false;
            block = f->blocks[landed - 1];
        }
        /* A close is masked. Only the poll after the final close can cancel. */
        if (landed && directory && (!parent || !lower_directory_cleanup_call(f->owner,
                (uint32_t)f->source->instructions[parent - 1].immediate))) {
            XrLirInstruction poll = {.op=XR_LIR_HOST_DIRECTORY_CLEANUP_POLL, .type=XR_LIR_UNIT,
                .source=lower_source(f->owner)};
            if (!lower_build(f->owner, xr_lir_emit_effect(f->owner->module, block, &poll)) ||
                !lower_fail_cleanup(f, landed - 1, parent, outer)) return false;
            block = f->blocks[landed - 1];
        }
        frontier = parent;
    }
    return lower_cleanup_retire_iterators(f, block, retire, target);
}
static bool lower_cleanup_unwind(LowerFunction *f, XrLirBlock block, uint32_t frontier, uint32_t target) {
    return lower_cleanup_unwind_from(f, block, frontier, target, 0, 0);
}

/* Marks the cleanup code a business error's propagation runs. A panic
 * there replaces the error, and the report of the panic names it. An error
 * whose local representation has no error metadata, as some a handler in
 * the same function receives, leaves its cleanup code unmarked. */
static bool lower_replaced_error(LowerFunction *f, XrLirBlock block, uint32_t error, bool *entered) {
    Lower *c = f->owner;
    XrLirValue value = {0};
    XrLirLiteral metadata = {0};
    XrLirInstruction mark = {.op = XR_LIR_REPLACED_ERROR_LEAVE, .type = XR_LIR_UNIT, .source = lower_source(c)};
    if (error) {
        XrLirRecordIdentity identity = {0};
        if (!lower_value(f, error, &value)) return false;
        XrLirType type = c->module->functions[f->function.id - 1].values[value.id - 1].type;
        if (!xr_lir_error_sum_identity(c->module, type, &identity)) return true;
        if (!lower_build(c, xr_lir_error_literal(c->module, type, &metadata))) return false;
        mark = (XrLirInstruction){.op = XR_LIR_REPLACED_ERROR_ENTER, .type = XR_LIR_UNIT,
            .operands = &value, .operand_count = 1, .bits = metadata.id, .source = mark.source};
    } else if (!*entered) return true;
    *entered = error != 0;
    return lower_build(c, xr_lir_emit_effect(c->module, block, &mark));
}

static bool lower_cleanup_exit(LowerFunction *f, uint32_t block, const XrXirInstruction *term) {
    uint32_t frontier = f->source->blocks[block].frontier;
    if (!frontier) return true;
    uint32_t target = 0;
    if (term->op == XR_XIR_CLEANUP_LEAVE || term->op == XR_XIR_CLEANUP_ERROR)
        target = (uint32_t)term->immediate;
    else if (term->op != XR_XIR_RETURN && term->op != XR_XIR_THROW && term->op != XR_XIR_PANIC_ERROR) return true;
    if (term->op == XR_XIR_PANIC_ERROR) return true;
    /* There a panic in the cleanup code replaces the error it propagates,
     * and the report of the panic names that error. */
    bool replaced = frontier != target &&
        (term->op == XR_XIR_THROW || term->op == XR_XIR_CLEANUP_ERROR);
    bool entered = false;
    if (replaced && !lower_replaced_error(f, f->blocks[block], term->args[0], &entered)) return false;
    bool escalates = lower_can_cancel(f);
    uint32_t outer = term->op == XR_XIR_THROW || term->op == XR_XIR_CLEANUP_ERROR;
    if (!lower_cleanup_unwind_from(f, f->blocks[block], frontier, target,
            escalates ? block + 1 : 0, outer))
        return false;
    return !replaced || lower_replaced_error(f, f->blocks[block], 0, &entered);
}

/* Guard successors share the live block owners. The failure edge retires
 * them after the defers and the normal edge resumes with the same owners. */
typedef struct LowerGuardOwners {
    uint32_t *forward;
    XrLirValue *values;
    XrLirType *types;
    uint32_t count, original_count;
    uint32_t class_receiver; /* The method's existing retained copy, if any. */
    XrLirType class_parameter_type; /* At most one owner of the receiver's plan at a block entry. */
    bool byte_results, net_handles;
} LowerGuardOwners;

static bool lower_guard_owners(LowerFunction *f, XrLirBlock entry, LowerGuardOwners *owners) {
    Lower *c = f->owner;
    const XrLirFunctionData *function = &c->module->functions[f->function.id - 1];
    owners->original_count = function->value_count;
    if (!owners->original_count) return true;
    owners->forward = lower_alloc(c, function->value_count, sizeof(*owners->forward));
    if (!owners->forward) return false;
    xr_lir_internal_block_live_owners(c->module, function, &function->blocks[entry.id - 1], owners->forward);
    bool class_owner = false;
    for (uint32_t v = 0; v < function->value_count; ++v) {
        if (!owners->forward[v]) continue;
        const XrLirValueData *value = &function->values[v];
        bool receiver = ((v + 1 == owners->class_receiver ||
                (value->parameter && value->block == entry.id && value->type == owners->class_parameter_type)) &&
            xr_lir_class_payload(c->module, value->type, NULL));
        bool bytes = owners->byte_results && xr_lir_nullable_bytes(c->module, value->type);
        if (value->held || (receiver ? class_owner :
                !(owners->net_handles && xr_lir_net_argument_storage(c->module,value->type)) && !bytes && value->type != XR_LIR_STRING && !xr_lir_channel_endpoint(value->type) &&
                !xr_lir_iterator_handle(value->type) && !xr_lir_channel_pair(c->module, value->type) &&
                !xr_lir_string_receive_layout(c->module, value->type)))
            return lower_unsupported(c, "guarded cleanup with an unsupported live owner");
        class_owner |= receiver;
        ++owners->count;
    }
    if (!owners->count) return true;
    owners->values = lower_alloc(c, owners->count, sizeof(*owners->values));
    owners->types = lower_alloc(c, owners->count, sizeof(*owners->types));
    if (!owners->values || !owners->types) return false;
    for (uint32_t v = 0, i = 0; v < function->value_count; ++v) {
        if (!owners->forward[v]) continue;
        owners->values[i] = (XrLirValue){c->module,f->function.id,v + 1};
        owners->types[i++] = function->values[v].type;
    }
    return true;
}

static void lower_guard_forward(const LowerGuardOwners *owners, XrLirValue *values, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t id = values[i].id;
        if (id && id <= owners->original_count && owners->forward[id - 1])
            values[i].id = owners->forward[id - 1];
    }
}

static bool lower_guard_release_tasks(LowerFunction *, uint32_t, XrLirBlock, XrLirSource, uint32_t);

/* A group that has drained or failed to open no longer has its own
 * cleanup to run. Carry the live owners to the outer landing, skipping
 * the checked result's failure word when the observer supplied one. */
static bool lower_scope_landing(LowerFunction *f, uint32_t b, XrLirBlock cleanup, uint32_t offset,
    const LowerGuardOwners *owners, XrLirInstruction raise) {
    Lower *c = f->owner;
    uint32_t frontier = f->source->blocks[b].frontier, outer = frontier;
    if (frontier < f->source->instruction_count && f->source->instructions[frontier].op == XR_XIR_SCOPE_BEGIN) {
        if (!lower_cleanup_parent(f, frontier, &outer)) return false;
    }
    XrLirBlock landing = {0};
    XrLirType *types = lower_alloc(c, (size_t)owners->count + 1, sizeof(*types));
    XrLirValue *carried = lower_alloc(c, (size_t)owners->count + 1, sizeof(*carried));
    bool good = types && carried;
    if (good) types[0] = XR_LIR_U8;
    for (uint32_t a = 0; good && a < owners->count; ++a) {
        types[a + 1] = owners->types[a];
        good = lower_build(c, xr_lir_block_parameter(c->module, cleanup, a + offset, &carried[a]));
    }
    good = good && lower_build(c, xr_lir_add_block(c->module, f->function, types, owners->count + 1, &landing)) &&
        lower_fail_shapes(f, landing, owners->values, owners->count, 1) &&
        lower_fail_landing_from(f, b, landing, types, owners->values, owners->count, outer, LOWER_FAIL_NO_OUTER, false);
    raise.edge_count = 1;
    raise.edges[0] = (XrLirEdge){landing, carried, owners->count};
    good = good && lower_build(c, xr_lir_set_terminator(c->module, cleanup, &raise));
    xr_free(carried);
    xr_free(types);
    return good;
}

static bool lower_checked_managed(LowerFunction *f, uint32_t block, uint32_t result,
    XrLirInstruction check, LowerGuardOwners *owners) {
    Lower *c = f->owner;
    if (!f->exits) {
        f->exits = lower_alloc(c, f->source->block_count, sizeof(*f->exits));
        if (!f->exits) return false;
    }
    XrLirBlock entry = f->blocks[block], normal = {0}, failure = {0};
    uint32_t frontier = f->source->blocks[block].frontier;
    uint32_t role = lower_cleanup_role(f, frontier);
    XrLirSource source = check.source;
    XrLirValue fault;
    XrLirType *types = lower_alloc(c, (size_t)owners->count + 1, sizeof(*types));
    if (!types) return false;
    uint32_t produced = check.type != XR_LIR_UNIT;
    types[0] = check.type;
    if (owners->count) memcpy(types + 1, owners->types, owners->count * sizeof(*types));
    bool added = lower_build(c, xr_lir_add_block(c->module, f->function, types + 1 - produced,
        owners->count + produced, &normal));
    types[0] = XR_LIR_U64;
    added = added && lower_build(c, xr_lir_add_block(c->module, f->function, types, owners->count + 1, &failure));
    xr_free(types);
    if (!added ||
        (produced && !lower_build(c, xr_lir_block_parameter(c->module, normal, 0, &f->values[result]))) ||
        !lower_build(c, xr_lir_block_parameter(c->module, failure, 0, &fault)) ||
        !lower_build(c, xr_lir_internal_cleanup_block(c->module, entry, role, 0, NULL, 0)) ||
        !lower_build(c, xr_lir_internal_cleanup_block(c->module, failure, role, 0, NULL, 0))) return false;
    for (uint32_t a = 0; a < owners->count; ++a) {
        if (owners->types[a] != XR_LIR_ARRAY) continue;
        const XrLirArrayShape shape = {c->module->functions[f->function.id - 1]
            .values[owners->values[a].id - 1].array_element};
        XrLirValue continued, retired;
        if (!lower_build(c, xr_lir_block_parameter(c->module, normal, a + produced, &continued)) ||
            !lower_build(c, xr_lir_block_parameter(c->module, failure, a + 1, &retired)) ||
            !lower_build(c, xr_lir_set_array_shape(c->module, continued, &shape)) ||
            !lower_build(c, xr_lir_set_array_shape(c->module, retired, &shape))) return false;
    }
    check.edge_count = 2;
    check.edges[0] = (XrLirEdge){normal, owners->values, owners->count};
    check.edges[1] = (XrLirEdge){failure, owners->values, owners->count};
    bool scoped = check.op == XR_LIR_SCOPE_AWAIT_RESULT;
    /* Recovered callbacks own their own status edges. After the group
     * drains, its failure runs them on the outer landing. */
    bool landed = scoped && lower_can_cancel(f);
    const XrLirValue *group = check.operands;
    if (!lower_build(c, xr_lir_set_terminator(c->module, entry, &check))) return false;
    if (scoped) {
        XrLirInstruction drain = {.op=XR_LIR_SCOPE_DRAIN_SUBMIT,
            .type=XR_LIR_UNIT,.source=source,.operands=group,.operand_count=1};
        if (!lower_build(c,xr_lir_emit_effect(c->module,failure,&drain))) return false;
    }
    if (!landed && !lower_cleanup_unwind(f, failure, frontier, 0)) return false;
    for (uint32_t a = 0; a < owners->count; ++a) {
        XrLirValue retired, continued;
        if (!lower_build(c, xr_lir_block_parameter(c->module, normal, a + produced, &continued)) ||
            !lower_build(c, xr_lir_block_parameter(c->module, failure, a + 1, &retired))) return false;
        owners->forward[owners->values[a].id - 1] = continued.id;
        if (landed) continue;
        XrLirInstruction drop = {.op=lower_drop_operation(owners->types[a]),.type=XR_LIR_UNIT,
            .operands=&retired,.operand_count=1,.source=source};
        if (!lower_build(c, xr_lir_emit_effect(c->module, failure, &drop))) return false;
    }
    if (check.op == XR_LIR_CHECKED_TASK_AGGREGATE &&
        !lower_guard_release_tasks(f, block, failure, source, 0)) return false;
    XrLirInstruction rethrow = {.op=scoped ? XR_LIR_SCOPE_RAISE_DRAINED : XR_LIR_MANAGED_FAILURE,
        .type=XR_LIR_UNIT,.bits=scoped ? 0 : xr_lir_managed_failure_mode(check.op),
        .operands=scoped ? group : &fault,.operand_count=1,.source=source};
    if (!(landed ? lower_scope_landing(f, block, failure, 1, owners, rethrow) :
            lower_build(c, xr_lir_set_terminator(c->module, failure, &rethrow)))) return false;
    lower_guard_forward(owners, f->values, f->source->parameter_count + f->source->instruction_count);
    lower_guard_forward(owners, f->current, f->cell_count);
    f->blocks[block] = normal;
    return true;
}

static bool lower_persistent_task(const LowerFunction *, uint32_t);

/* The predecessor proof identifies the incoming Task owner prefix.
 * Only constructors before LIMIT in B extend it. RETAINED is transferred. */
static bool lower_task_releases(LowerFunction *f, uint32_t b, uint32_t limit, XrLirBlock into, XrLirOp op,
    XrLirSource source, uint32_t retained) {
    if (!f->local_tasks) return true;
    uint32_t incoming = f->task_predecessors[b].incoming, rank = f->next[b];
    for (uint32_t n = 0; n <= rank; ++n) {
        if (!incoming) n = rank;
        const XrXirBlock *block = &f->source->blocks[f->order[n]];
        uint32_t end = n == rank ? limit : block->first + block->count;
        for (uint32_t i = block->first; i < end; ++i) {
            if (!lower_persistent_task(f, i)) continue;
            XrLirValue task = f->values[f->source->parameter_count + i];
            if (task.id != retained) {
                XrLirInstruction release = {.op=op,.type=XR_LIR_UNIT,.source=source,.operands=&task,.operand_count=1};
                if (!lower_build(f->owner, xr_lir_emit_effect(f->owner->module, into, &release)))
                    return false;
            }
            if (n != rank && !--incoming) break;
        }
    }
    XR_DCHECK(!incoming, "release consumes its proven incoming task prefix");
    return true;
}
static bool lower_guard_release_tasks(LowerFunction *f, uint32_t b, XrLirBlock cleanup,
    XrLirSource source, uint32_t retained) {
    return lower_task_releases(f, b, f->owner->instruction, cleanup, XR_LIR_TASK_UNWIND_RELEASE, source, retained);
}

static bool lower_guard_split(LowerFunction *f, uint32_t b, XrLirInstruction *probe,
    XrLirOp failure_op, LowerGuardOwners *owners, bool forward) {
    Lower *c = f->owner;
    uint32_t frontier = f->source->blocks[b].frontier, role = lower_cleanup_role(f, frontier);
    XrLirBlock entry = f->blocks[b], cleanup = {0}, normal = {0};
    XrLirValue pending = {0};
    bool deadline = xr_lir_test_deadline_guard(probe->op, probe->bits);
    bool scope_body_failure = probe->op == XR_LIR_SCOPE_SUBMIT_FAILED || probe->op == XR_LIR_SCOPE_AWAIT_UNIT;
    bool scope_join = probe->op == XR_LIR_SCOPE_JOIN_CHECK || probe->op == XR_LIR_SCOPE_OPEN_FAILED || scope_body_failure;
    bool scope_sleep = failure_op == XR_LIR_SLEEP_RAISE && frontier < f->source->instruction_count &&
        f->source->instructions[frontier].op == XR_XIR_SCOPE_BEGIN;
    bool scope_open = probe->op == XR_LIR_SCOPE_OPEN_FAILED;
    XrLirValue group = {0};
    if (scope_sleep && !lower_value(f, f->source->parameter_count + frontier, &group)) return false;
    if (!f->exits) {
        f->exits = lower_alloc(c, f->source->block_count, sizeof(*f->exits));
        if (!f->exits) return false;
    }
    if (!lower_build(c, xr_lir_emit_value(c->module, entry, probe, &pending)) ||
        !lower_build(c, xr_lir_add_block(c->module, f->function, owners->types, owners->count, &normal)) ||
        !lower_build(c, xr_lir_add_block(c->module, f->function, owners->types, owners->count, &cleanup)) ||
        ((!deadline || role) &&
            (!lower_build(c, xr_lir_internal_cleanup_block(c->module, entry, role, 0, NULL, 0)) ||
             !lower_build(c, xr_lir_internal_cleanup_block(c->module, cleanup, role, 0, NULL, 0))))) return false;
    XrLirInstruction branch = {.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,.operand_count=1,.operands=&pending,
        .edge_count=2,.edges={{.target=cleanup,.argument_count=owners->count,.arguments=owners->values},
            {.target=normal,.argument_count=owners->count,.arguments=owners->values}},.source=probe->source};
    if (!lower_build(c, xr_lir_set_terminator(c->module, entry, &branch))) return false;
    XrLirValue open_failure[2] = {{0}};
    if (scope_open) {
        open_failure[0] = probe->operands[0];
        XrLirInstruction take = {.op=XR_LIR_SCOPE_OPEN_STATUS,.type=XR_LIR_I64,
            .source=probe->source,.operands=open_failure,.operand_count=1};
        if (!lower_build(c, xr_lir_emit_value(c->module,cleanup,&take,&open_failure[1]))) return false;
    }
    if (scope_sleep || scope_body_failure) {
        XrLirInstruction drain = {.op=scope_sleep ? XR_LIR_SCOPE_DRAIN_SLEEP : XR_LIR_SCOPE_DRAIN_SUBMIT,.type=XR_LIR_UNIT,
            .source=probe->source,.operands=scope_sleep ? &group : probe->operands,.operand_count=1};
        if (!lower_build(c, xr_lir_emit_effect(c->module, cleanup, &drain))) return false;
        failure_op = XR_LIR_SCOPE_RAISE_DRAINED;
    }
    /* In a function a panic handler can be active in, a timed scope's
     * failure exit lands as a failure point outside the group does: the
     * landing runs the cleanup code and retires the owners. */
    bool landed = (failure_op == XR_LIR_SCOPE_RAISE_DRAINED || failure_op == XR_LIR_SCOPE_RAISE_OPEN) &&
        lower_can_cancel(f);
    if (!landed && !lower_cleanup_unwind(f,cleanup,frontier,0)) return false;
    for (uint32_t a = 0; a < owners->count; ++a) {
        XrLirValue failed, continued;
        if (!lower_build(c, xr_lir_block_parameter(c->module, normal, a, &continued)) ||
            (!landed && !lower_build(c, xr_lir_block_parameter(c->module, cleanup, a, &failed)))) return false;
        owners->forward[owners->values[a].id - 1] = continued.id;
        if (landed) continue;
        XrLirInstruction drop = {.op=lower_drop_operation(owners->types[a]),.type=XR_LIR_UNIT,
            .operands=&failed,.operand_count=1,.source=probe->source};
        if (!lower_build(c, xr_lir_emit_effect(c->module,cleanup,&drop))) return false;
    }
    bool awaiting = failure_op == XR_LIR_TASK_AWAIT_RAISE;
    if (!landed && !lower_guard_release_tasks(f,b,cleanup,probe->source,awaiting ? probe->operands[0].id : 0)) {
        return false;
    }
    XrLirInstruction raise = {.op=failure_op,
        .type=XR_LIR_UNIT,.source=probe->source,
        .operands=awaiting ? probe->operands : NULL,.operand_count=awaiting};
    if (deadline) raise.bits = XR_LIR_TEST_DEADLINE_GUARD;
    for (uint32_t p = 0; awaiting && p < f->source->parameter_count; ++p)
        if (f->values[p].id == probe->operands[0].id) raise.bits = XR_LIR_AWAIT_BORROWED;
    if (scope_sleep || scope_join) {
        raise.operands = scope_sleep ? &group : probe->operands;
        raise.operand_count = 1;
    }
    if (scope_open) {
        raise.operands = open_failure;
        raise.operand_count = 2;
    }
    if (!landed && (scope_sleep || scope_join) && !lower_lexical_unwind(f, cleanup)) return false;
    if (!(landed ? lower_scope_landing(f, b, cleanup, 0, owners, raise) :
            lower_build(c, xr_lir_set_terminator(c->module, cleanup, &raise)))) return false;
    if (forward && owners->count) {
        lower_guard_forward(owners, f->values, f->source->parameter_count + f->source->instruction_count);
        lower_guard_forward(owners, f->current, f->cell_count);
    }
    f->blocks[b] = normal;
    return true;
}

static LowerGuardOwners lower_class_cleanup_owners(const LowerFunction *f, uint32_t block, bool allow_counted) {
    uint32_t frontier = f->source->blocks[block].frontier;
    if (!frontier || !lower_class_release_chain(f->owner, f->source, frontier, allow_counted)) return (LowerGuardOwners){0};
    return (LowerGuardOwners){.class_receiver=f->values[0].id,
        .class_parameter_type=lower_type(f->owner, f->source->parameters[0])};
}

/* Latch the winning request before running lexical cleanup. */
static bool lower_cleanup_guard_edge(LowerFunction *f, uint32_t b, const XrXirInstruction *channel) {
    XrLirInstruction probe = {.op=XR_LIR_TASK_BEGIN_CANCEL_UNWIND,.type=XR_LIR_I1,.source=lower_source(f->owner)};
    XrLirValue args[2];
    XrLirOp failure = XR_LIR_TASK_RAISE_CANCEL;
    if (channel) {
        bool receive = channel->op == XR_XIR_CHANNEL_RECV;
        const uint32_t *inputs = receive ? channel->args : f->source->operands + channel->args[0];
        if (!lower_value(f, inputs[0], &args[0]) || (!receive && !lower_value(f, inputs[1], &args[1]))) return false;
        probe.op = receive ? XR_LIR_CHANNEL_RECV_DISCARD_GUARD : XR_LIR_CHANNEL_SEND_GUARD;
        probe.operands = args;
        probe.operand_count = receive ? 1 : 2;
        failure = XR_LIR_CHANNEL_SEND_RAISE;
    }
    LowerGuardOwners owners = channel ? (LowerGuardOwners){0} : lower_class_cleanup_owners(f, b, false);
    bool ok = lower_guard_owners(f, f->blocks[b], &owners) &&
        lower_guard_split(f,b,&probe,failure,&owners,true);
    xr_free(owners.types);
    xr_free(owners.values);
    xr_free(owners.forward);
    return ok;
}
