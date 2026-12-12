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
        f->blocks[0].frontier || f->blocks[0].panic || f->result != XR_XIR_UNIT ||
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
        f->blocks[0].frontier || f->blocks[0].panic || f->instruction_count != 6 ||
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
        f->blocks[0].frontier || f->blocks[0].panic) return false;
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
        uint32_t parent, handler;
        if (xr_xir_cleanup_frontier(f, frontier, &parent, &handler) != XR_XIR_OK || handler ||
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

/* The verified module read supplies an already initialized Atomic handle.
 * Its immutable slot cannot substitute a different owner between the read
 * and the intrinsic. Neither operation invokes guest code. */
static bool lower_cleanup_atomic_slot(const Lower *c, const XrXirInstruction *op) {
    const XrXirDeclarations *d = c->source->declarations;
    if (!op || op->op != XR_XIR_SLOT_LOAD || op->immediate < 0 || (uint64_t)op->immediate >= d->slot_count)
        return false;
    const XrXirSlot *slot = &d->slots[op->immediate];
    return !slot->mutable && slot->type == op->type && lower_cleanup_scalar(xr_xir_atomic_element(c->source->types, slot->type));
}

/* A captured binding is read in the callback, after all intervening stores. */
static const XrXirInstruction *lower_directory_cleanup_call(const Lower *c, uint32_t function) {
    const XrXirFunctionIdentity *ids = c->source->declarations->functions;
    if (function >= c->source->function_count || !ids[function].cleanup_owner) return NULL;
    const XrXirFunction *body = &c->source->functions[function];
    if (body->block_count != 1 || body->blocks[0].frontier || body->blocks[0].panic ||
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

static const XrXirInstruction *lower_pipe_cleanup_call(const Lower *c, uint32_t function) {
    const XrXirFunctionIdentity *ids = c->source->declarations->functions;
    if (function >= c->source->function_count || !ids[function].cleanup_owner) return NULL;
    const XrXirFunction *body = &c->source->functions[function];
    if (body->block_count != 1 || body->blocks[0].frontier || body->blocks[0].panic ||
        body->parameter_count != 2 || body->consume_parameter_count || body->result != XR_XIR_UNIT ||
        !lower_empty_error(body->error_type) || body->operand_count != 2) return NULL;
    uint32_t read = 0;
    for (uint32_t p = 0; p < 2; ++p) {
        uint32_t value = p;
        if (body->parameters[p] != XR_XIR_I64) {
            if (xr_xir_cell_element(c->source->types, body->parameters[p]) != XR_XIR_I64 ||
                read >= body->instruction_count) return NULL;
            const XrXirInstruction *load = &body->instructions[read];
            if (load->op != XR_XIR_CELL_READ || load->args[0] != p || load->type != XR_XIR_I64) return NULL;
            value = 2 + read++;
        }
        if (body->operands[p] != value) return NULL;
    }
    if (body->instruction_count != read + 2) return NULL;
    const XrXirInstruction *op = &body->instructions[read];
    if (op[1].op != XR_XIR_RETURN || op->op != XR_XIR_CALL || op->type != XR_XIR_BOOL ||
        op->args[0] || op->args[1] != 2 || op->immediate < 0 ||
        (uint64_t)op->immediate >= c->source->function_count) return NULL;
    const uint32_t callee = (uint32_t)op->immediate;
    uint32_t fields[2];
    return ids[callee].native_callable == XR_NATIVE_CALLABLE_OS_EXEC_PIPE_CLOSE &&
        lower_host_abi(c, callee, fields) == XR_NATIVE_HOST_PIPE_CLOSE ? op : NULL;
}

/* This subset has no guest panic port. Output, string formatting and string
 * concatenation fail only through the host failure policy, as allocation does:
 * they never reach a guest panic landing. String values are owners the
 * ordinary ownership pass retires on every exit. */
static bool lower_cleanup_safe(Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    uint32_t function = (uint32_t)(f - c->source->functions);
    switch (op->op) {
    case XR_XIR_TASK_LOCAL_LOOKUP: case XR_XIR_TASK_LOCAL_PUSH: case XR_XIR_TASK_LOCAL_POP: case XR_XIR_TASK_IS_MAIN:
    case XR_XIR_CONTEXT_CAPTURE: case XR_XIR_CONTEXT_SPREAD:
        return true;
    case XR_XIR_CHANNEL_CLOSE:
        return lower_cleanup_channel_closer(c, f);
    case XR_XIR_SLOT_LOAD:
        return lower_cleanup_atomic_slot(c, op) || xir_task_local_key_type(c->source->types, op->type);
    case XR_XIR_CLASS_NEW:
        return xir_task_local_key_type(c->source->types,op->type) ||
            xir_context_type(c->source->types,op->type);
    case XR_XIR_CLASS_GET:
        return xir_task_local_key_type(c->source->types,xr_xir_operand_type(f,op->args[0])) ||
            lower_cleanup_atomic_field(c, f, op);
    case XR_XIR_ATOMIC_LOAD: case XR_XIR_ATOMIC_STORE: {
        if (!op->args[1] || op->args[0] >= f->operand_count) return false;
        const XrXirInstruction *owner = lower_place_definition(f, f->operands[op->args[0]]);
        return lower_cleanup_atomic_field(c, f, owner) || lower_cleanup_atomic_slot(c, owner);
    }
    case XR_XIR_LOCAL_READ: case XR_XIR_LOCAL_WRITE: case XR_XIR_LOCAL_UNINIT:
        /* Verified slot initialization and reads never invoke guest code. */
        return true;
    case XR_XIR_LOCAL_NEW: case XR_XIR_CONST_BOOL: case XR_XIR_CONST_INT: case XR_XIR_PHI:
    case XR_XIR_ADD_INT: case XR_XIR_SUB_INT: case XR_XIR_MUL_INT:
        return lower_cleanup_scalar(op->type);
    case XR_XIR_CONST_STRING:
        return op->type == XR_XIR_STRING;
    case XR_XIR_TO_STRING: {
        XrXirType from = xr_xir_operand_type(f, op->args[0]);
        return op->type == XR_XIR_STRING && (from == XR_XIR_I64 || from == XR_XIR_F64);
    }
    case XR_XIR_CONCAT_STRING:
        return op->type == XR_XIR_STRING && xr_xir_operand_type(f, op->args[0]) == XR_XIR_STRING &&
            xr_xir_operand_type(f, op->args[1]) == XR_XIR_STRING;
    case XR_XIR_SCALAR_COPY: case XR_XIR_COPY:
        return lower_cleanup_scalar(op->type) || lower_cleanup_cell(c, op->type) || op->type == XR_XIR_STRING;
    case XR_XIR_ARRAY_NEW:
        return op->args[1] == 0;
    case XR_XIR_ARRAY_LEN:
        return true;
    case XR_XIR_VIEW_CLEANUP:
        /* Retiring a temporary view loan releases only the recorded loan. */
        return true;
    case XR_XIR_CELL_PLACE: {
        const XrXirInstruction *cell = lower_place_definition(f, op->args[0]);
        return cell && cell->op == XR_XIR_CELL_NEW && lower_type(c, cell->type) == XR_LIR_ARRAY_CELL;
    }
    case XR_XIR_CELL_NEW:
        return lower_cleanup_cell(c, op->type) || lower_type(c, op->type) == XR_LIR_ARRAY_CELL;
    case XR_XIR_CELL_READ: {
        XrXirType type = xr_xir_operand_type(f, op->args[0]);
        const XrXirInstruction *cell = lower_place_definition(f, op->args[0]);
        if (cell && cell->op == XR_XIR_CELL_NEW && cell->args[0] < f->parameter_count &&
            cell->type == type && xr_xir_cell_element(c->source->types, type) == op->type &&
            f->parameters[cell->args[0]] == op->type &&
            xr_xir_declared_parameter_mode(c->source->types, op->type, f->consume_parameters,
                f->consume_parameter_count, cell->args[0]) == XR_PARAM_READ &&
            lower_net_task_argument(c, op->type, lower_type(c, op->type))) return true;
        return lower_cleanup_cell(c, type) || lower_type(c, type) == XR_LIR_ARRAY_CELL;
    }
    case XR_XIR_CELL_WRITE:
        return lower_cleanup_cell(c, xr_xir_operand_type(f, op->args[0]));
    case XR_XIR_EQUAL: case XR_XIR_EQ_INT: case XR_XIR_NE_INT:
    case XR_XIR_LT_INT: case XR_XIR_LE_INT: case XR_XIR_GT_INT: case XR_XIR_GE_INT:
        return lower_cleanup_scalar(xr_xir_operand_type(f, op->args[0]));
    case XR_XIR_ENUM_NEW:
        return (lower_exact_error_bound(c, function, op->type) && lower_is_plain_error_enum(c, op->type)) ||
            (xr_xir_nominal_native_ordering(c->source->types, op->type) && lower_cleanup_class_receiver(c, f));
    case XR_XIR_NULLABLE_IS_SOME:
        return xr_xir_type_is_nullable(c->source->types, xr_xir_operand_type(f, op->args[0]));
    case XR_XIR_NULLABLE_SOME: case XR_XIR_NULLABLE_NONE:
        return xr_xir_nominal_native_ordering(c->source->types, xr_xir_nullable_element(c->source->types, op->type)) &&
            lower_cleanup_class_receiver(c, f);
    case XR_XIR_PRINT:
        /* PRINT formats its own operands; a display conversion is not in this subset. */
        if (!op->args[1] || op->args[0] > f->operand_count || op->args[1] > f->operand_count - op->args[0])
            return false;
        for (uint32_t a = 0; a < op->args[1]; ++a)
            if (!lower_print_direct(xr_xir_operand_type(f, f->operands[op->args[0] + a]))) return false;
        return true;
    case XR_XIR_RETURN:
        return f->result == XR_XIR_UNIT || lower_cleanup_scalar(f->result);
    case XR_XIR_THROW:
        return lower_function_error(c, function) &&
            lower_exact_error_bound(c, function, xr_xir_operand_type(f, op->args[0]));
    case XR_XIR_JUMP: case XR_XIR_BRANCH:
    case XR_XIR_CLEANUP_REGISTER: case XR_XIR_CLEANUP_LEAVE:
        return true;
    default:
        return false;
    }
}

/* A direct scalar helper can also be called from a masked cleanup when every
 * operation is already safe there. Its explicit checks see the caller's mask. */
static bool lower_cleanup_direct_call(Lower *c,uint32_t target,bool masked,uint32_t depth,uint32_t *work) {
    if(depth==64 || target>=c->source->function_count || !*work) return false;
    const XrXirFunction *f=&c->source->functions[target];
    if (!f->block_count) {
        uint32_t fields[2];
        return lower_host_abi(c, target, fields) == XR_NATIVE_HOST_PROCESS_EXIT;
    }
    if(f->block_count!=1 || !f->instruction_count || f->instruction_count>*work ||
        f->instructions[f->instruction_count-1].op!=XR_XIR_RETURN) return false;
    *work-=f->instruction_count;
    bool safe=true;
    for(uint32_t i=0;i+1<f->instruction_count && safe;++i) {
        const XrXirInstruction *inner=&f->instructions[i];
        if(inner->op==XR_XIR_CALL && inner->immediate>=0 && (uint64_t)inner->immediate<c->source->function_count)
            safe=lower_cleanup_direct_call(c,(uint32_t)inner->immediate,masked,depth+1,work);
        else safe=(masked && inner->op==XR_XIR_TASK_CHECK_CANCELLED) || lower_cleanup_safe(c,f,inner);
    }
    return safe;
}

/* Whether `test` compares `value` with the constant zero, and so which branch
 * edge leaves the comparison only when `value` is nonzero. The predicate is
 * the one the comparison lowers to: EQUAL carries its negation. */
static bool lower_cleanup_zero_test(const XrXirFunction *f, uint32_t test, uint32_t value, uint32_t *nonzero) {
    const XrXirInstruction *compare = lower_place_definition(f, test);
    if (!compare || (compare->op != XR_XIR_EQ_INT && compare->op != XR_XIR_EQUAL && compare->op != XR_XIR_NE_INT) ||
        xr_xir_operand_type(f, compare->args[0]) != XR_XIR_I64 || xr_xir_operand_type(f, compare->args[1]) != XR_XIR_I64)
        return false;
    XrLirPredicate predicate = lower_predicate(compare);
    uint32_t other = compare->args[0] == value ? compare->args[1] : compare->args[1] == value ? compare->args[0] : value;
    const XrXirInstruction *zero = lower_place_definition(f, other);
    if (other == value || !zero || zero->op != XR_XIR_CONST_INT || zero->immediate ||
        (predicate != XR_LIR_EQ && predicate != XR_LIR_NE)) return false;
    *nonzero = predicate == XR_LIR_EQ ? 1u : 0u;
    return true;
}

/* A divisor is nonzero when it is a nonzero constant, or when the division's
 * block is reached only through the nonzero edge of a branch that compares it
 * with zero. A block with one entry is dominated by its sole predecessor, so
 * the walk follows single-entry blocks back to such a branch. Checked values
 * are single assignments: the tested value is the divisor. */
static bool lower_cleanup_nonzero(Lower *c, const XrXirFunction *f, uint32_t block, uint32_t value) {
    static const uint8_t edges[] = {0,
#define XR_XIR_OP(name, stages, rule, operands, edges, terminal) edges,
#include "../xir/xxir_ops.def"
#undef XR_XIR_OP
    };
    const XrXirInstruction *constant = lower_place_definition(f, value);
    if (constant && constant->op == XR_XIR_CONST_INT && constant->type == XR_XIR_I64 && constant->immediate)
        return true;
    for (uint32_t step = 0; step < f->block_count && block; ++step) {
        uint32_t from = UINT32_MAX, edge = 0, entries = 0;
        for (uint32_t b = 0; b < f->block_count && entries < 2; ++b) {
            const XrXirInstruction *term = &f->instructions[f->blocks[b].first + f->blocks[b].count - 1];
            uint32_t count = (term->op == XR_XIR_INVOKE || term->op == XR_XIR_TASK_AWAIT || term->op == XR_XIR_TASK_AWAIT_RESULT) ? lower_edge_count(c, f, term) : edges[term->op];
            for (uint32_t e = 0; e < count; ++e)
                if (term->targets[e] == block) { from = b; edge = e; ++entries; }
            entries += f->blocks[b].panic == block;
        }
        if (entries != 1 || from == UINT32_MAX) return false;
        const XrXirInstruction *term = &f->instructions[f->blocks[from].first + f->blocks[from].count - 1];
        uint32_t nonzero = 0;
        if (term->op == XR_XIR_BRANCH && term->targets[0] != term->targets[1] &&
            lower_cleanup_zero_test(f, term->args[0], value, &nonzero) && nonzero == edge) return true;
        block = from;
    }
    return false;
}

/* A direct leaf must also be safe before its own first registration. Each
 * registered helper is checked over its entire body by cleanup admission when
 * the owning registration puts it on the lowering queue. */
static bool lower_cleanup_direct_leaf(Lower *c, uint32_t function) {
    enum { UNKNOWN, SAFE, UNSAFE };
    if (!c->cleanup_leaves) {
        c->cleanup_leaves = lower_alloc(c, c->source->function_count, sizeof(*c->cleanup_leaves));
        if (!c->cleanup_leaves) return false;
    }
    uint8_t *proof = &c->cleanup_leaves[function];
    if (*proof != UNKNOWN) return *proof == SAFE;
    const XrXirFunction *f = &c->source->functions[function];
    bool safe = true;
    for (uint32_t b = 0; b < f->block_count && safe; ++b) {
        const XrXirBlock *block = &f->blocks[b];
        safe = !block->panic;
        for (uint32_t i = block->first; i < block->first + block->count && safe; ++i) {
            const XrXirInstruction *op = &f->instructions[i];
            /* A division whose divisor is proved nonzero cannot fault. */
            bool division = (op->op == XR_XIR_DIV_INT || op->op == XR_XIR_REM_INT) && op->type == XR_XIR_I64 &&
                lower_cleanup_nonzero(c, f, b, op->args[1]);
            safe = (division || lower_cleanup_safe(c, f, op)) &&
                !(op->op == XR_XIR_CLEANUP_REGISTER &&
                  lower_directory_cleanup_call(c, (uint32_t)op->immediate));
        }
    }
    *proof = safe ? SAFE : UNSAFE;
    return safe;
}

static bool lower_cleanup_admit(Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    if (op->immediate < 0 || (uint64_t)op->immediate >= c->source->function_count ||
        op->args[0] > f->operand_count || op->args[1] > f->operand_count - op->args[0])
        return lower_unsupported(c, "invalid cleanup registration");
    uint32_t index = (uint32_t)op->immediate;
    const XrXirFunctionIdentity *ids = c->source->declarations->functions;
    const XrXirFunction *target = &c->source->functions[index];
    if (ids[index].cleanup_owner != c->function + 1 || ids[index].module != ids[c->function].module ||
        target->result != XR_XIR_UNIT || !lower_empty_error(target->error_type) ||
        target->parameter_count != op->args[1] || !target->block_count)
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
        /* An incoming reference may denote State, even if this call
         * originated at another function's scalar frame binding. */
        if ((binding || lower_cleanup_ref(c, type)) && c->cleanup_landed && lower_source_recovered(c, index))
            c->cleanup_landed[index] = 1;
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
    if (registration->args[1] != 1) return lower_unsupported(c, "invalid Iterator cleanup capture");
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
        uint32_t parent = 0, handler = 0;
        if (!lower_cleanup_retire_iterator(f, block, retire)) return false;
        if (xr_xir_cleanup_frontier(f->source, retire, &parent, &handler) != XR_XIR_OK)
            return lower_unsupported(f->owner, "invalid cleanup frontier after unwinding");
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
    bool *directory_closed, bool *pipe_closed, bool pipe_failure_pending, uint32_t landed, uint32_t outer) {
    bool ordinary_cleanup = false, pipe_cleanup = false;
    uint32_t retire = 0;
    while (frontier != target) {
        uint32_t parent, handler;
        /* A registration inside a try body leaves normally as any other. */
        if (xr_xir_cleanup_frontier(f->source, frontier, &parent, &handler) != XR_XIR_OK ||
            (handler && !f->owner->recovery))
            return lower_unsupported(f->owner, "invalid synchronous cleanup frontier");
        const XrXirInstruction *registration = &f->source->instructions[frontier - 1];
        bool directory = lower_directory_cleanup_call(f->owner, (uint32_t)registration->immediate) != NULL;
        bool masked = directory && lower_source_recovered(f->owner, (uint32_t)(f->source - f->owner->source->functions));
        if (lower_pipe_cleanup_call(f->owner, (uint32_t)registration->immediate) &&
            !lower_source_recovered(f->owner, (uint32_t)(f->source - f->owner->source->functions))) {
            if ((!pipe_closed && !pipe_failure_pending) || ordinary_cleanup || (directory_closed && *directory_closed))
                return lower_unsupported(f->owner, "Pipe close needs its own complete cleanup exit");
            pipe_cleanup = true;
            if (pipe_closed) *pipe_closed = true;
        } else if (directory && !masked) {
            if (!directory_closed || ordinary_cleanup || pipe_cleanup)
                return lower_unsupported(f->owner, "directory cleanup requires a complete normal exit");
            *directory_closed = true;
        } else {
            if ((directory_closed && *directory_closed) || pipe_cleanup)
                return lower_unsupported(f->owner, "mixed host cleanup frontier");
            ordinary_cleanup = true;
        }
        uint32_t body = (uint32_t)registration->immediate;
        bool splits = landed && f->owner->cleanup_landed && body < f->owner->source->function_count &&
            f->owner->cleanup_landed[body];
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
            /* The close itself ignores cancellation. Poll only after the
             * last close in this run succeeded, never during an unwind. */
            if (masked && (!parent || !lower_directory_cleanup_call(f->owner,
                    (uint32_t)f->source->instructions[parent - 1].immediate))) {
                XrLirInstruction poll = {.op=XR_LIR_HOST_DIRECTORY_CLEANUP_POLL, .type=XR_LIR_UNIT,
                    .source=lower_source(f->owner)};
                if (!lower_build(f->owner, xr_lir_emit_effect(f->owner->module, block, &poll)) ||
                    !lower_fail_cleanup(f, landed - 1, parent, outer)) return false;
                block = f->blocks[landed - 1];
            }
        }
        frontier = parent;
    }
    return lower_cleanup_retire_iterators(f, block, retire, target);
}
static bool lower_cleanup_unwind(LowerFunction *f, XrLirBlock block, uint32_t frontier, uint32_t target,
    bool *directory_closed, bool *pipe_closed, bool pipe_failure_pending) {
    return lower_cleanup_unwind_from(f, block, frontier, target, directory_closed, pipe_closed, pipe_failure_pending, 0, 0);
}

static bool lower_cleanup_frame_type(const Lower *c, XrXirType type) {
    return type == XR_XIR_UNIT || lower_cleanup_scalar(type) || lower_cleanup_cell(c, type);
}


/* The first checked Array site has no earlier owning input to retire. A
 * forward-only body with one producer cannot bring a previous Array back
 * to the split. All non-scalar values belong to this result and its local
 * binding. The failure suffix can therefore run in the current activation. */
static const XrXirInstruction *lower_empty_array_site(const Lower *c, const XrXirFunction *f) {
    uint32_t function = (uint32_t)(f - c->source->functions);
    if ((c->closure_types && c->closure_types[function]) ||
        c->source->declarations->functions[function].cleanup_owner ||
        !lower_empty_error(f->error_type) || !lower_cleanup_frame_type(c, f->result))
        return NULL;
    for (uint32_t p = 0; p < f->parameter_count; ++p)
        if (!lower_cleanup_scalar(f->parameters[p])) return NULL;

    const XrXirInstruction *site = NULL;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrXirBlock *block = &f->blocks[b];
        if (block->panic || !block->count) return NULL;
        const XrXirInstruction *term = &f->instructions[block->first + block->count - 1];
        for (uint32_t e = 0; e < lower_edge_count(c, f, term); ++e)
            if (term->targets[e] <= b) return NULL;
        for (const XrXirInstruction *op = &f->instructions[block->first]; op < term; ++op) {
            if (op->op != XR_XIR_ARRAY_NEW) continue;
            if (site || op->args[1] || !block->frontier) return NULL;
            site = op;
        }
    }
    if (!site || !lower_array_element(c, site->type)) return NULL;
    for (uint32_t i = 0; i < f->instruction_count; ++i) {
        const XrXirInstruction *op = &f->instructions[i];
        if (op == site || lower_cleanup_frame_type(c, op->type)) continue;
        if (op->op == XR_XIR_CELL_NEW &&
            xr_xir_cell_element(c->source->types, op->type) == site->type) continue;
        if ((op->op == XR_XIR_CELL_READ || op->op == XR_XIR_CELL_PLACE) && op->type == site->type)
            continue;
        return NULL;
    }
    return site;
}

static const XrXirInstruction *lower_allocation_cleanup_print(const Lower *c, uint32_t role) {
    if (role >= c->source->function_count || !c->source->declarations->functions[role].cleanup_owner)
        return NULL;
    const XrXirFunction *body = &c->source->functions[role];
    if (body->block_count != 1 || body->blocks[0].frontier || body->blocks[0].panic ||
        body->parameter_count > 1 || body->result != XR_XIR_UNIT || !lower_empty_error(body->error_type) ||
        body->instruction_count < 2 || body->instruction_count > 3 || body->operand_count != 1)
        return NULL;
    const XrXirInstruction *first = body->instructions;
    const XrXirInstruction *print = first + (body->instruction_count - 2);
    if (print->op != XR_XIR_PRINT || print->args[0] || print->args[1] != 1 || print[1].op != XR_XIR_RETURN)
        return NULL;
    if (print == first)
        return body->parameter_count == 1 && body->parameters[0] == XR_XIR_I64 &&
            !body->operands[0] ? print : NULL;
    if (first->type != XR_XIR_I64 || body->operands[0] != body->parameter_count) return NULL;
    if (first->op == XR_XIR_CONST_INT) return body->parameter_count ? NULL : print;
    return first->op == XR_XIR_CELL_READ && !first->args[0] && body->parameter_count == 1 &&
        lower_cleanup_cell(c, body->parameters[0]) ? print : NULL;
}

static bool lower_allocation_cleanup_shape(const Lower *c, const XrXirFunction *f, uint32_t frontier) {
    while (frontier) {
        uint32_t parent, handler;
        if (xr_xir_cleanup_frontier(f, frontier, &parent, &handler) != XR_XIR_OK || handler ||
            !lower_allocation_cleanup_print(c, (uint32_t)f->instructions[frontier - 1].immediate)) return false;
        frontier = parent;
    }
    return true;
}

static bool lower_allocation_cleanup_chain(LowerFunction *f, XrLirBlock block, uint32_t frontier) {
    Lower *c = f->owner;
    while (frontier) {
        const XrXirInstruction *registration = &f->source->instructions[frontier - 1];
        uint32_t role = (uint32_t)registration->immediate;
        const XrXirInstruction *print = lower_allocation_cleanup_print(c, role);
        if (!print) return false;
        const XrXirFunction *body = &c->source->functions[role];
        const XrXirInstruction *first = body->instructions;
        uint32_t function = c->function, instruction = c->instruction;
        c->function = role;
        c->instruction = 0;
        XrLirSource source = lower_source(c);
        c->instruction = (uint32_t)(print - first);
        XrLirSource print_source = lower_source(c);
        c->function = function;
        c->instruction = instruction;

        XrLirValue value = {0};
        if (body->parameter_count &&
            !lower_value(f, f->source->operands[registration->args[0]], &value)) return false;
        if (print != first) {
            XrLirInstruction input = {.op=XR_LIR_CONST,.type=XR_LIR_I64,.source=source};
            if (first->op == XR_XIR_CELL_READ) {
                input.op = XR_LIR_CELL_READ;
                input.operands = &value;
                input.operand_count = 1;
            } else input.bits = (uint64_t)first->immediate;
            XrLirValue evaluated = {0};
            if (!lower_build(c, xr_lir_emit_value(c->module, block, &input, &evaluated))) return false;
            value = evaluated;
        }
        XrLirInstruction output = {.op=XR_LIR_PRINT,.type=XR_LIR_UNIT,
            .operands=&value,.operand_count=1,.source=print_source};
        if (!lower_build(c, xr_lir_emit_effect(c->module, block, &output))) return false;
        uint32_t parent, handler;
        if (xr_xir_cleanup_frontier(f->source, frontier, &parent, &handler) != XR_XIR_OK || handler)
            return false;
        frontier = parent;
    }
    return true;
}

static bool lower_directory_close_chain(LowerFunction *, XrLirBlock, uint32_t, XrLirValue *);

static bool lower_checked_empty_array(LowerFunction *f, uint32_t b, uint32_t result,
    XrLirType element, uint32_t intrinsic) {
    Lower *c = f->owner;
    uint32_t frontier = f->source->blocks[b].frontier;
    if (!f->exits) {
        f->exits = lower_alloc(c, f->source->block_count, sizeof(*f->exits));
        if (!f->exits) return false;
    }
    XrLirBlock check = f->blocks[b], normal = {0}, failure = {0};
    XrLirType array_type = XR_LIR_ARRAY, failure_type = XR_LIR_U64;
    XrLirValue failed[2] = {{0}};
    bool directory = f->directory_loop.allocation != NULL;
    XrLirArrayShape shape = {element};
    XrLirSource source = lower_source(c);
    if (!lower_build(c, xr_lir_add_block(c->module, f->function, &array_type, 1, &normal)) ||
        !lower_build(c, xr_lir_add_block(c->module, f->function, &failure_type, 1, &failure)) ||
        !lower_build(c, xr_lir_block_parameter(c->module, normal, 0, &f->values[result])) ||
        !lower_build(c, xr_lir_set_array_shape(c->module, f->values[result], &shape)) ||
        !lower_build(c, xr_lir_block_parameter(c->module, failure, 0, &failed[0])) ||
        !lower_build(c, xr_lir_internal_cleanup_block(c->module, check, lower_cleanup_role(f, frontier),
            0, NULL, 0))) return false;
    XrLirInstruction construct = {.op=XR_LIR_CHECKED_EMPTY_ARRAY,.type=array_type,.bits=intrinsic,
        .edge_count=2,.edges={{.target=normal},{.target=failure}},.source=source};
    XrLirInstruction fail = {.op=XR_LIR_MANAGED_FAILURE,.type=XR_LIR_UNIT,
        .operands=failed,.operand_count=directory ? 2u : 1u,.source=source};
    if (!lower_build(c, xr_lir_set_terminator(c->module, check, &construct))) return false;
    if (directory) {
        if (!lower_directory_close_chain(f, failure, frontier, &failed[1])) return false;
    } else if (!lower_allocation_cleanup_chain(f, failure, frontier)) return false;
    if (!lower_build(c, xr_lir_set_terminator(c->module, failure, &fail))) return false;
    f->blocks[b] = normal;
    return true;
}

static bool lower_directory_read(const Lower *c, const XrXirFunction *f, const XrXirInstruction *call) {
    if (call->op != XR_XIR_CALL ||
        xr_xir_nullable_element(c->source->types, call->type) != XR_XIR_STRING ||
        call->args[1] != 1 || call->args[0] >= f->operand_count || call->immediate < 0 ||
        (uint64_t)call->immediate >= c->source->function_count) return false;
    uint32_t callee = (uint32_t)call->immediate, fields[2];
    return c->source->declarations->functions[callee].native_callable == XR_NATIVE_CALLABLE_IO_DIR_NEXT &&
        lower_host_abi(c, callee, fields) == XR_NATIVE_HOST_DIRECTORY &&
        xr_xir_operand_type(f, f->operands[call->args[0]]) == XR_XIR_I64;
}

static bool lower_directory_frontier(const Lower *c, const XrXirFunction *f, uint32_t frontier) {
    while (frontier) {
        uint32_t parent, handler;
        if (xr_xir_cleanup_frontier(f, frontier, &parent, &handler) != XR_XIR_OK || handler ||
            !lower_directory_cleanup_call(c, (uint32_t)f->instructions[frontier - 1].immediate)) return false;
        frontier = parent;
    }
    return true;
}

/* A directory result may pass through a local cell before its adjacent use.
 * The consuming patterns verify that there are no other uses of that cell. */
static const XrXirInstruction *lower_directory_operand(const Lower *c, const XrXirFunction *f,
    const XrXirBlock *block, uint32_t index) {
    const XrXirInstruction *use = &f->instructions[index];
    uint32_t id = f->parameter_count + index;
    if (index == block->first || use->args[0] != id - 1) return NULL;
    const XrXirInstruction *call = use - 1;
    if (call->op == XR_XIR_CELL_READ) {
        if (index - block->first < 3 || call->args[0] != id - 2 ||
            call[-1].op != XR_XIR_CELL_NEW || call[-1].args[0] != id - 3 ||
            xr_xir_cell_element(c->source->types, call[-1].type) != call->type ||
            call[-2].type != call->type) return NULL;
        call -= 2;
    }
    return lower_directory_read(c, f, call) ? call : NULL;
}

static const XrXirInstruction *lower_directory_tail(const Lower *c, const XrXirFunction *f, uint32_t b) {
    const XrXirBlock *block = &f->blocks[b];
    if (!block->frontier || block->panic || block->count < 2 ||
        xr_xir_nullable_element(c->source->types, f->result) != XR_XIR_STRING) return NULL;
    uint32_t at = block->first + block->count - 1;
    if (f->instructions[at].op != XR_XIR_RETURN) return NULL;
    const XrXirInstruction *call = lower_directory_operand(c, f, block, at);
    return call && call->type == f->result &&
        lower_directory_frontier(c, f, block->frontier) ? call : NULL;
}

static const XrXirInstruction *lower_directory_tail_frame(const Lower *c, const XrXirFunction *f) {
    if (lower_source_recovered(c, (uint32_t)(f - c->source->functions))) return NULL;
    if (!lower_empty_error(f->error_type) ||
        xr_xir_nullable_element(c->source->types, f->result) != XR_XIR_STRING) return NULL;
    for (uint32_t p = 0; p < f->parameter_count; ++p)
        if (!lower_cleanup_scalar(f->parameters[p])) return NULL;
    const XrXirInstruction *first_tail = NULL;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrXirBlock *block = &f->blocks[b];
        const XrXirInstruction *tail = lower_directory_tail(c, f, b);
        if (block->panic || !block->count ||
            (f->instructions[block->first + block->count - 1].op == XR_XIR_RETURN && !tail)) return NULL;
        for (uint32_t i = block->first; i < block->first + block->count; ++i)
            if ((!tail || &f->instructions[i] < tail) && !lower_cleanup_frame_type(c, f->instructions[i].type))
                return NULL;
        if (!first_tail) first_tail = tail;
    }
    return first_tail;
}

static bool lower_directory_loop_value(LowerDirectoryLoop loop, const XrXirInstruction *op) {
    return loop.call && op >= loop.call && op <= loop.tag;
}

static bool lower_directory_projected_value(const XrXirInstruction *tail, LowerDirectoryLoop loop,
    const XrXirInstruction *op) {
    return (tail && op >= tail) || lower_directory_loop_value(loop, op);
}

static const XrXirInstruction *lower_directory_tag_call(const Lower *c, const XrXirFunction *f,
    const XrXirBlock *block, uint32_t tag_index) {
    const XrXirInstruction *tag = &f->instructions[tag_index];
    uint32_t value = f->parameter_count + tag_index;
    if (tag->op != XR_XIR_NULLABLE_IS_SOME || (tag->immediate != 0 && tag->immediate != 1) ||
        tag[1].op != XR_XIR_BRANCH || tag[1].args[0] != value) return NULL;
    return lower_directory_operand(c, f, block, tag_index);
}

static bool lower_directory_loop_repeats(Lower *c, const XrXirFunction *f, LowerDirectoryLoop site) {
    uint32_t start = site.tag[1].targets[site.tag->immediate != 0];
    uint32_t frontier = f->blocks[site.block].frontier;
    if (f->blocks[start].frontier != frontier) return false;
    uint8_t *seen = lower_alloc(c, f->block_count, 1);
    uint32_t *pending = lower_alloc(c, f->block_count, sizeof(*pending));
    bool repeats = false;
    if (seen && pending) {
        uint32_t count = 1;
        pending[0] = start;
        seen[start] = 1;
        for (uint32_t at = 0; at < count && !repeats; ++at) {
            uint32_t b = pending[at];
            repeats = b == site.block;
            const XrXirBlock *block = &f->blocks[b];
            const XrXirInstruction *term = &f->instructions[block->first + block->count - 1];
            uint32_t edges = term->op == XR_XIR_JUMP ? 1u : term->op == XR_XIR_BRANCH ? 2u : 0u;
            for (uint32_t e = 0; e < edges; ++e) {
                uint32_t target = term->targets[e];
                if (seen[target] || f->blocks[target].frontier != frontier) continue;
                seen[target] = 1;
                pending[count++] = target;
            }
        }
    }
    xr_free(pending);
    xr_free(seen);
    return repeats;
}

/* Constructing the array still requires an inactive cleanup frontier. */
static bool lower_directory_prefix_value(const Lower *c, const XrXirBlock *block, XrXirType type) {
    if (block->frontier) return false;
    if (type == XR_XIR_STRING || lower_array_element(c, type) == XR_LIR_STRING) return true;
    XrXirType element = xr_xir_cell_element(c->source->types, type);
    return lower_array_element(c, element) == XR_LIR_STRING;
}

static bool lower_directory_name_path(Lower *c, const XrXirFunction *f, LowerDirectoryLoop site, uint32_t use) {
    uint8_t *incoming = lower_alloc(c, f->block_count, 1);
    if (!incoming) return false;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrXirBlock *block = &f->blocks[b];
        const XrXirInstruction *term = &f->instructions[block->first + block->count - 1];
        uint32_t edges = lower_edge_count(c, f, term);
        for (uint32_t e = 0; e < edges; ++e) {
            uint32_t target = term->targets[e];
            if (incoming[target] < 2) ++incoming[target];
        }
    }
    uint32_t frontier = f->blocks[site.block].frontier;
    uint32_t b = site.tag[1].targets[site.tag->immediate != 0];
    bool known = false;
    for (uint32_t depth = 0; depth < f->block_count; ++depth) {
        const XrXirBlock *block = &f->blocks[b];
        if (incoming[b] != 1 || block->frontier != frontier) break;
        if (b == use) { known = true; break; }
        const XrXirInstruction *term = &f->instructions[block->first + block->count - 1];
        if (term->op != XR_XIR_JUMP) break;
        b = term->targets[0];
    }
    xr_free(incoming);
    return known;
}

/* Directory opening borrows its Path before the first registration. The
 * ordinary managed value flow retires the retained formal in that prefix. */
static bool lower_directory_open_formal(const Lower *c, const XrXirFunction *f, uint32_t formal) {
    if (!xr_xir_type_is_class(c->source->types, f->parameters[formal])) return false;
    bool opened = false;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrXirBlock *block = &f->blocks[b];
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            const XrXirInstruction *op = &f->instructions[i];
            if (xr_xir_op_uses_owner_slots(op->op)) continue;
            uint32_t count = xir_instruction_operand_count(f, op, c->source);
            const uint32_t *operands = op->args;
            if (count && xr_xir_op_uses_operand_table(op->op)) {
                if (op->args[0] > f->operand_count || count > f->operand_count - op->args[0]) return false;
                operands = f->operands + op->args[0];
            }
            uint32_t step = op->op == XR_XIR_PHI ? 2u : 1u;
            for (uint32_t a = step - 1; a < count; a += step) {
                if (operands[a] != formal) continue;
                if (block->frontier || opened || op->op != XR_XIR_CALL || op->args[1] != 1 ||
                    op->immediate < 0 || (uint64_t)op->immediate >= c->source->function_count) return false;
                uint32_t callee = (uint32_t)op->immediate, fields[2];
                if (c->source->declarations->functions[callee].native_callable != XR_NATIVE_CALLABLE_IO_DIR_OPEN ||
                    lower_host_abi(c, callee, fields) != XR_NATIVE_HOST_DIRECTORY) return false;
                opened = true;
            }
        }
    }
    return opened;
}

static bool lower_directory_array_result(const Lower *c, const XrXirFunction *f) {
    return lower_array_element(c, xr_xir_nullable_element(c->source->types, f->result)) == XR_LIR_STRING;
}

/* The directory cleanup can only touch its token. Materialize the value of
 * this local Array after closing, so its retain cannot bypass the cleanup. */
static const XrXirInstruction *lower_directory_array_return(const Lower *c, const XrXirFunction *f,
    const XrXirBlock *block) {
    if (!lower_directory_array_result(c, f) || block->count < 2) return NULL;
    uint32_t index = block->first + block->count - 2;
    const XrXirInstruction *optional = &f->instructions[index], *ret = optional + 1;
    if (ret->op != XR_XIR_RETURN || ret->args[0] != f->parameter_count + index ||
        optional->type != f->result) return NULL;
    if (optional->op == XR_XIR_NULLABLE_NONE) return optional;
    if (optional->op != XR_XIR_NULLABLE_SOME || block->count < 3 ||
        optional->args[0] != f->parameter_count + index - 1) return NULL;
    XrXirType element = xr_xir_nullable_element(c->source->types, f->result);
    const XrXirInstruction *read = optional - 1;
    return read->op == XR_XIR_CELL_READ && read->type == element &&
        xr_xir_cell_element(c->source->types, xr_xir_operand_type(f, read->args[0])) == element ?
        read : NULL;
}

static bool lower_directory_array_return_guard(LowerFunction *f, uint32_t b, const XrXirInstruction *tail) {
    Lower *c = f->owner;
    const XrXirBlock *block = &f->source->blocks[b];
    uint32_t at = c->instruction;
    c->instruction = block->first + block->count - 1;
    bool present = tail->op == XR_XIR_CELL_READ;
    XrLirValue inputs[2] = {{0}};
    XrLirInstruction guard = {.op=XR_LIR_HOST_DIRECTORY_RETURN_GUARD,.type=XR_LIR_UNIT,
        .operands=inputs,.operand_count=present ? 2u : 1u,.source=lower_source(c)};
    bool good = (!present || lower_value(f, tail->args[0], &inputs[0])) &&
        lower_directory_close_chain(f, f->blocks[b], block->frontier, &inputs[present]) &&
        lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &guard));
    c->instruction = at;
    return good;
}

/* The tag controls the immediately following branch. An immutable result may
 * supply a length on its present path before that iteration retires it. */
static LowerDirectoryLoop lower_directory_loop(Lower *c, const XrXirFunction *f) {
    LowerDirectoryLoop site = {0}, absent = {0};
    if (lower_source_recovered(c, (uint32_t)(f - c->source->functions))) return absent;
    bool returns_array = lower_directory_array_result(c, f);
    if ((!returns_array && f->result != XR_XIR_I64) || !lower_empty_error(f->error_type)) return absent;
    for (uint32_t p = 0; p < f->parameter_count; ++p)
        if (!lower_cleanup_scalar(f->parameters[p]) && !lower_directory_open_formal(c, f, p)) return absent;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrXirBlock *block = &f->blocks[b];
        if (block->panic || !block->count) return absent;
        if (!block->frontier || block->count < 3) continue;
        uint32_t tag = block->first + block->count - 2;
        const XrXirInstruction *call = lower_directory_tag_call(c, f, block, tag);
        if (!call) continue;
        if (site.call || !lower_directory_frontier(c, f, block->frontier)) return absent;
        site = (LowerDirectoryLoop){.call=call,.tag=&f->instructions[tag],.block=b};
    }
    if (!site.call) return absent;
    const XrXirInstruction *constructor = NULL;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrXirBlock *block = &f->blocks[b];
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            const XrXirInstruction *op = &f->instructions[i];
            if (op->op != XR_XIR_ARRAY_NEW) continue;
            if (block->frontier) {
                if (constructor || op->args[1] || lower_array_element(c, op->type) != XR_LIR_STRING ||
                    !lower_directory_frontier(c, f, block->frontier)) return absent;
                site.allocation = op;
            } else if (site.allocation) return absent;
            constructor = op;
        }
    }
    uint32_t first = f->parameter_count + (uint32_t)(site.call - f->instructions);
    uint32_t last = f->parameter_count + (uint32_t)(site.tag - f->instructions);
    uint32_t name = UINT32_MAX, name_block = UINT32_MAX;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrXirBlock *block = &f->blocks[b];
        const XrXirInstruction *term = &f->instructions[block->first + block->count - 1];
        const XrXirInstruction *array_return = returns_array ? lower_directory_array_return(c, f, block) : NULL;
        if (term->op == XR_XIR_CLEANUP_LEAVE ||
            (returns_array && term->op == XR_XIR_RETURN && !array_return) ||
            (term->op == XR_XIR_CLEANUP_REGISTER &&
             !lower_directory_cleanup_call(c, (uint32_t)term->immediate))) return absent;
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            const XrXirInstruction *op = &f->instructions[i];
            if (lower_directory_loop_value(site, op) || op == site.allocation ||
                (array_return && op >= array_return)) continue;
            if (op->op == XR_XIR_NULLABLE_UNWRAP && op->type == XR_XIR_STRING &&
                op->args[0] == first && site.tag->args[0] == first) {
                if (site.unwrap || b == site.block) return absent;
                site.unwrap = op;
                name = f->parameter_count + i;
                name_block = b;
                continue;
            }
            if (site.unwrap && op->op == XR_XIR_STRING_LEN && op->args[0] == name) {
                if (site.length || b != name_block) return absent;
                site.length = op;
            }
            if (returns_array && site.unwrap && op->op == XR_XIR_ARRAY_PUSH && op->args[1] == name) {
                if (site.push || b != name_block || !block->frontier || term != op + 1 ||
                    term->op != XR_XIR_JUMP || op->args[0] < f->parameter_count + block->first ||
                    op->args[0] >= f->parameter_count + i) return absent;
                const XrXirInstruction *receiver = &f->instructions[op->args[0] - f->parameter_count];
                if (receiver->op != XR_XIR_CELL_PLACE || lower_array_element(c,receiver->type) != XR_LIR_STRING)
                    return absent;
                site.push = op;
                site.push_block = b;
            }
            bool place = b != site.block && op->op == XR_XIR_CELL_PLACE &&
                lower_array_element(c, op->type) == XR_LIR_STRING &&
                lower_type(c, xr_xir_operand_type(f, op->args[0])) == XR_LIR_ARRAY_CELL;
            bool array = site.allocation && ((op->op == XR_XIR_CELL_NEW &&
                xr_xir_cell_element(c->source->types, op->type) == site.allocation->type &&
                op->args[0] == f->parameter_count + (uint32_t)(site.allocation - f->instructions)) ||
                (op->op == XR_XIR_CELL_READ && op->type == site.allocation->type));
            if ((!lower_cleanup_frame_type(c, op->type) && !lower_directory_prefix_value(c, block, op->type) &&
                 !place && !array) ||
                op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT) return absent;
            if (op == site.tag + 1) continue;
            uint32_t count = xir_instruction_operand_count(f, op, c->source);
            const uint32_t *operands = op->args;
            if (xr_xir_op_uses_operand_table(op->op) && count) {
                if (op->args[0] > f->operand_count || count > f->operand_count - op->args[0]) return absent;
                operands = &f->operands[op->args[0]];
            }
            uint32_t step = op->op == XR_XIR_PHI ? 2u : 1u;
            for (uint32_t a = step - 1; a < count; a += step)
                if (operands[a] >= first && operands[a] <= last) return absent;
        }
    }
    if (site.unwrap) {
        if ((!site.length && !site.push) || !lower_directory_name_path(c,f,site,name_block)) return absent;
        uint8_t *uses = lower_alloc(c, f->instruction_count, 1);
        if (!uses) return absent;
        lower_count_operand_uses(c, f, uses);
        bool one_use = uses[name - f->parameter_count] == 1;
        xr_free(uses);
        if (!one_use) return absent;
    }
    return lower_directory_loop_repeats(c, f, site) ? site : absent;
}

static XrLirSource lower_directory_source(Lower *c, uint32_t function, const XrXirInstruction *call) {
    uint32_t owner = c->function, at = c->instruction;
    c->function = function;
    c->instruction = (uint32_t)(call - c->source->functions[function].instructions);
    XrLirSource source = lower_call_point(c);
    c->instruction = at;
    c->function = owner;
    return source;
}

static bool lower_directory_close_chain(LowerFunction *f, XrLirBlock block, uint32_t frontier,
    XrLirValue *status) {
    Lower *c = f->owner;
    while (frontier) {
        const XrXirInstruction *registration = &f->source->instructions[frontier - 1];
        uint32_t role = (uint32_t)registration->immediate;
        const XrXirInstruction *close = lower_directory_cleanup_call(c, role);
        XrLirValue input[2] = {{0}, *status};
        uint32_t capture = f->source->operands[registration->args[0]];
        if (!close || !lower_value(f, capture, &input[0])) return false;
        XrLirSource source = lower_directory_source(c, role, close);
        if (lower_cleanup_cell(c, c->source->functions[role].parameters[0])) {
            XrLirInstruction load = {.op=XR_LIR_CELL_READ,.type=XR_LIR_I64,
                .operands=input,.operand_count=1,.source=source};
            XrLirValue loaded = {0};
            if (!lower_build(c, xr_lir_emit_value(c->module, block, &load, &loaded))) return false;
            input[0] = loaded;
        }
        XrLirInstruction step = {.op=XR_LIR_HOST_DIRECTORY_CLOSE_CHECKED,.type=XR_LIR_U64,
            .bits=lower_cleanup_target(f, registration).id,.operands=input,
            .operand_count=status->id ? 2u : 1u,.source=source};
        if (!lower_build(c, xr_lir_emit_value(c->module, block, &step, status))) return false;
        uint32_t parent, handler;
        if (xr_xir_cleanup_frontier(f->source, frontier, &parent, &handler) != XR_XIR_OK || handler) return false;
        frontier = parent;
    }
    return true;
}

static bool lower_directory_split(LowerFunction *f, uint32_t b, const XrXirInstruction *call,
    XrLirBlock *normal, XrLirValue *result) {
    Lower *c = f->owner;
    XrLirSource source = lower_directory_source(c, c->function, call);
    XrLirType type = 0, status = XR_LIR_U64;
    XrLirBlock failure = {0};
    XrLirValue token = {0}, failed[2] = {{0}};
    if (!lower_build(c, xr_lir_nullable_type(c->module, XR_LIR_STRING, &type)) ||
        !lower_value(f, f->source->operands[call->args[0]], &token) ||
        !lower_build(c, xr_lir_add_block(c->module, f->function, &type, 1, normal)) ||
        !lower_build(c, xr_lir_add_block(c->module, f->function, &status, 1, &failure)) ||
        !lower_build(c, xr_lir_block_parameter(c->module, *normal, 0, result)) ||
        !lower_build(c, xr_lir_block_parameter(c->module, failure, 0, &failed[0])) ||
        !lower_directory_close_chain(f, failure, f->source->blocks[b].frontier, &failed[1]) ||
        (f->directory_loop.call && !lower_directory_cells(f, b, failure, source))) return false;
    XrLirInstruction next = {.op=XR_LIR_HOST_DIRECTORY_NEXT_CHECKED,.type=type,.operands=&token,
        .operand_count=1,.edge_count=2,.edges={{.target=*normal},{.target=failure}},.source=source};
    XrLirInstruction fail = {.op=XR_LIR_HOST_DIRECTORY_FAIL,.type=XR_LIR_UNIT,
        .operands=failed,.operand_count=2,.source=source};
    return lower_build(c, xr_lir_set_terminator(c->module, f->blocks[b], &next)) &&
        lower_build(c, xr_lir_set_terminator(c->module, failure, &fail));
}

static bool lower_directory_next(LowerFunction *f, uint32_t b, const XrXirInstruction *call) {
    Lower *c = f->owner;
    XrLirSource exit = lower_source(c);
    XrLirBlock normal = {0};
    XrLirValue success[2] = {{0}};
    if (!lower_directory_split(f, b, call, &normal, &success[0]) ||
        !lower_directory_close_chain(f, normal, f->source->blocks[b].frontier, &success[1])) return false;
    XrLirInstruction guard = {.op=XR_LIR_HOST_DIRECTORY_RETURN_GUARD,.type=XR_LIR_UNIT,
        .operands=success,.operand_count=2,.source=exit};
    XrLirInstruction ret = {.op=XR_LIR_RET,.type=XR_LIR_UNIT,.operands=success,.operand_count=1,.source=exit};
    return lower_build(c, xr_lir_emit_effect(c->module, normal, &guard)) &&
        lower_build(c, xr_lir_set_terminator(c->module, normal, &ret));
}

/* Physical failure may leave this activation after its defer callbacks. Keep
 * frames with owners, loans or callable scopes on the existing refusal path
 * until they can retire those obligations on the new successor. */
static bool lower_cleanup_scalar_frame(const Lower *c, const XrXirFunction *f) {
    if (!lower_empty_error(f->error_type) || !lower_cleanup_frame_type(c, f->result)) return false;
    for (uint32_t p = 0; p < f->parameter_count; ++p)
        if (!lower_cleanup_scalar(f->parameters[p])) return false;
    for (uint32_t i = 0; i < f->instruction_count; ++i)
        if (!lower_cleanup_frame_type(c, f->instructions[i].type)) return false;
    return true;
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

static bool lower_cleanup_exit(LowerFunction *f, uint32_t block, const XrXirInstruction *term,
    bool *directory_closed, bool *pipe_closed) {
    uint32_t frontier = f->source->blocks[block].frontier;
    if (!frontier) return true;
    uint32_t target = 0;
    if (term->op == XR_XIR_CLEANUP_LEAVE || term->op == XR_XIR_CLEANUP_ERROR)
        target = (uint32_t)term->immediate;
    else if (term->op != XR_XIR_RETURN && term->op != XR_XIR_THROW && term->op != XR_XIR_PANIC_ERROR) return true;
    /* An assertion unwinds on its failure edge. Outside a boundary it
     * ends the program immediately. Neither runs cleanup before the panic. */
    bool fast = lower_source_fast(f->owner, (uint32_t)(f->source - f->owner->source->functions));
    if (term->op == XR_XIR_PANIC_ERROR && (fast || lower_assert_lands(f, block))) return true;
    bool normal = (term->op == XR_XIR_RETURN || term->op == XR_XIR_CLEANUP_LEAVE) && !target;
    /* There a panic in the cleanup code replaces the error it propagates,
     * and the report of the panic names that error. */
    bool replaced = fast && frontier != target &&
        (term->op == XR_XIR_THROW || term->op == XR_XIR_CLEANUP_ERROR);
    bool entered = false;
    if (replaced && !lower_replaced_error(f, f->blocks[block], term->args[0], &entered)) return false;
    /* A panic's own landing unwinds its cleanup code where a failure is a
     * double fault. */
    bool escalates = term->op != XR_XIR_PANIC_ERROR && f->owner->recovery;
    uint32_t outer = term->op == XR_XIR_THROW || term->op == XR_XIR_CLEANUP_ERROR;
    if (!lower_cleanup_unwind_from(f, f->blocks[block], frontier, target, normal ? directory_closed : NULL,
            normal ? pipe_closed : NULL, false, escalates ? block + 1 : 0, outer))
        return false;
    if (replaced && !lower_replaced_error(f, f->blocks[block], 0, &entered)) return false;
    if (!*directory_closed || f->directory_scalar_frame) return true;
    f->directory_scalar_frame = lower_cleanup_scalar_frame(f->owner, f->source);
    return f->directory_scalar_frame || lower_unsupported(f->owner, "directory cleanup requires a scalar frame");
}

static bool lower_cleanup_arithmetic(const XrXirInstruction *op) {
    return (op->op == XR_XIR_DIV_INT || op->op == XR_XIR_REM_INT) && op->type == XR_XIR_I64;
}

static bool lower_cleanup_arithmetic_edge(LowerFunction *f, uint32_t b, const XrXirInstruction *op) {
    Lower *c = f->owner;
    const uint32_t frontier = f->source->blocks[b].frontier;
    const uint32_t role = lower_cleanup_role(f, frontier);
    XrLirSource source = lower_source(c);
    XrLirBlock check = f->blocks[b], nonzero = {0}, zero = {0};
    XrLirValue arguments[2] = {{0}}, condition = {0};
    if (!f->exits) {
        f->exits = lower_alloc(c, f->source->block_count, sizeof(*f->exits));
        if (!f->exits) return false;
    }
    XrLirInstruction constant = {.op = XR_LIR_CONST, .type = XR_LIR_I64, .source = source};
    XrLirInstruction compare = {.op = XR_LIR_ICMP, .type = XR_LIR_I1, .predicate = XR_LIR_NE,
        .operands = arguments, .operand_count = 2, .source = source};
    if (!lower_value(f, op->args[1], &arguments[0]) ||
        !lower_build(c, xr_lir_emit_value(c->module, check, &constant, &arguments[1])) ||
        !lower_build(c, xr_lir_emit_value(c->module, check, &compare, &condition)) ||
        !lower_build(c, xr_lir_add_block(c->module, f->function, NULL, 0, &nonzero)) ||
        !lower_build(c, xr_lir_add_block(c->module, f->function, NULL, 0, &zero)) ||
        !lower_build(c, xr_lir_internal_cleanup_block(c->module, check, role, 0, NULL, 0)) ||
        !lower_build(c, xr_lir_internal_cleanup_block(c->module, zero, role, 0, NULL, 0))) return false;
    XrLirInstruction branch = {.op = XR_LIR_CONDBR, .type = XR_LIR_UNIT, .operands = &condition,
        .operand_count = 1, .edge_count = 2, .edges = {{.target = nonzero}, {.target = zero}}, .source = source};
    XrLirInstruction panic = {.op = XR_LIR_ARITHMETIC_PANIC, .type = XR_LIR_UNIT,
        .bits = op->op == XR_XIR_DIV_INT ? 420 : 421, .source = source};
    if (!lower_build(c, xr_lir_set_terminator(c->module, check, &branch)) ||
        !lower_cleanup_unwind(f, zero, frontier, 0, NULL, NULL, false) ||
        !lower_build(c, xr_lir_set_terminator(c->module, zero, &panic))) return false;
    f->blocks[b] = nonzero;
    return true;
}
/* Guard successors share the live block owners. The failure edge retires
 * them after the defers and the normal edge resumes with the same owners. */
typedef struct LowerGuardOwners {
    uint32_t *forward;
    XrLirValue *values;
    XrLirType *types;
    XrLirValue scope_process;
    uint32_t count, original_count;
    uint32_t class_receiver; /* The method's existing retained copy, if any. */
    XrLirType class_parameter_type; /* At most one owner of the receiver's plan at a block entry. */
    bool byte_arrays, capture_carriers, capture_classes, pipe_class, process_class, net_handles;
} LowerGuardOwners;

static uint32_t lower_scope_pipe_chain(const Lower *c, const XrXirFunction *f, uint32_t frontier) {
    uint32_t pipe, handler;
    if (!frontier || frontier >= f->instruction_count || f->instructions[frontier].op != XR_XIR_SCOPE_BEGIN ||
        xr_xir_cleanup_frontier(f, frontier, &pipe, &handler) != XR_XIR_OK || handler) return 0;
    uint32_t first = pipe;
    for (uint32_t count = 0; count < 2; ++count) {
        uint32_t parent;
        if (!pipe || pipe > f->instruction_count || f->instructions[pipe - 1].op != XR_XIR_CLEANUP_REGISTER ||
            xr_xir_cleanup_frontier(f, pipe, &parent, &handler) != XR_XIR_OK || handler ||
            !lower_pipe_cleanup_call(c, (uint32_t)f->instructions[pipe - 1].immediate)) return 0;
        pipe = parent;
    }
    return pipe ? 0 : first;
}

static bool lower_scope_capture_pending(LowerFunction *f, XrLirBlock block, const XrLirValue *values,
    bool open, XrLirSource source) {
    XrLirInstruction capture = {.op=open ? XR_LIR_SCOPE_CAPTURE_OPEN : XR_LIR_SCOPE_CAPTURE_DRAINED,
        .type=XR_LIR_UNIT,.source=source,.operands=values,.operand_count=open ? 2u : 1u};
    return lower_build(f->owner,xr_lir_emit_effect(f->owner->module,block,&capture));
}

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
            xr_lir_class_payload(c->module, value->type, NULL)) ||
            (owners->pipe_class && xr_lir_sys_pipe_class(c->module, value->type)) ||
            (owners->process_class && xr_lir_sys_process_class(c->module, value->type));
        bool bytes = owners->byte_arrays && value->type == XR_LIR_ARRAY && value->array_element == XR_LIR_U8;
        bool capture = (owners->capture_carriers && xr_lir_capture_result_type(c->module, value->type)) ||
            (owners->capture_classes && xr_lir_capture_class(c->module, value->type));
        if (value->held || (receiver ? class_owner :
                !(owners->net_handles && xr_lir_net_argument_storage(c->module,value->type)) && !bytes && !capture && value->type != XR_LIR_STRING && !xr_lir_channel_endpoint(value->type) &&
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
static bool lower_task_recovered(const LowerFunction *);

/* A group that has drained or failed to open no longer has its own
 * cleanup to run. Carry the live owners to the outer landing, skipping
 * the checked result's failure word when the observer supplied one. */
static bool lower_scope_landing(LowerFunction *f, uint32_t b, XrLirBlock cleanup, uint32_t offset,
    const LowerGuardOwners *owners, XrLirInstruction raise) {
    Lower *c = f->owner;
    uint32_t frontier = f->source->blocks[b].frontier, outer = frontier;
    if (frontier < f->source->instruction_count && f->source->instructions[frontier].op == XR_XIR_SCOPE_BEGIN) {
        uint32_t handler = 0;
        if (xr_xir_cleanup_frontier(f->source, frontier, &outer, &handler) != XR_XIR_OK)
            return lower_unsupported(c, "task scope without its cleanup frontier");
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
    if (check.op == XR_LIR_CHECKED_CAPTURE_EMPTY) {
        const XrLirArrayShape shape = {XR_LIR_U8};
        if (!lower_build(c, xr_lir_set_array_shape(c->module, f->values[result], &shape))) return false;
    }
    check.edge_count = 2;
    check.edges[0] = (XrLirEdge){normal, owners->values, owners->count};
    check.edges[1] = (XrLirEdge){failure, owners->values, owners->count};
    bool scope_capture = check.op == XR_LIR_SCOPE_AWAIT_RESULT;
    bool scope_process = check.op == XR_LIR_CHECKED_PROCESS_WAIT && owners->scope_process.id;
    bool scoped = scope_capture || scope_process;
    uint32_t pipe_chain = scoped ? lower_scope_pipe_chain(c,f->source,frontier) : 0;
    if (scope_process && !pipe_chain) return lower_unsupported(c,"scoped Process wait without Pipe cleanup");
    /* Recovered Pipe callbacks own their own status edges. After the
     * group drains, its failure runs them on the outer landing. */
    bool landed = scoped && lower_task_recovered(f);
    uint32_t scope_pipe = landed ? 0 : pipe_chain;
    const XrLirValue *group = scope_process ? &owners->scope_process : check.operands;
    if (!lower_build(c, xr_lir_set_terminator(c->module, entry, &check))) return false;
    if (scoped) {
        XrLirInstruction drain = {.op=scope_process ? XR_LIR_SCOPE_DRAIN_PENDING : XR_LIR_SCOPE_DRAIN_SUBMIT,
            .type=XR_LIR_UNIT,.source=source,.operands=group,.operand_count=1};
        if (!lower_build(c,xr_lir_emit_effect(c->module,failure,&drain))) return false;
        if (scope_pipe && !lower_scope_capture_pending(f,failure,group,false,source)) return false;
    }
    if (!landed && !lower_cleanup_unwind(f, failure, scope_pipe ? scope_pipe : frontier, 0, NULL, NULL,
            scope_pipe || xr_lir_pending_cleanup_failure(check.op)))
        return false;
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
    if (f->capture_byte_cell && xr_lir_pending_cleanup_failure(check.op)) {
        XrLirValue binding = f->values[f->capture_byte_cell - 1];
        XrLirInstruction release = {.op=XR_LIR_ARRAY_CELL_DROP,.type=XR_LIR_UNIT,
            .operands=&binding,.operand_count=1,.source=source};
        if (binding.id && !lower_build(c, xr_lir_emit_effect(c->module, failure, &release))) return false;
    }
    XrLirInstruction rethrow = {.op=scope_pipe ? XR_LIR_SCOPE_PROPAGATE_PENDING :
        scoped ? XR_LIR_SCOPE_RAISE_DRAINED : XR_LIR_MANAGED_FAILURE,.type=XR_LIR_UNIT,
        .bits=scoped ? 0 : xr_lir_managed_failure_mode(check.op),
        .operands=scope_pipe ? NULL : scoped ? group : &fault,
        .operand_count=scope_pipe ? 0u : 1u,.source=source};
    if (!(landed ? lower_scope_landing(f, block, failure, 1, owners, rethrow) :
            lower_build(c, xr_lir_set_terminator(c->module, failure, &rethrow)))) return false;
    lower_guard_forward(owners, f->values, f->source->parameter_count + f->source->instruction_count);
    lower_guard_forward(owners, f->current, f->cell_count);
    f->blocks[block] = normal;
    return true;
}

static bool lower_checked_channel(LowerFunction *f, uint32_t block, uint32_t result,
    const XrXirInstruction *op, LowerGuardOwners *owners) {
    XrLirValue input;
    if (!lower_value(f, op->args[0], &input)) return false;
    bool field = op->op == XR_XIR_TUPLE_FIELD;
    XrLirInstruction check = {.op=field ? XR_LIR_CHECKED_CHANNEL_FIELD : XR_LIR_CHECKED_CHANNEL_NEW,
        .type=lower_type(f->owner, op->type),.bits=field ? (uint64_t)op->immediate : 0,
        .operands=&input,.operand_count=1,.source=lower_source(f->owner)};
    return lower_checked_managed(f, block, result, check, owners);
}

static bool lower_persistent_task(const LowerFunction *, uint32_t);

/* Whether a panic handler can be active in this function. */
static bool lower_task_recovered(const LowerFunction *f) {
    const Lower *c = f->owner;
    return lower_source_recovered(c, (uint32_t)(f->source - c->source->functions));
}
/* The handler whose try body constructed the Task of source instruction I,
 * or 0 when the Task lives for the whole activation. */
static uint32_t lower_task_region(const LowerFunction *f, uint32_t i) {
    return f->task_regions ? f->task_regions[i] : 0;
}
/* Whether block B lies inside the try body of handler H, at any depth. */
static bool lower_task_region_inside(const LowerFunction *f, uint32_t h, uint32_t b) {
    const XrXirFunction *body = f->source;
    for (uint32_t r = body->blocks[b].panic, d = 0; r && r < body->block_count && d < body->block_count;
        r = body->blocks[r].panic, ++d)
        if (r == h) return true;
    return false;
}
/* Whether a Task owned by REGION is still owned in block B. */
static bool lower_task_live_at(const LowerFunction *f, uint32_t region, uint32_t b) {
    return !region || lower_task_region_inside(f, region, b);
}

#define LOWER_NO_BLOCK UINT32_MAX
/* Releases with OP into INTO the persistent Task owners that block B passed
 * before source instruction LIMIT and still owns, except RETAINED, those
 * block KEEP still owns and, unless ONLY is LOWER_NO_BLOCK, those block ONLY
 * does not own. The predecessor proof identifies the incoming prefix; only
 * constructors before LIMIT in B extend it. With INTO zero it only counts
 * the owners in FOUND. */
static bool lower_task_releases(LowerFunction *f, uint32_t b, uint32_t limit, XrLirBlock into, XrLirOp op,
    XrLirSource source, uint32_t retained, uint32_t keep, uint32_t only, uint32_t *found) {
    if (!f->local_tasks) return true;
    uint32_t incoming = f->task_predecessors[b].incoming, rank = f->next[b];
    for (uint32_t n = 0; n <= rank; ++n) {
        if (!incoming) n = rank;
        const XrXirBlock *block = &f->source->blocks[f->order[n]];
        uint32_t end = n == rank ? limit : block->first + block->count;
        for (uint32_t i = block->first; i < end; ++i) {
            if (!lower_persistent_task(f, i)) continue;
            uint32_t region = lower_task_region(f, i);
            XrLirValue task = f->values[f->source->parameter_count + i];
            if (task.id != retained && lower_task_live_at(f, region, b) &&
                (keep == LOWER_NO_BLOCK || !lower_task_live_at(f, region, keep)) &&
                (only == LOWER_NO_BLOCK || lower_task_live_at(f, region, only))) {
                if (found) ++*found;
                XrLirInstruction release = {.op=op,.type=XR_LIR_UNIT,.source=source,.operands=&task,.operand_count=1};
                if (into.id && !lower_build(f->owner, xr_lir_emit_effect(f->owner->module, into, &release)))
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
    return lower_task_releases(f, b, f->owner->instruction, cleanup, XR_LIR_TASK_UNWIND_RELEASE, source, retained,
        LOWER_NO_BLOCK, LOWER_NO_BLOCK, NULL);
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
    uint32_t scope_pipe = !lower_task_recovered(f) && (scope_sleep || scope_join) ?
        lower_scope_pipe_chain(c,f->source,frontier) : 0;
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
     * landing runs the cleanup code and retires the owners. A pending
     * capture propagates through its own terminator instead. */
    bool landed = !scope_pipe && (failure_op == XR_LIR_SCOPE_RAISE_DRAINED || failure_op == XR_LIR_SCOPE_RAISE_OPEN) &&
        lower_task_recovered(f);
    if (scope_pipe &&
        !lower_scope_capture_pending(f,cleanup,scope_open ? open_failure : scope_sleep ? &group : probe->operands,
            scope_open,probe->source)) return false;
    if (!landed && !lower_cleanup_unwind(f,cleanup,scope_pipe ? scope_pipe : frontier,0,NULL,NULL,scope_pipe != 0)) {
        return false;
    }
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
    XrLirInstruction raise = {.op=scope_pipe ? XR_LIR_SCOPE_PROPAGATE_PENDING : failure_op,
        .type=XR_LIR_UNIT,.source=probe->source,
        .operands=awaiting ? probe->operands : NULL,.operand_count=awaiting};
    if (deadline) raise.bits = XR_LIR_TEST_DEADLINE_GUARD;
    for (uint32_t p = 0; awaiting && p < f->source->parameter_count; ++p)
        if (f->values[p].id == probe->operands[0].id) raise.bits = XR_LIR_AWAIT_BORROWED;
    if (!scope_pipe && (scope_sleep || scope_join)) {
        raise.operands = scope_sleep ? &group : probe->operands;
        raise.operand_count = 1;
    }
    if (!scope_pipe && scope_open) {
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
