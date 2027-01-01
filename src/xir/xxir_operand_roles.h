/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_operand_roles.h - Shared instruction roles for values and logical places
 *
 * KEY CONCEPT:
 *   A projection is a restricted use role, never an owned value payload.
 */
#ifndef XXIR_OPERAND_ROLES_H
#define XXIR_OPERAND_ROLES_H
#include "xxir.h"
#include "../types/xty_declarations.h"
#include "../types/xty_pool.h"

/* A binding starts with a value, or with LOCAL_UNINIT it has none yet. */
static inline bool xr_xir_op_is_binding(XrXirOp op) {
    return op == XR_XIR_LOCAL_UNINIT || op == XR_XIR_LOCAL_NEW;
}
/* Classification is not permission or publication evidence. */
static inline bool xr_xir_op_is_scoped_spawn(XrXirOp op) {
    return op == XR_XIR_SCOPED_GO || op == XR_XIR_SCOPED_GO_MAIN || op == XR_XIR_SCOPED_GO_PINNED;
}
static inline bool xr_xir_op_is_pinned_spawn(XrXirOp op) {
    return op == XR_XIR_GO_PINNED || op == XR_XIR_SCOPED_GO_PINNED || op == XR_XIR_GO_PINNED_BACKGROUND;
}
static inline bool xr_xir_op_is_main_spawn(XrXirOp op) {
    return op == XR_XIR_GO_MAIN || op == XR_XIR_SCOPED_GO_MAIN || op == XR_XIR_GO_MAIN_BACKGROUND;
}
static inline bool xr_xir_op_is_background_spawn(XrXirOp op) {
    return op == XR_XIR_GO_BACKGROUND || op == XR_XIR_GO_MAIN_BACKGROUND || op == XR_XIR_GO_PINNED_BACKGROUND;
}
static inline bool xr_xir_op_is_spawn(XrXirOp op) {
    return op == XR_XIR_GO || op == XR_XIR_GO_MAIN || op == XR_XIR_GO_PINNED || xr_xir_op_is_background_spawn(op) ||
        xr_xir_op_is_scoped_spawn(op);
}
/* A spawn that `go(name:)` names holds one plus the literal of the name where
 * a terminator has its first target. */
static inline uint32_t xr_xir_spawn_name(const XrXirInstruction *op) {
    return xr_xir_op_is_spawn(op->op) ? op->targets[0] : 0;
}
static inline bool xr_xir_op_creates_task(XrXirOp op) {
    return xr_xir_op_is_spawn(op) || op == XR_XIR_TASK_TIMEOUT || op == XR_XIR_CHANNEL_PRODUCE ||
        op == XR_XIR_CHANNEL_MERGE;
}

/* The call that makes the Iterator VALUE of a stream. A stream takes no other
 * Iterator, so nothing else can hold it and its body has not started. */
static inline const XrXirInstruction *xr_xir_stream_generator(const XrXirFunction *function, uint32_t value) {
    if (value < function->parameter_count || value - function->parameter_count >= function->instruction_count)
        return NULL;
    const XrXirInstruction *made = &function->instructions[value - function->parameter_count];
    return made->op == XR_XIR_CALL || made->op == XR_XIR_GENERATOR_NEW ? made : NULL;
}
/* The call whose body a new task runs: a spawn itself, or the generator of a
 * stream. */
static inline const XrXirInstruction *xr_xir_started_call(const XrXirFunction *function, const XrXirInstruction *op) {
    return xr_xir_op_is_spawn(op->op) ? op :
        op->op == XR_XIR_CHANNEL_PRODUCE ? xr_xir_stream_generator(function, op->args[1]) : NULL;
}

/* Cell<Unit> stores initialization and ownership without an SSA payload. */
static inline bool xr_xir_cell_is_unit(const XrXirTypes *types, XrXirType cell) {
    return xr_xir_type_is_cell(types, cell) && xr_xir_cell_element(types, cell) == XR_XIR_UNIT;
}
/* A Unit binding keeps its initialization and its owner without an SSA payload. */
static inline uint32_t xr_xir_contents_operands(XrXirType contents, XrXirOp op) {
    return (contents != XR_XIR_UNIT) + (op != XR_XIR_LOCAL_NEW);
}
/* What a reference or a binding of this type holds. */
static inline XrXirType xr_xir_contents(const XrXirTypes *types, XrXirType type) {
    return xr_xir_type_is_cell(types, type) ? xr_xir_cell_element(types, type) : type;
}

/* A present Unit has a tag and an exact zero value, not an SSA payload. The
 * operand of the instruction that makes it is a filler and names no value. */
static inline bool xr_xir_nullable_is_unit(const XrXirTypes *types,XrXirType type) {
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    return node && node->kind==XR_XIR_TYPE_NULLABLE && node->element==XR_XIR_UNIT;
}

typedef enum XrXirPlaceKind {
    XR_XIR_PLACE_NONE, XR_XIR_PLACE_LOCAL, XR_XIR_PLACE_SLOT,
    XR_XIR_PLACE_FIELD, XR_XIR_PLACE_INDEX, XR_XIR_PLACE_UNWRAP, XR_XIR_PLACE_OBJECT, XR_XIR_PLACE_LENT
} XrXirPlaceKind;

typedef enum XrXirOperandRole {
    XR_XIR_OPERAND_VALUE, XR_XIR_OPERAND_READ, XR_XIR_OPERAND_WRITE
} XrXirOperandRole;

/* Classification grants neither type validity nor permissions or dominance. */
static inline XrXirPlaceKind xr_xir_place_op_kind(XrXirOp op) {
    if (xr_xir_op_is_binding(op)) return XR_XIR_PLACE_LOCAL;
    if (op == XR_XIR_SLOT_PLACE) return XR_XIR_PLACE_SLOT;
    if (op == XR_XIR_FIELD_PLACE) return XR_XIR_PLACE_FIELD;
    if (op == XR_XIR_INDEX_PLACE) return XR_XIR_PLACE_INDEX;
    if (op == XR_XIR_UNWRAP_PLACE) return XR_XIR_PLACE_UNWRAP;
    if (op == XR_XIR_OBJECT_PLACE) return XR_XIR_PLACE_OBJECT;
    if (op == XR_XIR_LOAN_PLACE) return XR_XIR_PLACE_LENT;
    return XR_XIR_PLACE_NONE;
}

/* A part of the place that the first operand names, or all of it through a loan. */
static inline bool xr_xir_place_is_projection(XrXirPlaceKind kind) {
    return kind == XR_XIR_PLACE_FIELD || kind == XR_XIR_PLACE_INDEX || kind == XR_XIR_PLACE_UNWRAP ||
        kind == XR_XIR_PLACE_LENT;
}
static inline bool xr_xir_op_is_projection(XrXirOp op) {
    return xr_xir_place_is_projection(xr_xir_place_op_kind(op));
}

/* A whole binding: one of this function or one of a module. */
static inline bool xr_xir_place_is_binding(XrXirPlaceKind kind) {
    return kind == XR_XIR_PLACE_LOCAL || kind == XR_XIR_PLACE_SLOT;
}

static inline XrXirPlaceKind xr_xir_place_kind(const XrXirFunction *function, uint32_t value) {
    if (!function || !function->instructions || value < function->parameter_count ||
        value - function->parameter_count >= function->instruction_count) return XR_XIR_PLACE_NONE;
    return xr_xir_place_op_kind(function->instructions[value - function->parameter_count].op);
}

/* The place that VALUE names, without the loans that it is reached through last. */
static inline uint32_t xr_xir_lent_place(const XrXirFunction *function, uint32_t value) {
    for (uint32_t steps = 0; steps < function->instruction_count &&
        xr_xir_place_kind(function, value) == XR_XIR_PLACE_LENT; ++steps)
        value = function->instructions[value - function->parameter_count].args[0];
    return value;
}
/* The loan that gives the right to a place, or to a reference to one, and
 * UINT32_MAX for a place that is reached by its own name. */
static inline uint32_t xr_xir_place_loan(const XrXirFunction *function, uint32_t value) {
    for (uint32_t steps = 0; steps < function->instruction_count && value >= function->parameter_count &&
        value - function->parameter_count < function->instruction_count; ++steps) {
        const XrXirInstruction *op = &function->instructions[value - function->parameter_count];
        if (op->op == XR_XIR_LOAN_PLACE) return op->args[1];
        if (op->op != XR_XIR_PLACE_BORROW && !xr_xir_place_is_projection(xr_xir_place_op_kind(op->op))) break;
        value = op->args[0];
    }
    return UINT32_MAX;
}

/* A Cell value is itself the root of the places in its contents. */
static inline bool xr_xir_is_cell_root(const XrXirTypes *types, const XrXirFunction *function, uint32_t value) {
    return xr_xir_place_kind(function, value) == XR_XIR_PLACE_NONE &&
        xr_xir_type_is_cell(types, xr_xir_operand_type(function, value));
}
/* A place path starts at a binding or at a Cell that refers to one. */
static inline bool xr_xir_is_root(const XrXirTypes *types, const XrXirFunction *function, uint32_t value) {
    return xr_xir_place_is_binding(xr_xir_place_kind(function, value)) || xr_xir_is_cell_root(types, function, value);
}
/* A reference to a whole binding touches nothing. Its uses name the binding. */
static inline bool xr_xir_op_borrows_binding(const XrXirFunction *function, const XrXirInstruction *op) {
    return op->op == XR_XIR_PLACE_BORROW && xr_xir_place_is_binding(xr_xir_place_kind(function, op->args[0]));
}
/* The binding that VALUE is a reference to, or VALUE itself. */
static inline uint32_t xr_xir_borrowed_binding(const XrXirFunction *function, uint32_t value) {
    if (value < function->parameter_count || value - function->parameter_count >= function->instruction_count)
        return value;
    const XrXirInstruction *op = &function->instructions[value - function->parameter_count];
    return xr_xir_op_borrows_binding(function, op) ? op->args[0] : value;
}

/* Whether OP only puts a function into a nullable value, or takes it out of
 * one. Its result stands for the function that its operand is. */
static inline bool xr_xir_op_same_function(const XrXirTypes *types, const XrXirInstruction *op) {
    return (op->op == XR_XIR_NULLABLE_SOME && xr_xir_type_holds_function(types, op->type)) ||
        (op->op == XR_XIR_NULLABLE_UNWRAP && xr_xir_type_is_callable(types, op->type) &&
            !xr_xir_type_is_c_callable(types, op->type));
}

/* The function without captures that the function value VALUE is, whatever type it has there, or UINT32_MAX. */
static inline uint32_t xr_xir_plain_function(const XrXirFunction *function, uint32_t value) {
    while (value >= function->parameter_count && value - function->parameter_count < function->instruction_count) {
        const XrXirInstruction *op = &function->instructions[value - function->parameter_count];
        if (op->op == XR_XIR_FUNCTION_REF) return op->args[1] ? UINT32_MAX : (uint32_t)op->immediate;
        if (op->op != XR_XIR_COPY && op->op != XR_XIR_VALUE_TAKE && op->op != XR_XIR_FUNCTION_WEAKEN &&
            op->op != XR_XIR_NULLABLE_SOME && op->op != XR_XIR_NULLABLE_UNWRAP) break;
        value = op->args[0];
    }
    return UINT32_MAX;
}

/* The type of what an operation reads or writes through its receiver. */
static inline XrXirType xr_xir_place_type(const XrXirTypes *types, const XrXirFunction *function, uint32_t value) {
    XrXirType type = xr_xir_operand_type(function, value);
    return xr_xir_is_cell_root(types, function, value) ? xr_xir_cell_element(types, type) : type;
}

/* A read or write names a place, or a Cell whose contents it takes. */
static inline bool xr_xir_op_reads_cell(const XrXirFunction *function, const XrXirInstruction *op) {
    return op->op == XR_XIR_PLACE_READ && xr_xir_place_kind(function, op->args[0]) == XR_XIR_PLACE_NONE;
}
static inline bool xr_xir_op_reads_local(const XrXirFunction *function, const XrXirInstruction *op) {
    return op->op == XR_XIR_PLACE_READ && xr_xir_place_kind(function, op->args[0]) == XR_XIR_PLACE_LOCAL;
}
static inline bool xr_xir_op_reads_slot(const XrXirFunction *function, const XrXirInstruction *op) {
    return op->op == XR_XIR_PLACE_READ && xr_xir_place_kind(function, op->args[0]) == XR_XIR_PLACE_SLOT;
}
/* A read of a module constant. The binding got its one value from the
 * initializer of its module, so nothing can write it or lend it for writing. */
static inline bool xr_xir_op_reads_constant(const XrXirDeclarations *declarations, const XrXirFunction *function,
    const XrXirInstruction *op) {
    return xr_xir_op_reads_slot(function, op) &&
        !declarations->slots[function->instructions[op->args[0] - function->parameter_count].immediate].mutable;
}
static inline bool xr_xir_op_writes_cell(const XrXirFunction *function, const XrXirInstruction *op) {
    return op->op == XR_XIR_PLACE_WRITE && xr_xir_place_kind(function, op->args[0]) == XR_XIR_PLACE_NONE;
}
static inline bool xr_xir_op_writes_local(const XrXirFunction *function, const XrXirInstruction *op) {
    return op->op == XR_XIR_PLACE_WRITE && xr_xir_place_kind(function, op->args[0]) == XR_XIR_PLACE_LOCAL;
}
static inline bool xr_xir_op_writes_slot(const XrXirFunction *function, const XrXirInstruction *op) {
    return (op->op == XR_XIR_PLACE_WRITE || op->op == XR_XIR_PLACE_INIT) &&
        xr_xir_place_kind(function, op->args[0]) == XR_XIR_PLACE_SLOT;
}
/* A read or write of a whole binding, by its name or through a reference to it. */
static inline bool xr_xir_op_reads_binding(const XrXirFunction *function, const XrXirInstruction *op) {
    return xr_xir_op_reads_cell(function, op) || xr_xir_op_reads_local(function, op) || xr_xir_op_reads_slot(function, op);
}
static inline bool xr_xir_op_writes_binding(const XrXirFunction *function, const XrXirInstruction *op) {
    return xr_xir_op_writes_cell(function, op) || xr_xir_op_writes_local(function, op) || xr_xir_op_writes_slot(function, op);
}

/* What a whole write stores. Only a binding or a Cell can drop a Unit payload. */
static inline XrXirType xr_xir_written_contents(const XrXirTypes *types, const XrXirFunction *function,
    const XrXirInstruction *op) {
    return xr_xir_is_root(types, function, op->args[0]) ?
        xr_xir_contents(types, xr_xir_operand_type(function, op->args[0])) : XR_XIR_NEVER;
}
/* These give a binding its first value and take over the owner of that value. */
static inline bool xr_xir_op_starts_binding(XrXirOp op) {
    return op == XR_XIR_LOCAL_NEW || op == XR_XIR_PLACE_INIT;
}
static inline bool xr_xir_op_stores_contents(XrXirOp op) {
    return op == XR_XIR_LOCAL_NEW || op == XR_XIR_PLACE_WRITE || op == XR_XIR_PLACE_INIT;
}
/* The operands of an operation that stores the whole contents of a binding or a place. */
static inline uint32_t xr_xir_stored_contents_operands(const XrXirTypes *types, const XrXirFunction *function,
    const XrXirInstruction *op) {
    return xr_xir_contents_operands(op->op == XR_XIR_LOCAL_NEW ? op->type :
        xr_xir_written_contents(types, function, op), op->op);
}

/* These operations change the length of the Array their first operand's place names. */
static inline bool xr_xir_op_resizes(XrXirOp op) {
    return op == XR_XIR_ARRAY_PUSH || op == XR_XIR_BYTE_ARRAY_APPEND || op == XR_XIR_BYTE_ARRAY_REPEAT ||
        op == XR_XIR_ARRAY_CUT;
}

/* A view is a loan that a value carries. Whoever holds the value may use it. */
static inline bool xr_xir_type_is_view(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && (node->kind == XR_XIR_TYPE_SLICE || node->kind == XR_XIR_TYPE_MUT_SLICE);
}
/* A range is taken from a place that holds the elements, or from a view. A
 * range of a view is a part of the loan that the view carries already. */
static inline bool xr_xir_range_of_view(const XrXirTypes *types, const XrXirFunction *function,
    const XrXirInstruction *op) {
    return op->op == XR_XIR_RANGE_BORROW &&
        xr_xir_type_is_view(types, xr_xir_operand_type(function, function->operands[op->args[0]]));
}
/* The view whose elements an operation counts, reads or writes. An Array
 * operation has the same meaning on a view as on the Array it was taken from. */
static inline bool xr_xir_op_accesses_view(const XrXirTypes *types, const XrXirFunction *function,
    const XrXirInstruction *op, uint32_t *view) {
    if (op->op != XR_XIR_ARRAY_LEN && op->op != XR_XIR_ARRAY_GET && op->op != XR_XIR_ARRAY_SET &&
        op->op != XR_XIR_RANGE_COPY) return false;
    *view = op->op == XR_XIR_ARRAY_SET ? function->operands[op->args[0]] : op->args[0];
    return xr_xir_type_is_view(types, xr_xir_operand_type(function, *view));
}

/* Ordinals describe expanded semantic operands, including the table of ARRAY_SET. */
static inline XrXirOperandRole xr_xir_operand_role(XrXirOp op, uint32_t ordinal) {
    if (!ordinal && (op == XR_XIR_MAP_GET || op == XR_XIR_MAP_INDEX || op == XR_XIR_HASH_KEYS ||
        op == XR_XIR_HASH_VALUES || op == XR_XIR_HASH_CONTAINS || op == XR_XIR_HASH_LEN ||
        op == XR_XIR_HASH_KEY_AT || op == XR_XIR_MAP_VALUE_AT))
        return XR_XIR_OPERAND_READ;
    if (!ordinal && (op == XR_XIR_MAP_SET || op == XR_XIR_SET_ADD ||
        op == XR_XIR_HASH_DELETE || op == XR_XIR_HASH_CLEAR)) return XR_XIR_OPERAND_WRITE;
    if (!ordinal && (op == XR_XIR_ARRAY_GET || op == XR_XIR_ARRAY_LEN || op == XR_XIR_ARRAY_CAPACITY || op == XR_XIR_PLACE_READ ||
        xr_xir_op_is_projection(op) || op == XR_XIR_RANGE_BORROW || op == XR_XIR_PLACE_LOAN)) return XR_XIR_OPERAND_READ;
    if (!ordinal && (op == XR_XIR_ARRAY_SET || xr_xir_op_resizes(op) || op == XR_XIR_STRUCT_SET ||
        op == XR_XIR_PLACE_WRITE || op == XR_XIR_PLACE_INIT || op == XR_XIR_PLACE_BORROW || op == XR_XIR_PLACE_TAKE || op == XR_XIR_STRING_APPEND))
        return XR_XIR_OPERAND_WRITE;
    return XR_XIR_OPERAND_VALUE;
}

static inline bool xr_xir_op_is_call_invoke(XrXirOp op) {
    return op == XR_XIR_INVOKE || op == XR_XIR_INVOKE_INDIRECT ||
        op == XR_XIR_INVOKE_DEFAULT || op == XR_XIR_INVOKE_REQUIREMENT;
}

/* A call of an interface method on a value of a type parameter. */
static inline bool xr_xir_op_is_requirement(XrXirOp op) {
    return op == XR_XIR_CALL_REQUIREMENT || op == XR_XIR_INVOKE_REQUIREMENT;
}
/* Its immediate names the interface and, in the lower half, the method. */
static inline int64_t xr_xir_requirement(uint32_t interface, uint32_t member) {
    return (int64_t)((uint64_t)interface << 32 | member);
}
static inline uint32_t xr_xir_required_interface(const XrXirInstruction *op) {
    return (uint32_t)((uint64_t)op->immediate >> 32);
}
static inline uint32_t xr_xir_required_member(const XrXirInstruction *op) { return (uint32_t)op->immediate; }

/* Passes its values to the parameters of the function that it names, now or,
 * for a task and a generator, when the body starts. */
static inline bool xr_xir_op_passes_arguments(XrXirOp op) {
    return op == XR_XIR_CALL || op == XR_XIR_INVOKE || xr_xir_op_is_spawn(op) || op == XR_XIR_GENERATOR_NEW;
}
static inline bool xr_xir_op_references_function(XrXirOp op) {
    return xr_xir_op_passes_arguments(op) || op == XR_XIR_FUNCTION_REF;
}
/* A scoped spawn's first value belongs to its lexical owner, not the worker.
 * Callers still validate the complete operand table and actual group proof. */
static inline bool xr_xir_direct_argument_range(const XrXirInstruction *op,uint32_t *first,uint32_t *count) {
    uint32_t prefix=xr_xir_op_is_scoped_spawn(op->op)?1u:0u;
    if(op->args[1]<prefix || op->args[0]>UINT32_MAX-prefix) return false;
    *first=op->args[0]+prefix;*count=op->args[1]-prefix;return true;
}
/* Whether the call OP takes over the value of its operand ARGUMENT, because the
 * parameter it goes to is `move`. */
static inline bool xr_xir_call_consumes(const XrXirModule *module, const XrXirFunction *function,
    const XrXirInstruction *op, uint32_t argument) {
    if (xr_xir_op_passes_arguments(op->op)) {
        const uint32_t prefix = xr_xir_op_is_scoped_spawn(op->op) ? 1u : 0u;
        if (argument < prefix) return false;
        argument -= prefix;
        const XrXirFunction *callee = &module->functions[op->immediate];
        return xr_xir_declared_parameter_mode(module->types, callee->parameters[argument],
            callee->consume_parameters, callee->consume_parameter_count, argument) == XR_PARAM_MOVE;
    }
    if (op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT) {
        const XrXirTypeNode *signature = xr_xir_callable_signature(module->types,
            xr_xir_operand_type(function, (uint32_t) op->immediate));
        return signature && argument < signature->parameter_count && signature->parameters[argument].mode == XR_PARAM_MOVE;
    }
    if (xr_xir_op_is_requirement(op->op) && argument) {
        const XrXirTypeNode *signature = xr_xir_callable_signature(module->types,
            module->types->interfaces->declarations[xr_xir_required_interface(op)].methods[xr_xir_required_member(op)].signature);
        return signature->parameters[argument - 1].mode == XR_PARAM_MOVE;
    }
    return false;
}
/* The declaration role is retained even when specialization removes every yield. */
static inline bool xr_xir_function_is_generator(const XrXirModule *module,uint32_t function) {
    return module && module->declarations && module->declarations->functions && function<module->function_count &&
        (module->declarations->functions[function].promises & XR_XIR_FUNCTION_GENERATOR)!=0;
}
static inline XrXirType xr_xir_function_completion(const XrXirModule *module,uint32_t function) {
    return xr_xir_function_is_generator(module,function) ? XR_XIR_UNIT : module->functions[function].result;
}
/* Calling a generator constructs an Iterator. Its body can report errors
 * only when the iterator advances. Unit is never a valid error bound. */
static inline XrXirType xr_xir_function_body_error(const XrXirModule *module, uint32_t function) {
    const XrXirFunction *body = &module->functions[function];
    if (!xr_xir_function_is_generator(module, function)) return body->error_type;
    const XrXirTypeNode *iterator = xr_xir_type_node(module->types, body->result);
    return iterator && iterator->kind == XR_XIR_TYPE_ITERATOR ? iterator->result : XR_XIR_UNIT;
}
/* A return and a yield read as many values as the signature of the function
 * says: none for Unit. The end of a generator reads none, whatever its
 * Iterator yields. */
static inline bool xr_xir_op_answers(XrXirOp op) {
    return op == XR_XIR_RETURN || op == XR_XIR_GENERATOR_YIELD;
}
static inline uint32_t xr_xir_answer_operands(const XrXirModule *module, const XrXirFunction *function, XrXirOp op) {
    return (op == XR_XIR_GENERATOR_YIELD ? xr_xir_iterator_element(module->types, function->result) :
        xr_xir_function_completion(module, (uint32_t) (function - module->functions))) != XR_XIR_UNIT;
}
/* Prior module/declaration verification is required; roles do not grant access. */
static inline bool xr_xir_function_has_go_role(const XrXirModule *module, uint32_t function) {
    const XrXirDeclarations *d = module->declarations;
    if (!d || function >= module->function_count) return false;
    const XrXirFunctionIdentity *identity = &d->functions[function];
    return !identity->test_role &&
        function != d->modules[identity->module].initializer;
}
/* The shared cell is reached through an ordinary owned value, never a place. */
static inline bool xr_xir_op_is_atomic(XrXirOp op) {
    return op >= XR_XIR_ATOMIC_NEW && op <= XR_XIR_ATOMIC_TO_STRING;
}
static inline bool xr_xir_op_is_channel(XrXirOp op) {
    return (op>=XR_XIR_CHANNEL_NEW && op<=XR_XIR_CHANNEL_RECV_TIMEOUT) ||
        op==XR_XIR_CHANNEL_PRODUCE || op==XR_XIR_CHANNEL_MERGE;
}
/* Only already-proved SSA constructors expose a known ordinal. Parameters and
 * arbitrary arithmetic/immediates remain dynamic; the runtime checks them. */
static inline XrXirStatus xr_xir_atomic_known_ordering(const XrXirFunction *function,
    const XrXirTypes *types, XrXirType nullable, uint32_t value, int *ordinal) {
    XrXirType expected = nullable;
    *ordinal = -1;
    for (uint32_t steps = 0; steps < function->instruction_count; ++steps) {

        if (value < function->parameter_count) return XR_XIR_OK;
        uint32_t index = value - function->parameter_count;
        if (index >= function->instruction_count) return XR_XIR_BAD_VALUE;
        const XrXirInstruction *in = &function->instructions[index];
        if (in->type != expected) return XR_XIR_OK;
        if (in->op == XR_XIR_COPY || in->op == XR_XIR_SCALAR_COPY || in->op == XR_XIR_OWNED_RETAIN) {
            value = in->args[0];continue;
        }
        if (expected == nullable && in->op == XR_XIR_NULLABLE_NONE) {
            *ordinal = 4;return XR_XIR_OK;
        }
        if (expected == nullable && in->op == XR_XIR_NULLABLE_SOME) {
            expected = xr_xir_nullable_element(types, nullable);value = in->args[0];continue;
        }
        if (expected != nullable && in->op == XR_XIR_ENUM_NEW && !in->args[1] &&
            in->immediate >= 0 && in->immediate < 5) *ordinal = (int)in->immediate;
        return XR_XIR_OK;
    }
    return XR_XIR_OK;
}
static inline uint32_t xr_xir_atomic_required_operands(XrXirOp op) {
    if (op == XR_XIR_ATOMIC_COMPARE_EXCHANGE) return 3;
    if (op == XR_XIR_ATOMIC_STORE || (op >= XR_XIR_ATOMIC_ADD && op <= XR_XIR_ATOMIC_SWAP)) return 2;
    return 1;
}
/* Semantic operand arity for an instruction of a verified function in module.
 * PHI table entries alternate predecessor and value. An indirect callee is a
 * separate SSA use in immediate. Owner-slot metadata contributes no operands. */
XR_FUNC uint32_t xir_instruction_operand_count(const XrXirFunction *, const XrXirInstruction *,
    const XrXirModule *);

static inline bool xr_xir_op_uses_operand_table(XrXirOp op) {
    if (op==XR_XIR_PTR_STORE || op==XR_XIR_PTR_COPY || op==XR_XIR_BYTE_ARRAY_REPEAT ||
        op==XR_XIR_ARRAY_CUT || op==XR_XIR_FIXED_ARRAY_UPDATE) return true;
    if (op == XR_XIR_CALL_INTRINSIC) return true;
    return xr_xir_op_references_function(op) || xr_xir_op_is_requirement(op) || op == XR_XIR_CALL_INDIRECT || op == XR_XIR_INVOKE_INDIRECT ||
        op == XR_XIR_PRINT || op == XR_XIR_PHI || op == XR_XIR_CHANNEL_SELECT || op == XR_XIR_FIXED_ARRAY_NEW || op == XR_XIR_ARRAY_NEW || op == XR_XIR_ARRAY_SET ||
        op == XR_XIR_STRUCT_NEW || op == XR_XIR_ENUM_NEW || op == XR_XIR_CLASS_NEW || op == XR_XIR_STRING_INDEX_OF || op == XR_XIR_STRING_REPLACE ||
        op == XR_XIR_TUPLE_NEW || op == XR_XIR_RANGE_CHECK || op==XR_XIR_CHANNEL_TRY_SEND ||
        op==XR_XIR_CHANNEL_SEND || op==XR_XIR_CHANNEL_RECV_OR || op==XR_XIR_CHANNEL_MERGE ||
        op==XR_XIR_CHANNEL_SEND_TIMEOUT || op==XR_XIR_CHANNEL_RECV_TIMEOUT ||
        op == XR_XIR_MAP_NEW || op == XR_XIR_MAP_LITERAL || op == XR_XIR_SET_NEW || op == XR_XIR_MAP_SET ||
        op == XR_XIR_RANGE_BORROW || op == XR_XIR_BORROW_END ||
        (xr_xir_op_is_atomic(op) && op != XR_XIR_ATOMIC_NEW);
}
/* Table offsets are meaningful only for a nonempty range. Validate the
 * encoded count before any consumer forms a pointer into the table. */
static inline bool xr_xir_operand_table_range_valid(const XrXirFunction *function,
    const XrXirInstruction *op) {
    uint32_t first = op->args[0], count = op->args[1];
    if (count > 65536u + xr_xir_op_is_scoped_spawn(op->op) || first > function->operand_count ||
        count > function->operand_count - first || (count ? !function->operands : first != 0)) return false;
    switch (op->op) {
    case XR_XIR_MAP_SET: case XR_XIR_ARRAY_SET: case XR_XIR_STRING_INDEX_OF:
    case XR_XIR_STRING_REPLACE: case XR_XIR_BYTE_ARRAY_REPEAT: case XR_XIR_ARRAY_CUT: case XR_XIR_RANGE_CHECK:
        return count == 3;
    default: return true;
    }
}

/* These are physical owned-slot identities, not SSA reads or place accesses.
 * Their bounds and types require independent verification. */
static inline bool xr_xir_op_uses_owner_slots(XrXirOp op) { return op==XR_XIR_BORROW_END; }
static inline bool xr_xir_op_uses_type_arguments(XrXirOp op) {
    return xr_xir_op_references_function(op) || xr_xir_op_is_requirement(op) || op == XR_XIR_CALL_DEFAULT || op == XR_XIR_INVOKE_DEFAULT;
}
#endif // XXIR_OPERAND_ROLES_H
