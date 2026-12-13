/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc.h - Typed scalar register bytecode.
 *
 * KEY CONCEPT:
 *   Instructions occupy one 32-bit word. Registers contain untagged bits;
 *   instruction selection supplies their types. This is an internal API for
 *   trusted, in-process programs, not a serialized bytecode loader. Code and
 *   descriptors are validated once at preparation, never during dispatch.
 */

#ifndef XRBC_H
#define XRBC_H

#include "base/xdefs.h"
#include "shared/xr_math_host_ops.h"
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_module_state.h"
#include "xray_native_values.h"
#include "xray_native_function.h"

#define XR_RBC_REGISTER_COUNT_MAX 255u
#define XR_RBC_SPILL_COUNT_MAX 65535u
/* A direct callee receives at most this many physical scalar parameters in
 * its register window. Further scalar parameters arrive in its spill bank,
 * like stack-passed arguments in a native calling convention. The bound keeps
 * two full windows (its own parameters and an outgoing call) plus temporaries
 * inside the 255 addressable registers of one activation. */
#define XR_RBC_REGISTER_PARAMETER_MAX 64u
#define XR_RBC_JUMP_MIN (-8388608)
#define XR_RBC_JUMP_MAX 8388607

// A zero operand in a format is reserved and must be encoded as zero.
#define XR_RBC_OPS(X)                                                                              \
    X(MOV, AB)                                                                                     \
    X(LOADK, ABX)                                                                                  \
    X(LOADI, ASBX)                                                                                 \
    X(ADD, ABC)                                                                                    \
    X(SUB, ABC)                                                                                    \
    X(MUL, ABC)                                                                                    \
    X(NEG, AB)                                                                                     \
    X(DIV, ABC)                                                                                    \
    X(REM, ABC)                                                                                    \
    X(AND, ABC)                                                                                    \
    X(OR, ABC)                                                                                     \
    X(XOR, ABC)                                                                                    \
    X(SHL, ABC)                                                                                    \
    X(SHR, ABC)                                                                                    \
    X(USHR, ABC)                                                                                   \
    X(LT, AB)                                                                                      \
    X(LE, AB)                                                                                      \
    X(EQ, AB)                                                                                      \
    X(JMP, SJ)                                                                                     \
    X(CALL, ABX)                                                                                   \
    X(CALLN, ABX)                                                                                  \
    X(PRINT, ABX)                                                                                  \
    X(CELL_NEW, ABX)                                                                               \
    X(CELL_READ, AB)                                                                               \
    X(CELL_WRITE, AB)                                                                              \
    X(RET, A)                                                                                      \
    X(RET0, NONE)                                                                                  \
    X(SPILL, ABX)                                                                                  \
    X(RELOAD, ABX)                                                                                 \
    X(FNEG, AB)                                                                                    \
    X(FADD, ABC)                                                                                   \
    X(FSUB, ABC)                                                                                   \
    X(FMUL, ABC)                                                                                   \
    X(FDIV, ABC)                                                                                   \
    X(FEQ, ABC)                                                                                    \
    X(FNE, ABC)                                                                                    \
    X(FLT, ABC)                                                                                    \
    X(FLE, ABC)                                                                                    \
    X(FGT, ABC)                                                                                    \
    X(FGE, ABC)                                                                                    \
    X(ITOF, AB)                                                                                     \
    X(FTOI, AB)                                                                                     \
    X(ADDI, ABS8)                                                                                  \
    X(SUBI, ABS8)                                                                                  \
    X(LTI, ASBX)                                                                                   \
    X(LEI, ASBX)                                                                                   \
    X(GTI, ASBX)                                                                                   \
    X(GEI, ASBX)                                                                                   \
    X(EQI, ASBX)                                                                                   \
    X(MULI, ABS8)                                                                                  \
    X(REMI, ABS8)                                                                                  \
    X(FLEK, ABK8)                                                                                  \
    X(LTU, AB)                                                                                     \
    X(LEU, AB)                                                                                     \
    X(MODULE_BEGIN, ABX)                                                                           \
    X(MODULE_READY, ABX)                                                                           \
    X(STATE_CONSTRUCT, ABX)                                                                        \
    X(STATE_PUBLISH, A)                                                                            \
    X(STATE_INITIALIZE, ABX)                                                                       \
    X(STATE_REFERENCE, ABX)                                                                        \
    X(STATE_READ, ABK8)                                                                            \
    X(STATE_WRITE, ABK8)                                                                            \
    X(AGGREGATE_ACCESS, ABX)                                                                        \
    X(VALUE_ACCESS, ABX)                                                                           \
    X(MAP_READ, ABX) \
    X(STRING_LITERAL_BORROW, ABX) \
    X(STRING_LITERAL_MAP_READ, ABX) \
    X(MAP_EDIT, ABX) \
    X(OWNER_DROP, ABX) \
    X(OWNER_COPY, ABX) \
    X(OWNER_EDGE, ABX) \
    X(OWNER_ARRAY_GET, ABX) \
    X(OWNER_ARRAY_LEN, ABX) \
    X(OWNER_CELL_READ, ABX) \
    X(OWNER_STRING_EQUAL, ABX) \
    X(OWNER_STRING_LENGTH, ABX) \
    X(OWNER_BINDING_MOVE, ABX) \
    X(OWNER_CALL, ABX) \
    X(OWNER_RETURN, ABX) \
    X(ARITHMETIC_PANIC, ABX) \
    X(ZEXT, ABS8) \
    X(SEXT, ABS8) \
    X(SPILL_ARG, ABX) \
    X(ARRAY_HELD_GET, ABC) \
    X(ARRAY_HELD_GET_U8, ABC) \
    X(ARRAY_HELD_SET, ABC) \
    X(ARRAY_HELD_SET_U8, ABC) \
    X(ARRAY_HELD_PUSH, AB) \
    X(ARRAY_HELD_PUSH_U8, AB) \
    X(ARRAY_HELD_LEN, AB) \
    X(OWNER_MAP_INDEX, ABX) \
    X(OWNER_ARRAY_HOLD, ABX) \
    X(OWNER_ARRAY_UNHOLD, ABX) \
    X(OWNER_ADOPT, ABX) \
    X(OWNER_STRING_APPEND, ABX) \
    X(MAP_MEMO, ABC) \
    X(MAP_MEMO_KEEP, AB) \
    X(TASK_SPAWN, ABX) \
    X(TASK_AWAIT, ABC) \
    X(TASK_RELEASE, A) \
    X(TASK_UNWIND_RELEASE, A) \
    X(SLEEP, AB) \
    X(SCOPE_BEGIN, AB) \
    X(SCOPE_MEMBER, AB) \
    X(SCOPE_JOIN, A) \
    X(TASK_CANCEL, A) \
    X(TASK_CHECK_CANCELLED, NONE) \
    X(TASK_BEGIN_CANCEL_UNWIND, A) \
    X(TASK_RAISE_CANCEL, NONE) \
    X(CHANNEL_SEND_RAISE, NONE) \
    X(SLEEP_GUARD, ABC) \
    X(SLEEP_RAISE, NONE) \
    X(TASK_SPAWN_MAIN, ABX) \
    X(TASK_IS_MAIN, A) \
    X(PACKAGE_CALL_I64, ABX) \
    X(TASK_AWAIT_DISCARD_GUARD, AB) \
    X(TASK_AWAIT_RAISE, A) \
    X(SCOPE_DRAIN_SLEEP, A) \
    X(SCOPE_DRAIN_SUBMIT, A) \
    X(SCOPE_JOIN_CHECK, AB) \
    X(SCOPE_FINISH_OK, A) \
    X(SCOPE_OPEN_FAILED, AB) \
    X(SCOPE_SUBMIT_FAILED, AB) \
    X(SCOPE_OPEN_STATUS, AB) \
    X(SCOPE_RAISE_OPEN, AB) \
    X(SCOPE_RAISE_DRAINED, A) \
    X(TASK_TIMEOUT_UNIT, ABC) \
    X(TASK_MASK_CLEANUP, NONE) \
    X(TASK_RESTORE_CLEANUP, NONE) \
    X(SCOPE_JOIN_ERROR, AB) \
    X(TASK_AWAIT_RAISE_BORROWED, A) \
    X(TASK_SPAWN_BACKGROUND, ABX) \
    X(TASK_SPAWN_MAIN_BACKGROUND, ABX) \
    X(TASK_SPAWN_PINNED, ABX) \
    X(TASK_SPAWN_PINNED_BACKGROUND, ABX) \
    X(THREAD_JOIN, ABC) \
    X(THREAD_DONE, AB) \
    X(RUNE_FROM_I64, AB) \
    X(TASK_YIELD, NONE) \
    X(TASK_TRACK, AB) \
    X(TEST_BEGIN_DEADLINE_UNWIND, A) \
    X(TEST_RAISE_DEADLINE, NONE) \
    X(RUNE_IS_WHITESPACE, AB) \
    X(REPLACED_ERROR_LEAVE, NONE) \
    X(RECOVERY_BASE, NONE) \
    X(RECOVERY_SET, ABX) \
    X(RECOVERY_MARK, NONE) \
    X(FAIL_STATUS, A) \
    X(FAIL_RETURN, NONE) \
    X(UNWIND_BEGIN, NONE) \
    X(UNWIND_END, NONE) \
    X(PANIC_DISCARD, NONE) \
    X(TASK_GUARDED_I64, AB) \
    X(CONTEXT_CAPTURE, A) \
    X(SCOPE_WATCH_UNIT, AB) \
    X(SCOPE_AWAIT_UNIT, AB) \
    X(SCOPE_WATCH_RESULT, ABC) \
    X(SCOPE_DRAIN_PENDING, A) \
    X(SCOPE_CAPTURE_DRAINED, A) \
    X(SCOPE_CAPTURE_OPEN, AB) \
    X(SCOPE_PROPAGATE_PENDING, NONE) \
    X(F32_TO_F64, AB)                                                                              \
    X(F32_NEG, AB)                                                                                 \
    X(F32_ADD, ABC)                                                                                \
    X(F32_SUB, ABC)                                                                                \
    X(F32_MUL, ABC)                                                                                \
    X(F32_DIV, ABC)                                                                                \
    X(F32_EQ, ABC)                                                                                 \
    X(F32_NE, ABC)                                                                                 \
    X(F32_LT, ABC)                                                                                 \
    X(F32_LE, ABC)                                                                                 \
    X(I64_TO_F32, AB)                                                                              \
    X(U64_TO_F32, AB)                                                                              \
    X(U64_TO_F64, AB)                                                                              \
    X(F64_TO_F32, AB)                                                                              \
    X(RUNE_IS_LETTER, AB)                                                                          \
    X(RUNE_IS_NUMBER, AB)                                                                          \
    X(RUNE_IS_ALPHANUMERIC, AB)

typedef enum {
#define XR_RBC_ENUM(name, format) XR_RBC_##name,
    XR_RBC_OPS(XR_RBC_ENUM)
#undef XR_RBC_ENUM
    XR_RBC_OP_COUNT
} XrRbcOp;

/* Dispatch replicas. Every handler ends in its own indirect jump to the next
 * word's handler, and the CPU predicts that jump per jump address. When one
 * opcode occurs twice in a loop body with different successors, its jump
 * alternates between two targets and must be predicted from history, whose
 * tables collide differently each time unrelated handlers move: identical
 * bytecode then runs 10-25% slower in one build than in another. The listed
 * handlers therefore exist XR_RBC_REPLICAS more times as separate copies
 * whose opcodes follow the base opcodes. The builder gives repeated
 * occurrences inside one loop distinct copies; everything except dispatch
 * reads the base opcode through xr_rbc_word_op. */
#define XR_RBC_REPLICATED(X)                                                                       \
    X(MOV) X(LOADK) X(LOADI) X(ADD) X(ADDI) X(SUB) X(SUBI) X(MUL) X(MULI)                          \
    X(LT) X(LE) X(EQ) X(LTU) X(LEU) X(LTI) X(LEI) X(GTI) X(GEI) X(EQI) X(JMP)                      \
    X(ARRAY_HELD_GET) X(ARRAY_HELD_LEN)
#define XR_RBC_REPLICAS 3u

enum {
#define XR_RBC_REPLICA_INDEX(name) XR_RBC_REPLICA_INDEX_##name,
    XR_RBC_REPLICATED(XR_RBC_REPLICA_INDEX)
#undef XR_RBC_REPLICA_INDEX
    XR_RBC_REPLICATED_COUNT
};

enum {
#define XR_RBC_REPLICA_OPS(name)                                                                   \
    XR_RBC_##name##_R1 = XR_RBC_OP_COUNT + XR_RBC_REPLICAS * XR_RBC_REPLICA_INDEX_##name,           \
    XR_RBC_##name##_R2, XR_RBC_##name##_R3,
    XR_RBC_REPLICATED(XR_RBC_REPLICA_OPS)
#undef XR_RBC_REPLICA_OPS
    XR_RBC_WORD_OP_COUNT = XR_RBC_OP_COUNT + XR_RBC_REPLICAS * XR_RBC_REPLICATED_COUNT
};

/* The base opcode of a word, or XR_RBC_OP_COUNT when the low byte names no
 * handler. Only dispatch may read the low byte directly. */
static inline XrRbcOp xr_rbc_word_op(uint32_t word) {
    static const uint8_t bases[] = {
#define XR_RBC_REPLICA_BASE(name) XR_RBC_##name, XR_RBC_##name, XR_RBC_##name,
        XR_RBC_REPLICATED(XR_RBC_REPLICA_BASE)
#undef XR_RBC_REPLICA_BASE
    };
    uint32_t op = word & 255u;
    if (op < XR_RBC_OP_COUNT) return (XrRbcOp)op;
    op -= XR_RBC_OP_COUNT;
    return op < sizeof(bases) ? (XrRbcOp)bases[op] : XR_RBC_OP_COUNT;
}

/* The word as it reads on its base handler; whole-word comparisons use it. */
static inline uint32_t xr_rbc_word_base(uint32_t word) {
    return (word & ~255u) | (uint32_t)xr_rbc_word_op(word);
}

/* 0 when a word runs on its base handler, 1..XR_RBC_REPLICAS on a copy. */
static inline uint32_t xr_rbc_word_replica(uint32_t word) {
    uint32_t op = word & 255u;
    return op >= XR_RBC_OP_COUNT && op < XR_RBC_WORD_OP_COUNT ?
        (op - XR_RBC_OP_COUNT) % XR_RBC_REPLICAS + 1u : 0;
}

/* Whether the base opcode has copies. */
static inline bool xr_rbc_op_replicated(uint32_t op) {
    switch (op) {
#define XR_RBC_REPLICA_CASE(name) case XR_RBC_##name:
    XR_RBC_REPLICATED(XR_RBC_REPLICA_CASE)
#undef XR_RBC_REPLICA_CASE
        return true;
    default:
        return false;
    }
}

/* The word re-encoded to run on copy `replica` (0 is the base handler). Words
 * whose opcode has no copies, and replica numbers out of range, keep their
 * base opcode. Operands never change. */
static inline uint32_t xr_rbc_word_on_replica(uint32_t word, uint32_t replica) {
    uint32_t op = xr_rbc_word_op(word), slot = 0;
    switch (op) {
#define XR_RBC_REPLICA_SLOT(name) case XR_RBC_##name: slot = XR_RBC_REPLICA_INDEX_##name; break;
    XR_RBC_REPLICATED(XR_RBC_REPLICA_SLOT)
#undef XR_RBC_REPLICA_SLOT
    default:
        replica = 0;
        break;
    }
    if (!replica || replica > XR_RBC_REPLICAS) return (word & ~255u) | op;
    return (word & ~255u) | (XR_RBC_OP_COUNT + XR_RBC_REPLICAS * slot + replica - 1u);
}

/* Held Array words read a view register: the borrowed backing of an owner
 * that stays in its Frame home between hold and unhold. GET and LEN read it
 * directly after one bounds check; the _U8 forms move one zero-extended
 * byte. SET and PUSH write in place only while the owner is unshared and the
 * index or spare capacity allows it, then skip the following VALUE_ACCESS
 * word; otherwise that word completes the write. Only compiler-owned code
 * carries them. */
static inline bool xr_rbc_op_is_held(uint32_t op) {
    return op >= XR_RBC_ARRAY_HELD_GET && op <= XR_RBC_ARRAY_HELD_LEN;
}

static inline bool xr_rbc_op_is_exit(uint32_t op) {
    return op == XR_RBC_RET || op == XR_RBC_RET0 || op == XR_RBC_ARITHMETIC_PANIC || op == XR_RBC_TASK_RAISE_CANCEL ||
        op == XR_RBC_CHANNEL_SEND_RAISE || op == XR_RBC_SLEEP_RAISE || op == XR_RBC_TASK_AWAIT_RAISE || op == XR_RBC_TASK_AWAIT_RAISE_BORROWED ||
        op == XR_RBC_SCOPE_RAISE_DRAINED || op == XR_RBC_SCOPE_RAISE_OPEN ||
        op == XR_RBC_SCOPE_PROPAGATE_PENDING || op == XR_RBC_TEST_RAISE_DEADLINE ||
        op == XR_RBC_FAIL_RETURN;
}

static inline bool xr_rbc_arithmetic_panic_code(uint64_t code) {
    return code == 420 || code == 421;
}

/* A comparison owns the branch pair that follows it, so every pass that walks
 * bytecode must agree on the set. Signed and unsigned ordered compares are
 * distinct opcodes because the register file holds raw bits: the same bit
 * pattern is a different ordering depending on the source type. An unsigned
 * compare always reads two registers; the encoded-bound forms stay signed
 * because the immediate field is a sign-extended 16-bit value. */
static inline bool xr_rbc_op_is_comparison(uint32_t op) {
    return op == XR_RBC_LT || op == XR_RBC_LE || op == XR_RBC_EQ ||
        op == XR_RBC_LTU || op == XR_RBC_LEU ||
        (op >= XR_RBC_LTI && op <= XR_RBC_EQI);
}

/* RECOVERY_MARK and UNWIND_BEGIN own the JMP that follows them as a
 * comparison does: either continues after that JMP or at its target. */
static inline bool xr_rbc_op_is_branch(uint32_t op) {
    return xr_rbc_op_is_comparison(op) || op == XR_RBC_RECOVERY_MARK || op == XR_RBC_UNWIND_BEGIN;
}

/* The immediate comparisons read one register and one encoded bound; the
 * register comparisons read two registers. Dataflow needs that distinction. */
static inline bool xr_rbc_op_is_immediate_comparison(uint32_t op) {
    return op >= XR_RBC_LTI && op <= XR_RBC_EQI;
}

typedef struct {
    XrRbcOp op;
    uint32_t a, b, c;
    int64_t immediate;
} XrRbcOperands;

/* The C operand of TASK_AWAIT and THREAD_JOIN identifies what the
 * continuation consumes. THREAD_JOIN never takes XR_RBC_AWAIT_COMPLETION. */
typedef enum XrRbcAwaitMode {
    XR_RBC_AWAIT_I64, XR_RBC_AWAIT_UNIT, XR_RBC_AWAIT_MANAGED, XR_RBC_AWAIT_COMPLETION,
    XR_RBC_AWAIT_OWNED_I64, XR_RBC_AWAIT_OWNED_UNIT, XR_RBC_AWAIT_OWNED_CAPTURE
} XrRbcAwaitMode;

static inline bool xr_rbc_consuming_await(uint32_t mode) {
    return mode == XR_RBC_AWAIT_OWNED_I64 || mode == XR_RBC_AWAIT_OWNED_UNIT || mode == XR_RBC_AWAIT_OWNED_CAPTURE;
}

typedef enum XrRbcRegisterKind {
    XR_RBC_BITS, XR_RBC_STRING, XR_RBC_STRING_CELL, XR_RBC_CALL_WINDOW,
    XR_RBC_STATE, XR_RBC_STATE_REF,
    XR_RBC_ARRAY_I64, XR_RBC_ARRAY_STRING, XR_RBC_ARRAY_I64_CELL, XR_RBC_ARRAY_STRING_CELL,
    XR_RBC_ARRAY_U8, XR_RBC_ARRAY_U64, XR_RBC_ARRAY_U8_CELL, XR_RBC_ARRAY_U64_CELL,
    XR_RBC_ARRAY_I64_REF, XR_RBC_ARRAY_STRING_REF, XR_RBC_ARRAY_U8_REF, XR_RBC_ARRAY_U64_REF,
    XR_RBC_VIEW_FRAME, XR_RBC_VIEW_CELL, XR_RBC_SLICE_I64, XR_RBC_STRING_REF, XR_RBC_FUNCTION,
    XR_RBC_I64_BINDING, XR_RBC_CAPTURED_CELL, XR_RBC_CAPTURED_CELL_BORROW,
    XR_RBC_MAP_STRING_I64, XR_RBC_MAP_STRING_I64_CELL, XR_RBC_MAP_STRING_I64_REF,
    XR_RBC_SET_I64, XR_RBC_BOXED, XR_RBC_ARRAY_F64, XR_RBC_ARRAY_F64_CELL, XR_RBC_ARRAY_F64_REF,
    XR_RBC_TASK_I64, XR_RBC_TASK_UNIT, XR_RBC_TASK_GROUP, XR_RBC_TASK_STRING, XR_RBC_TASK_ARRAY_I64,
    XR_RBC_ARRAY_BOOL, XR_RBC_ARRAY_BOOL_CELL, XR_RBC_ARRAY_BOOL_REF,
    XR_RBC_ARRAY_U32, XR_RBC_ARRAY_U32_CELL, XR_RBC_ARRAY_U32_REF,
    XR_RBC_TASK_CAPTURE, XR_RBC_TASK_BOOL,
    XR_RBC_REGISTER_KIND_COUNT
} XrRbcRegisterKind;

static inline bool xr_rbc_task_kind(XrRbcRegisterKind kind) {
    return kind == XR_RBC_TASK_BOOL || kind == XR_RBC_TASK_I64 || kind == XR_RBC_TASK_UNIT || kind == XR_RBC_TASK_STRING ||
        kind == XR_RBC_TASK_ARRAY_I64 || kind == XR_RBC_TASK_CAPTURE;
}
/* A worker's business error is not part of the register kind: the typed flow
 * records it as the owned handle's origin. */
static inline bool xr_rbc_task_handle(XrRbcRegisterKind kind) {
    return xr_rbc_task_kind(kind);
}

typedef enum XrRbcArrayOperation {
    XR_RBC_ARRAY_NEW, XR_RBC_ARRAY_LEN, XR_RBC_ARRAY_GET, XR_RBC_ARRAY_SET, XR_RBC_ARRAY_PUSH,
    XR_RBC_ARRAY_RETAIN, XR_RBC_ARRAY_DROP, XR_RBC_ARRAY_TAKE,
    XR_RBC_ARRAY_CELL_NEW, XR_RBC_ARRAY_CELL_READ, XR_RBC_ARRAY_CELL_WRITE, XR_RBC_ARRAY_CELL_DROP,
    XR_RBC_ARRAY_REPEAT, XR_RBC_ARRAY_BORROW, XR_RBC_ARRAY_REF_READ, XR_RBC_ARRAY_REF_WRITE,
    XR_RBC_ARRAY_REF_SET, XR_RBC_ARRAY_REF_PUSH, XR_RBC_ARRAY_DISPLAY,
    XR_RBC_MAP_CONTAINS, XR_RBC_MAP_REMOVE, XR_RBC_MAP_CLEAR,
    XR_RBC_MAP_REF_REMOVE, XR_RBC_MAP_REF_CLEAR,
    XR_RBC_MAP_STATE_READ, XR_RBC_MAP_STATE_WRITE, XR_RBC_MAP_INDEX
} XrRbcArrayOperation;

/* A location names one activation-owned bank. Variadic operands remain real
 * locations, so a constructor need not fit all payloads in a call window. */
typedef struct XrRbcArrayLocation { uint32_t index; bool spill; } XrRbcArrayLocation;

typedef struct XrRbcArrayAccess {
    XrRbcArrayOperation operation;
    XrRbcRegisterKind kind;
    XrRbcArrayLocation result;
    uint32_t first, count, cell;
} XrRbcArrayAccess;

// Slot metadata supplies the immutable payload type and mutability. A compact
// instruction indexes this row without narrowing the slot's numeric identity.
typedef struct XrRbcStateAccess {
    uint32_t slot, state, value;
} XrRbcStateAccess;

typedef struct XrRbcAggregateValue { uint32_t type, offset; } XrRbcAggregateValue;
typedef enum XrRbcAggregateOperation {
    XR_RBC_AGGREGATE_NEW, XR_RBC_AGGREGATE_GET, XR_RBC_AGGREGATE_COPY,
    XR_RBC_NULLABLE_NONE, XR_RBC_NULLABLE_SOME, XR_RBC_NULLABLE_IS_SOME,
    /* Construct a nullable i64 from the governed host identity named by slot. */
    XR_RBC_NULLABLE_IDENTITY, XR_RBC_NULLABLE_UNWRAP,
    XR_RBC_AGGREGATE_STATE_READ, XR_RBC_AGGREGATE_STATE_WRITE,
    XR_RBC_AGGREGATE_STATE_CONSTRUCT, XR_RBC_AGGREGATE_STATE_INITIALIZE,
    XR_RBC_AGGREGATE_DISPLAY, XR_RBC_STRING_LIBRARY, XR_RBC_RANGE_CHECK, XR_RBC_AGGREGATE_CALL, XR_RBC_AGGREGATE_RETURN,
    XR_RBC_FUNCTION_REFERENCE, XR_RBC_FUNCTION_CALL, XR_RBC_FUNCTION_RETURN,
    XR_RBC_FUNCTION_OWNED_REFERENCE, XR_RBC_FUNCTION_SCOPE_RETURN,
    XR_RBC_FUNCTION_SCOPE_ENTER, XR_RBC_FUNCTION_SCOPE_LEAVE, XR_RBC_FUNCTION_BIND,
    XR_RBC_FUNCTION_STATE_READ, XR_RBC_FUNCTION_STATE_WRITE,
    XR_RBC_FUNCTION_STATE_CONSTRUCT, XR_RBC_FUNCTION_STATE_INITIALIZE,
    XR_RBC_CAPTURED_CELL_NEW, XR_RBC_CAPTURED_CELL_READ, XR_RBC_CAPTURED_CELL_WRITE, XR_RBC_CAPTURED_CELL_BIND,
    XR_RBC_BOXED_NEW, XR_RBC_BOXED_RETAIN, XR_RBC_BOXED_DROP,
    XR_RBC_BOXED_FIELD, XR_RBC_BOXED_PRESENT, XR_RBC_BOXED_TAKE,
    XR_RBC_BOXED_STATE_READ, XR_RBC_BOXED_STATE_WRITE,
    XR_RBC_BOXED_STATE_CONSTRUCT, XR_RBC_BOXED_STATE_INITIALIZE,
    XR_RBC_AGGREGATE_UPDATE, XR_RBC_NULLABLE_PROCESS_WAIT
} XrRbcAggregateOperation;
static inline bool xr_rbc_nullable_operation(XrRbcAggregateOperation operation) {
    return (operation >= XR_RBC_NULLABLE_NONE && operation <= XR_RBC_NULLABLE_UNWRAP) ||
        operation == XR_RBC_NULLABLE_PROCESS_WAIT;
}
typedef struct XrRbcAggregateAccess {
    XrRbcAggregateOperation operation;
    uint32_t destination, source;
    XrRbcArrayLocation result;
    uint32_t first, count, slot, callee, window;
} XrRbcAggregateAccess;

typedef struct XrRbcEnvironment {
    uint32_t callee, offset, producer;
} XrRbcEnvironment;
typedef struct XrRbcFunctionScopes {
    const uint32_t *parents;
    uint32_t count;
} XrRbcFunctionScopes;

typedef struct {
    const uint32_t *code;
    size_t code_count;
    const uint64_t *constants;
    size_t constant_count;
    uint32_t register_count;
    uint32_t parameter_count;
    // NULL/0 is wholly unlocated. Otherwise count equals code_count and each ID
    // is zero or belongs to the execution's location owner.
    const uint32_t *source_ids;
    size_t source_id_count;
    // Cells belong to this activation. Handles are indices in its execution;
    // they may travel only to active callees, never outlive their owner.
    uint32_t cell_count;
    // NULL/0 declares exactly scalar-bit registers/cells. Managed functions
    // supply complete immutable tables; windows are typed at each real call.
    const XrRbcRegisterKind *register_kinds;
    size_t register_kind_count;
    const XrRbcRegisterKind *cell_kinds;
    size_t cell_kind_count;
    XrRbcRegisterKind result_kind;
    // Spills are activation-owned indexed storage. The managed prefix owns
    // references; the remaining slots contain scalar bits or capabilities.
    uint32_t spill_count, reference_spill_count;
    /* Scalar parameters beyond the register window. A caller writes them
     * with SPILL_ARG and the host passes an entry's in its argument array; on
     * entry they occupy the first scalar spill slots, starting at
     * reference_spill_count. Nonzero only for plain functions with exactly
     * XR_RBC_REGISTER_PARAMETER_MAX register parameters. */
    uint32_t spill_parameter_count;
    const XrRbcStateAccess *state_accesses;
    size_t state_access_count;
    /* NULL retains the String-only reference prefix. Otherwise every prefix
     * slot has an immutable exact String or closed Array kind. */
    const XrRbcRegisterKind *reference_spill_kinds;
    size_t reference_spill_kind_count;
    const XrRbcArrayAccess *array_accesses;
    size_t array_access_count;
    const XrRbcArrayLocation *array_operands;
    size_t array_operand_count;
    // Each ordered, nonoverlapping home belongs to this activation. Small
    // values use scalar lanes; larger values use compact byte storage.
    const XrRbcAggregateValue *aggregate_values;
    size_t aggregate_value_count, aggregate_size;
    const XrRbcAggregateAccess *aggregate_accesses;
    size_t aggregate_access_count;
    const XrRbcArrayLocation *aggregate_operands;
    size_t aggregate_operand_count;
    // Aggregate formals name ordered independent homes. A nonzero result type is
    // its owned type ordinal plus one. Scalar arguments retain the usual ABI.
    const uint32_t *aggregate_parameters;
    size_t aggregate_parameter_count;
    uint32_t aggregate_result_type;
    const uint32_t *aggregate_arguments;
    size_t aggregate_argument_count;
    /* Signature ordinals plus one, zero for every non-function register.
     * These rows authenticate transports independently of untagged bits. */
    const uint32_t *register_callables;
    size_t register_callable_count;
    uint32_t callable;
    /* Captures precede invocation parameters. A captured State remains the
     * trailing physical parameter. Environment homes are immutable after their
     * sole construction and retire with the owning activation's spill bank. */
    const struct XrRbcCallableValue *captures;
    uint32_t capture_count;
    bool state_capture, scoped_class_ref;
    /* The sealed code owner authenticates compiler-generated cleanup bodies. */
    bool cleanup_only;
    const XrRbcEnvironment *environments;
    uint32_t environment_count, environment_size;
    /* Unit workers complete without defining a result register in their waiter. */
    bool unit_result;
    /* A panic handler can be active while it runs: every failure point
     * continues at its landing, and a failed return resumes its caller. */
    bool recovered;
    bool bool_result;
    /* A generator body runs only as an Iterator's producer, on a stack of
     * its own, and parks that stack at each yield. Nothing calls it. */
    XrtValueKind generator_element;
    const char *task_name;
    uint32_t task_name_length;
    /* The Xray name a stack overflow report gives this function's frames. */
    const char *name;
    uint32_t name_length;
} XrRbcFunction;

/* How PRINT formats one operand. A u8 register holds its zero-extended
 * value, which prints as the same decimal as I64. */
typedef enum XrRbcPrintKind {
    XR_RBC_PRINT_I64, XR_RBC_PRINT_F64, XR_RBC_PRINT_RUNE, XR_RBC_PRINT_BOOL,
    XR_RBC_PRINT_STRING, XR_RBC_PRINT_KIND_COUNT
} XrRbcPrintKind;

/* A PRINT shape descriptor: the operand's register and its kind. */
static inline uint32_t xr_rbc_print_register(uint64_t descriptor) { return (uint8_t)descriptor; }
static inline uint64_t xr_rbc_print_kind(uint64_t descriptor) { return descriptor >> 8; }
static inline uint64_t xr_rbc_print_descriptor(XrRbcPrintKind kind, uint32_t slot) {
    return (uint64_t)kind << 8 | (uint8_t)slot;
}

// The native set is closed. Dispatch calls each typed function directly;
// no native function pointer or pointer into a movable frame is stored.
typedef enum XrRbcNativeKind {
    XR_RBC_NATIVE_CLOCK_REALTIME,
    XR_RBC_NATIVE_CLOCK_CPU,
    XR_RBC_NATIVE_CLOCK_MONOTONIC,
    XR_RBC_NATIVE_UTC_OFFSET_AT,
    XR_RBC_NATIVE_MATH_LERP,
#define XR_MATH_RBC_NATIVE(tag, name, arity) XR_RBC_NATIVE_MATH_##tag,
    XR_MATH_HOST_OPERATIONS(XR_MATH_RBC_NATIVE)
#undef XR_MATH_RBC_NATIVE
    XR_RBC_NATIVE_MATH_RANDOM,
    XR_RBC_NATIVE_MATH_RANDOM_INT,
    XR_RBC_NATIVE_OS_CPU_COUNT,
    XR_RBC_NATIVE_RUNTIME_FINALIZER_COUNT,
    XR_RBC_NATIVE_RUNTIME_LIVE_BYTES,
    XR_RBC_NATIVE_RUNTIME_LIVE_OBJECTS,
    XR_RBC_NATIVE_RUNTIME_SHARED_BYTES,
    XR_RBC_NATIVE_SYS_THREAD_YIELD,
    XR_RBC_NATIVE_OS_TOTAL_MEMORY,
    XR_RBC_NATIVE_OS_UPTIME,
    XR_RBC_NATIVE_OS_FREE_MEMORY,
    XR_RBC_NATIVE_OS_PPID,
    XR_RBC_NATIVE_OS_GETPID,
    XR_RBC_NATIVE_COUNT
} XrRbcNativeKind;

typedef struct {
    const char *bytes;
    size_t length;
} XrRbcLiteral;

#include "xray_native_pod.h"

typedef enum XrRbcCallableValueKind {
    XR_RBC_CALLABLE_SCALAR, XR_RBC_CALLABLE_REFERENCE,
    XR_RBC_CALLABLE_AGGREGATE, XR_RBC_CALLABLE_FUNCTION, XR_RBC_CALLABLE_BINDING, XR_RBC_CALLABLE_CELL,
    XR_RBC_CALLABLE_HOME, XR_RBC_CALLABLE_CLASS_REF, XR_RBC_CALLABLE_I64_REF
} XrRbcCallableValueKind;
/* Hidden CELL captures and typed HOME signatures name exact ValueImage rows.
 * HOME is used for inline-element Arrays with ordinary typed call homes.
 * CLASS_REF names the class payload of a borrowed activation binding. */
typedef struct XrRbcCallableValue { XrRbcCallableValueKind kind; uint32_t type; } XrRbcCallableValue;
typedef struct XrRbcCallableParameter {
    XrRbcCallableValue value;
    uint32_t mode;
    bool escaping;
} XrRbcCallableParameter;
typedef struct XrRbcCallableType {
    const XrRbcCallableParameter *parameters;
    uint32_t parameter_count;
    XrRbcCallableValue result;
    uint32_t flags;
    uint32_t error_type; /* Exact value-image row for a throwing callable. */
} XrRbcCallableType;
typedef struct XrRbcFunctionCallableParameter {
    uint32_t parameter;
    XrRbcCallableParameter contract;
} XrRbcFunctionCallableParameter;
typedef struct XrRbcFunctionCallableParameters {
    const XrRbcFunctionCallableParameter *rows;
    uint32_t count;
} XrRbcFunctionCallableParameters;

static inline XrPodType xr_rbc_fixed_type(uint32_t count, uint32_t element) {
    XrPodLayout scalar;
    uint32_t width = element < XR_POD_SCALAR_COUNT &&
        xr_pod_scalar_layout((XrPodScalar)element, &scalar) ? scalar.size : 0;
    return (XrPodType){XR_POD_FIXED_INT, count, element,
        {count * width, width ? width : 1, count}};
}

typedef struct XrRbcCodeLease {
    void *owner;
    bool (*retain)(void *);
    void (*release)(void *);
} XrRbcCodeLease;

struct XrRbcValueCode;
struct XrRbcCallableEntry;
struct XrtMapLiteral;
typedef struct {
    const XrRbcFunction *functions;
    size_t function_count;
    const XrRbcNativeKind *natives;
    size_t native_count;
    // Immutable bytes share the same borrowed lifetime as code/descriptors.
    const XrRbcLiteral *literals;
    size_t literal_count;
    // Raw physical descriptions share the code lifetime. Preparation receives
    // independent billed plans and storage; code never owns a runtime Layout.
    const XrtModuleLayoutSpec *state_spec;
    uint32_t state_entry;
    // Physical aggregate shapes have module-local ordinals. Programs own this
    // projection; externally supplied modules borrow it with their code.
    const XrPodType *aggregate_types;
    size_t aggregate_type_count;
    const XrRbcCallableType *callable_types;
    size_t callable_type_count;
    // An authentic code owner extends code bytes and immutable descriptors,
    // including raw state_spec. An empty lease preserves borrowed code-buffer lifetimes.
    XrRbcCodeLease code_lease;
    const uint32_t *callable_results;
    size_t callable_result_count;
    // A scope cap projects into this owned directory, outside scalar registers.
    // Parent zero names the activation; other ordinals are one-based here.
    const XrRbcFunctionScopes *function_scopes;
    size_t function_scope_count;
    const XrRbcFunctionCallableParameters *function_callable_parameters;
    size_t function_callable_parameter_count;
    /* Explicit immutable typed descriptions share the raw caller's code
     * lifetime, optionally extended by its lease. Admission accepts only proven
     * Frame/borrow transport; these pointers never authorize an owner slot. */
    const struct XrRbcValueCode *const *borrowed_value_codes;
    size_t borrowed_value_code_count;
    const struct XrtValueImage *borrowed_value_image;
    const struct XrRbcCallableEntry *borrowed_callable_entries;
    const uint32_t *borrowed_type_callables;
    /* Immutable provenance shares the authentic code owner's lifetime. */
    const struct XrtMapLiteral *map_literals;
    size_t map_literal_count;
    /* The program reaches no go(main) and no function bound to the main
     * thread, so once its root first waits another worker may continue it.
     * False keeps the root on the entry thread. */
    bool root_roams;
    /* Some function is recovered; each dispatch then lands failures. */
    bool recovers;
} XrRbcModule;

typedef enum {
    XR_RBC_OK,
    XR_RBC_INVALID,
    XR_RBC_OUT_OF_MEMORY,
    XR_RBC_TYPED_PANIC,
    XR_RBC_NULL_UNWRAP,
    XR_RBC_OUTPUT_FAILURE,
    XR_RBC_HOST_CLOCK_FAILURE,
    XR_RBC_VALUE_FAILURE,
    XR_RBC_MESSAGE_PANIC,
    XR_RBC_TRY_ASSERT,
    XR_RBC_UNCAUGHT_ERROR,
    XR_RBC_TEMP_FAILURE,
    XR_RBC_DEADLOCK,
    /* A generator body parked at a yield. Its own Iterator resumes it; this
     * is never the outcome of an execution. */
    XR_RBC_GENERATOR_YIELD,
    XR_RBC_TEST_TIMEOUT,
    XR_RBC_CLEANUP_DOUBLE_FAILURE
} XrRbcStatus;

// Failure leaves the output untouched. Register 255 is reserved; every
// register operand must fit a frame with at most 255 slots (0 through 254).
XR_FUNC bool xr_rbc_encode(uint32_t *out, XrRbcOperands operands);
// Offsets are relative to the instruction following JMP. Both endpoints must
// identify instructions in the function, including unreachable instructions.
XR_FUNC bool xr_rbc_jump(uint32_t *out, size_t from, size_t to, size_t code_count);

typedef struct XrRbcExecution XrRbcExecution;
typedef struct XrRbcOutcome XrRbcOutcome;

// Prepare copies arguments, owns the initial stack and pending outcome, and
// retains locations before any guest effects. Every function's source map is
// validated first, together with every instruction in every function, including
// unreachable code. Invalid register, constant, branch, comparison, and call
// operands reject preparation before any execution is published. Nonzero IDs
// belong to locations. Code/descriptors/maps stay
// immutable until execution_free. A supplied code lease is retained during
// preparation and released by execution_free; otherwise they are borrowed.
// Mutating any of these descriptors violates this
// trusted in-process API. Runtime argument values, arithmetic failures and
// stack allocation failures remain execution-time concerns. Output is empty on entry;
// failure never publishes one.
// CALL A,Bx returns into A; the callee starts at A+1, the caller's top argument
// window. CALLN selects a fixed native kind with Bx. Clocks read id at A+1
// and return I64 bits into A.
// UTC offset reads timestamp/id at A+1/A+2 and also returns I64 bits into A.
// PACKAGE_CALL_I64 reads and replaces scalar A. Bx is an index in the exact
// code owner's typed package table. Raw modules have no package call authority.
// Callee locals may overwrite slots beyond the call window. LT/LE/EQ compare
// A,B as signed 64-bit values, LTU/LEU compare the same bits as unsigned, and
// each executes the following JMP only when the comparison is true.
// FLEK writes A with the F64 comparison B <= constants[C]. Its eight-bit C
// field is a constant index, including 255, rather than a register operand.
// A function a panic handler can be active in keeps the execution's recovery
// count: RECOVERY_BASE records it on entry and RECOVERY_SET makes it that
// entry count plus Bx. RECOVERY_MARK names the FAIL_STATUS a failure of the
// next operation continues at, through the target of its JMP; it falls
// through past that JMP. FAIL_STATUS writes A with the pending status, and
// FAIL_RETURN leaves the frame with the failure still pending. UNWIND_BEGIN
// sets the failure aside and skips its JMP, or takes it when the failure is
// fatal; UNWIND_END restores the failure. PANIC_DISCARD drops a caught panic.
// PRINT reserves A as zero and writes one line of scalar registers. Bx selects
// its shape in the constant pool: the operand count N (at least one), then N
// descriptors, each a register in the low byte and its XrRbcPrintKind in the
// next. Its location is the instruction's source map entry. A line with a
// String operand is instead a typed value access over the String's home.
// Registers hold 64-bit lanes, so a narrow integer result is computed at full
// width and then normalized: ZEXT keeps the low C bits of B and clears the
// rest, SEXT sign-extends them. C is the lane width, exactly 8, 16 or 32.
// SPILL_ARG A,Bx copies A into outgoing argument Bx, just above the caller's
// spill bank. A run of them, in order from zero, immediately precedes the CALL
// whose callee has that many spill parameters; only MOV, LOADK, LOADI and
// RELOAD may interleave. CALL then moves them to the callee's scalar spill slots.
XR_FUNC XrRbcStatus xr_rbc_module_prepare(const XrRbcModule *module, uint32_t entry,
    const uint64_t *arguments, size_t argument_count, XrtLocationOwner *locations,
    XrRbcExecution **output);
/* Internal receiving entry for a real Owned Fn outcome. Its Env supplies the
 * exact RBC code owner, raw snapshot and original locations. Arguments are
 * ordinary scalar bits; preparation holds the Env independently of the lender.
 * Failure preserves the empty output and invokes no guest code. */
XR_FUNC XrRbcStatus xr_rbc_owned_function_prepare(const XrtFunction *, const uint64_t *,
    size_t argument_count, XrRbcExecution **empty);
// A valid single-use run transfers its already allocated non-NULL outcome,
// including ordinary VM failure. NULL/consumed misuse invokes no guest.
XR_FUNC XrRbcOutcome *xr_rbc_execution_run(XrRbcExecution *execution);
/* Borrow the host's control only until this single-use owned execution returns. */
XR_FUNC XrRbcOutcome *xr_rbc_execution_run_controlled(XrRbcExecution *, const XrtHostExecutionControl *);
/* After the root returns successfully, run the caller's host loop on the
 * entry thread while the same execution still owns its tasks and state.
 * The descriptor is copied before guest execution. The host and callback
 * contexts are borrowed until return. Invalid input does not consume the
 * execution. The host callback returns normally, and a parked guest failure
 * is delivered through the ordinary owned outcome after uninstall. A caller
 * enabling receives_temp accepts the same rollback ownership as below. */
XR_FUNC XrRbcOutcome *xr_rbc_execution_run_hosted(XrRbcExecution *, const XrtHostLoop *,
    XrtSynchronousRoot run_host, void *context, bool receives_temp);
/* A receiving caller accepts responsibility for a temporary-path owner and
 * must take it before discarding a failure outcome. */
XR_FUNC XrRbcOutcome *xr_rbc_execution_run_receiving_temp(XrRbcExecution *);
XR_FUNC void xr_rbc_execution_enable_try_trace(XrRbcExecution *);
/* Success consumes *execution. A failed native close preserves the retired
 * execution for another free attempt and cannot restart the guest. */
XR_FUNC XrOsIoStatus xr_rbc_execution_free(XrRbcExecution **execution);
XR_FUNC XrRbcStatus xr_rbc_outcome_status(const XrRbcOutcome *outcome);
XR_FUNC const XrtExecutionFailure *xr_rbc_outcome_cleanup_failure(const XrRbcOutcome *, const XrtLocationOwner **);
// Query handles must be live. False preserves every output; true copies bits
// or scalar facts and borrows locations only through the outcome's lifetime.
// Failure outcomes keep their owner independently of the executable. Retain
// that owner explicitly before outcome_free to keep it longer.
XR_FUNC bool xr_rbc_outcome_bits(const XrRbcOutcome *outcome, uint64_t *output);
// The outcome owns both the exact shape and compact bytes after all execution
// and program owners retire. The borrowed byte span ends with the outcome.
XR_FUNC bool xr_rbc_outcome_aggregate(const XrRbcOutcome *outcome,
    XrPodType *type, const uint8_t **bytes);
XR_FUNC bool xr_rbc_outcome_aggregate_type(const XrRbcOutcome *,
    uint32_t ordinal, XrPodType *type);
/* Natural owner-free Tuple bytes and their one-based canonical image type
 * remain valid after execution and program release, until outcome_free. */
XR_FUNC bool xr_rbc_outcome_inline(const XrRbcOutcome *, const XrtValueImage **,
    uint32_t *type, const uint8_t **bytes);
XR_FUNC bool xr_rbc_outcome_string(const XrRbcOutcome *outcome, const XrtManagedHeader **borrowed);
XR_FUNC bool xr_rbc_outcome_take_string(XrRbcOutcome *outcome, XrtManagedHeader **output);
XR_FUNC bool xr_rbc_outcome_array(const XrRbcOutcome *, const XrtManagedHeader **borrowed);
XR_FUNC bool xr_rbc_outcome_take_array(XrRbcOutcome *, XrtManagedHeader **empty);
XR_FUNC bool xr_rbc_outcome_map(const XrRbcOutcome *, const XrtManagedHeader **borrowed);
XR_FUNC bool xr_rbc_outcome_take_map(XrRbcOutcome *, XrtManagedHeader **empty);
XR_FUNC bool xr_rbc_outcome_function(const XrRbcOutcome *, const XrtFunction **borrowed);
XR_FUNC bool xr_rbc_outcome_take_function(XrRbcOutcome *, XrtFunction *empty);
XR_FUNC bool xr_rbc_outcome_value_failure(const XrRbcOutcome *outcome,
    XrXirValueStatus *status, uint32_t *source_id, const XrtLocationOwner **borrowed_locations);
XR_FUNC uint32_t xr_rbc_outcome_directory_close_source(const XrRbcOutcome *outcome);
XR_FUNC bool xr_rbc_outcome_output_failure(const XrRbcOutcome *outcome,
    XrtOutputFailure *facts, const XrtLocationOwner **borrowed_locations);
XR_FUNC bool xr_rbc_outcome_arithmetic_panic(const XrRbcOutcome *outcome,
    XrtArithmeticPanic *facts, const XrtLocationOwner **borrowed_locations);
XR_FUNC bool xr_rbc_outcome_message_panic(const XrRbcOutcome *, uint32_t *code,
    const char **bytes, size_t *length, uint32_t *source, const XrtLocationOwner **);
XR_FUNC bool xr_rbc_outcome_null_unwrap(const XrRbcOutcome *outcome,
    uint32_t *source_id, const XrtLocationOwner **borrowed_locations);
XR_FUNC bool xr_rbc_outcome_host_clock_failure(const XrRbcOutcome *outcome,
    XrtHostClockFailure *facts, const XrtLocationOwner **borrowed_locations);
XR_FUNC bool xr_rbc_outcome_take_temp(XrRbcOutcome *, XrtTempFailure *empty);
/* Borrow the original source through the live outcome, even after take. */
XR_FUNC const XrtSourceLocation *xr_rbc_outcome_temp_location(const XrRbcOutcome *);
/* An unclaimed temporary-path owner leaves the entire outcome intact. */
XR_FUNC bool xr_rbc_outcome_free(XrRbcOutcome **outcome);
/* The failure owns its error payload and source through outcome destruction. */
XR_FUNC const XrtTryAssertFailure *xr_rbc_outcome_try_assert(const XrRbcOutcome *);
XR_FUNC const XrtErrorSnapshot *xr_rbc_outcome_uncaught_error(const XrRbcOutcome *);
XR_FUNC const XrtDeadlockReport *xr_rbc_outcome_deadlock(const XrRbcOutcome *);
XR_FUNC const XrtSourceLocation *xr_rbc_outcome_test_timeout_location(const XrRbcOutcome *);
XR_FUNC size_t xr_rbc_outcome_try_trace_count(const XrRbcOutcome *);
XR_FUNC const XrtSourceLocation *xr_rbc_outcome_try_trace_at(const XrRbcOutcome *,size_t);
XR_FUNC const char *xr_rbc_dispatch_name(void);

#endif  // XRBC_H
