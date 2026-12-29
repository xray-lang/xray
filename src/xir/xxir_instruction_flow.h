/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_instruction_flow.h - Shared structural instruction successors
 *
 * KEY CONCEPT:
 *   Only fallthrough, declared targets and a cancelled wait can transfer
 *   control. The last enters the unwind tree of the block that waits.
 *   Consumers retain their own branch filters and transfer functions.
 */
#ifndef XXIR_INSTRUCTION_FLOW_H
#define XXIR_INSTRUCTION_FLOW_H
#include "xxir.h"

typedef enum XirInstructionFlowKind {
    XIR_INSTRUCTION_FLOW_NEXT = 1,
    XIR_INSTRUCTION_FLOW_TARGET = 2,
    /* Terminal observation in storage analysis, never a CFG successor. */
    XIR_INSTRUCTION_FLOW_PANIC = 4,
    XIR_INSTRUCTION_FLOW_UNWIND = 8
} XirInstructionFlowKind;
enum {
    XIR_INSTRUCTION_FLOW_ALL = XIR_INSTRUCTION_FLOW_NEXT | XIR_INSTRUCTION_FLOW_TARGET,
    XIR_INSTRUCTION_FLOW_ANY = XIR_INSTRUCTION_FLOW_NEXT | XIR_INSTRUCTION_FLOW_TARGET | XIR_INSTRUCTION_FLOW_UNWIND
};

typedef struct XirInstructionFlowEdge {
    uint32_t source, target, target_block, ordinal;
    XirInstructionFlowKind kind;
} XirInstructionFlowEdge;
typedef XrXirStatus (*XirInstructionFlowVisitor)(void *, const XirInstructionFlowEdge *);
typedef struct XirInstructionFlowPoint {
    const XrXirFunction *function;
    const XrXirInstruction *op;
    uint32_t instruction, block;
} XirInstructionFlowPoint;

static inline bool xr_xir_instruction_has_panic_port(XrXirOp op) {
    switch (op) {
    case XR_XIR_CONST_BOOL: case XR_XIR_CONST_INT:
    case XR_XIR_FUNCTION_REF: case XR_XIR_FUNCTION_WEAKEN:
    case XR_XIR_COPY: case XR_XIR_SCALAR_COPY: case XR_XIR_OWNED_RETAIN:
    case XR_XIR_DATA_UNION_IS: case XR_XIR_DATA_UNION_GET: case XR_XIR_RELEASE:
        return false;
    default: return true;
    }
}

/* The first operation from AT on that does more than end an owner. */
static inline uint32_t xr_xir_next_operation(const XrXirFunction *function, uint32_t at) {
    while (at < function->instruction_count && function->instructions[at].op == XR_XIR_RELEASE) ++at;
    return at;
}

/* Closing releases the producer without resuming it. */
static inline bool xr_xir_op_advances_iterator(XrXirOp op) {
    return op == XR_XIR_ITERATOR_HAS_NEXT || op == XR_XIR_ITERATOR_NEXT || op == XR_XIR_ITERATOR_NTH;
}

/* A cancelled task stops only at these operations. A call stops where its
 * callee does. The join at the end of a scope's body is a wait like the others.
 * The joins of the other ways out drain a group whose end is already decided,
 * so no cancellation ends them. */
static inline bool xr_xir_instruction_may_cancel(const XrXirInstruction *op) {
    switch (op->op) {
    case XR_XIR_CALL: case XR_XIR_CALL_DEFAULT: case XR_XIR_CALL_REQUIREMENT: case XR_XIR_CALL_INDIRECT:
    case XR_XIR_INVOKE: case XR_XIR_INVOKE_DEFAULT: case XR_XIR_INVOKE_REQUIREMENT: case XR_XIR_INVOKE_INDIRECT:
    case XR_XIR_TASK_YIELD: case XR_XIR_GENERATOR_YIELD:
    case XR_XIR_TASK_AWAIT: case XR_XIR_TASK_AWAIT_RESULT: case XR_XIR_TASK_TIMEOUT:
    case XR_XIR_CHANNEL_SEND: case XR_XIR_CHANNEL_RECV: case XR_XIR_CHANNEL_RECV_OR:
    case XR_XIR_CHANNEL_SEND_TIMEOUT: case XR_XIR_CHANNEL_RECV_TIMEOUT: case XR_XIR_CHANNEL_SELECT:
        return true;
    case XR_XIR_SCOPE_JOIN: return op->immediate == 0;
    default: return xr_xir_op_advances_iterator(op->op);
    }
}
/* Whether control can pass from this point of a covered block to its unwind
 * tree. The entry of the block counts as well, so a tree is reached whenever
 * a block that it covers is. */
static inline bool xr_xir_instruction_unwinds(const XrXirFunction *function, const XrXirBlock *block,
    uint32_t instruction) {
    return block->unwind && (instruction == block->first ||
        xr_xir_instruction_may_cancel(&function->instructions[instruction]));
}

/* The blocks that can follow a block. The declared targets come first, in
 * order; the unwind tree follows them. Returns how many there are. */
static inline uint32_t xr_xir_block_successors(const XrXirFunction *function, uint32_t block,
    uint32_t output[3]) {
    static const uint8_t edges[XR_XIR_OP_COUNT] = {0,
#define XR_XIR_OP(name, stages, rule, operands, successors, terminal) successors,
#include "xxir_ops.def"
#undef XR_XIR_OP
    };
    const XrXirBlock *source = &function->blocks[block];
    const XrXirInstruction *end = &function->instructions[source->first + source->count - 1];
    uint32_t count = 0;
    for (; count < edges[end->op]; ++count) output[count] = end->targets[count];
    if (source->unwind) output[count++] = source->unwind - 1;
    return count;
}

/* Detached initialization may name its synthetic instruction-count exit.
 * Admission and consumer-specific reachability remain separate obligations. */
static inline XrXirStatus xr_xir_instruction_flow_point(const XirInstructionFlowPoint *point,
    uint32_t kinds, XirInstructionFlowVisitor visit, void *context) {
    static const struct { uint8_t edges; bool terminal; } rules[XR_XIR_OP_COUNT] = {
        {0, false},
#define XR_XIR_OP(name, stages, rule, operands, edges, terminal) {edges, terminal != 0},
#include "xxir_ops.def"
#undef XR_XIR_OP
    };
    if (!point || !point->function || !point->op) return XR_XIR_BAD_STRUCTURE;
    const XrXirFunction *function = point->function;
    const XrXirInstruction *op = point->op;
    uint32_t instruction = point->instruction, block = point->block;
    if (!visit || !function->blocks ||
        instruction >= function->instruction_count || block >= function->block_count ||
        (kinds & ~(uint32_t)XIR_INSTRUCTION_FLOW_ANY)) return XR_XIR_BAD_STRUCTURE;
    const XrXirBlock *source = &function->blocks[block];
    if (instruction < source->first || instruction - source->first >= source->count ||
        !op->op || (uint32_t)op->op >= XR_XIR_OP_COUNT) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = XR_XIR_OK;
    if ((kinds & XIR_INSTRUCTION_FLOW_NEXT) && !rules[op->op].terminal) {
        XirInstructionFlowEdge edge = {instruction, instruction + 1, block, 0, XIR_INSTRUCTION_FLOW_NEXT};
        status = visit(context, &edge);
    }
    for (uint32_t e = 0; status == XR_XIR_OK && (kinds & XIR_INSTRUCTION_FLOW_TARGET) &&
        e < rules[op->op].edges; ++e) {
        uint32_t target = op->targets[e];
        if (target >= function->block_count || function->blocks[target].first > function->instruction_count)
            return XR_XIR_BAD_STRUCTURE;
        XirInstructionFlowEdge edge = {instruction, function->blocks[target].first,
            target, e, XIR_INSTRUCTION_FLOW_TARGET};
        status = visit(context, &edge);
    }
    if (status == XR_XIR_OK && (kinds & XIR_INSTRUCTION_FLOW_UNWIND) && source->unwind &&
        (instruction == source->first || xr_xir_instruction_may_cancel(op))) {
        uint32_t target = source->unwind - 1;
        if (target >= function->block_count || function->blocks[target].first > function->instruction_count)
            return XR_XIR_BAD_STRUCTURE;
        XirInstructionFlowEdge edge = {instruction, function->blocks[target].first,
            target, 0, XIR_INSTRUCTION_FLOW_UNWIND};
        status = visit(context, &edge);
    }
    return status;
}
static inline XrXirStatus xr_xir_instruction_flow_visit(const XrXirFunction *function,
    uint32_t instruction, uint32_t block, uint32_t kinds,
    XirInstructionFlowVisitor visit, void *context) {
    if (!function || !function->instructions || instruction >= function->instruction_count)
        return XR_XIR_BAD_STRUCTURE;
    XirInstructionFlowPoint point = {function, &function->instructions[instruction], instruction, block};
    return xr_xir_instruction_flow_point(&point, kinds, visit, context);
}
#endif // XXIR_INSTRUCTION_FLOW_H
