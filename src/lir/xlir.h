/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir.h - Owned scalar SSA and immutable backend queries
 *
 * KEY CONCEPT:
 *   Construction handles identify their live module and function. Published
 *   views borrow immutable storage and never prescribe an executor's frames.
 */
#ifndef XLIR_H
#define XLIR_H

#include "../base/xdefs.h"
#include "../shared/xr_math_host_ops.h"
#include <stdbool.h>
#include <string.h>

typedef struct XrLirModule XrLirModule;
typedef enum XrLirStatus {
    XR_LIR_OK,
    XR_LIR_OUT_OF_MEMORY,
    XR_LIR_INVALID_ARGUMENT,
    XR_LIR_INVALID_STATE,
    XR_LIR_UNSUPPORTED,
    XR_LIR_VERIFY_ERROR,
    XR_LIR_OUTPUT_ERROR
} XrLirStatus;
typedef uint32_t XrLirType;
enum XrLirBuiltinType {
    XR_LIR_TYPE_INVALID,
    XR_LIR_UNIT,
    XR_LIR_I1,
    XR_LIR_I8,
    XR_LIR_I16,
    XR_LIR_I32,
    XR_LIR_I64,
    XR_LIR_U8,
    XR_LIR_U16,
    XR_LIR_U32,
    XR_LIR_U64,
    XR_LIR_F32,
    XR_LIR_F64,
    XR_LIR_PTR,
    XR_LIR_I64_CELL,
    XR_LIR_STRING,
    XR_LIR_STRING_CELL,
    XR_LIR_STATE,
    XR_LIR_STATE_REF,
    XR_LIR_ARRAY,
    XR_LIR_ARRAY_CELL,
    XR_LIR_ARRAY_REF,
    /* Retired numeric identities stay invalid at every construction boundary. */
    XR_LIR_VIEW_FRAME,
    XR_LIR_VIEW_CELL,
    XR_LIR_SLICE_I64,
    XR_LIR_STRING_REF,
    XR_LIR_FUNCTION_SCOPE,
    XR_LIR_MAP_STRING_I64,
    XR_LIR_MAP_STRING_I64_CELL,
    XR_LIR_MAP_STRING_I64_REF,
    XR_LIR_SET_I64,
    XR_LIR_SET_I64_CELL,
    XR_LIR_SET_I64_REF,
    XR_LIR_I64_REF,
    XR_LIR_MAP_STRING_STRING,
    /* Execution-scoped handle to Task<i64, Never>. */
    XR_LIR_TASK_I64,
    XR_LIR_SENDER_I64, XR_LIR_RECEIVER_I64,
    XR_LIR_TASK_UNIT, XR_LIR_TASK_GROUP,
    XR_LIR_SENDER_STRING, XR_LIR_RECEIVER_STRING,
    XR_LIR_ATOMIC_I64, XR_LIR_ATOMIC_BOOL,
    XR_LIR_TASK_STRING, XR_LIR_ATOMIC_F64,
    XR_LIR_PANIC_INFO, XR_LIR_ERASED_ERROR, XR_LIR_TASK_ARRAY_I64,
    /* Owned handle to a lazy Iterator<i64, Never> whose producer is a generator. */
    XR_LIR_ITERATOR_I64,
    XR_LIR_JSON_CONTAINER, /* Physical JSON arm, never an SSA value type. */
    XR_LIR_MAP_JSON_CELL, /* An activation-local binding for the canonical JSON Object. */
    XR_LIR_RUNE,
    XR_LIR_MAP_STRING_BOOL,
    XR_LIR_MAP_STRING_F64,
    XR_LIR_ITERATOR_RUNE,
    XR_LIR_SENDER_ARRAY_U8, XR_LIR_RECEIVER_ARRAY_U8,
    XR_LIR_TASK_CAPTURE, /* Private Task over the nominal OS capture result. */
    XR_LIR_TASK_BOOL,
    XR_LIR_TYPE_COUNT
};

static inline bool xr_lir_atomic_handle(XrLirType type) {
    return type == XR_LIR_ATOMIC_I64 || type == XR_LIR_ATOMIC_BOOL || type == XR_LIR_ATOMIC_F64;
}
static inline XrLirType xr_lir_atomic_payload(XrLirType type) {
    if (type == XR_LIR_ATOMIC_F64) return XR_LIR_F64;
    return type == XR_LIR_ATOMIC_BOOL ? XR_LIR_I1 : type == XR_LIR_ATOMIC_I64 ? XR_LIR_I64 : XR_LIR_TYPE_INVALID;
}

/* A generator binds at most this many scalar arguments in its Iterator. */
#define XR_LIR_GENERATOR_ARGUMENTS 8u
static inline XrLirType xr_lir_iterator_element(XrLirType type) {
    switch (type) {
    case XR_LIR_ITERATOR_I64: return XR_LIR_I64;
    case XR_LIR_ITERATOR_RUNE: return XR_LIR_RUNE;
    default: return XR_LIR_TYPE_INVALID;
    }
}
static inline bool xr_lir_iterator_handle(XrLirType type) {
    return xr_lir_iterator_element(type) != XR_LIR_TYPE_INVALID;
}

static inline bool xr_lir_failure_snapshot(XrLirType type) {
    return type == XR_LIR_PANIC_INFO || type == XR_LIR_ERASED_ERROR;
}

/* A task handle's type is its result lane. A worker's business error is not
 * part of the handle type: only a direct go produces a handle whose worker
 * may throw, and a handle never leaves the function that spawned it, so the
 * error is always read from the spawning instruction. */
static inline bool xr_lir_task_handle(XrLirType type) {
    return type == XR_LIR_TASK_BOOL || type == XR_LIR_TASK_I64 || type == XR_LIR_TASK_UNIT || type == XR_LIR_TASK_STRING ||
        type == XR_LIR_TASK_ARRAY_I64 || type == XR_LIR_TASK_CAPTURE;
}
static inline XrLirType xr_lir_task_payload(XrLirType task) {
    switch (task) {
    case XR_LIR_TASK_BOOL: return XR_LIR_I1;
    case XR_LIR_TASK_I64: return XR_LIR_I64;
    case XR_LIR_TASK_UNIT: return XR_LIR_UNIT;
    case XR_LIR_TASK_STRING: return XR_LIR_STRING;
    case XR_LIR_TASK_ARRAY_I64: return XR_LIR_ARRAY;
    default: return XR_LIR_TYPE_INVALID;
    }
}

/* Workers borrow published constants from their receiving execution. The
 * trailing State capability is injected by dispatch, outside the user span. */
static inline uint32_t xr_lir_worker_arguments(uint32_t count, const XrLirType *types) {
    return count - (count && types && types[count - 1] == XR_LIR_STATE);
}

/* XR_LIR_ARRAY denotes the admitted Array<u8> payload. The operation also
 * verifies the Array operand or result field's exact element. */
static inline XrLirType xr_lir_channel_element(XrLirType type, bool sending) {
    const XrLirType integer_endpoint = sending ? XR_LIR_SENDER_I64 : XR_LIR_RECEIVER_I64;
    const XrLirType string_endpoint = sending ? XR_LIR_SENDER_STRING : XR_LIR_RECEIVER_STRING;
    const XrLirType byte_array_endpoint = sending ? XR_LIR_SENDER_ARRAY_U8 : XR_LIR_RECEIVER_ARRAY_U8;
    if (type == integer_endpoint) return XR_LIR_I64;
    if (type == string_endpoint) return XR_LIR_STRING;
    if (type == byte_array_endpoint) return XR_LIR_ARRAY;
    return XR_LIR_TYPE_INVALID;
}

static inline bool xr_lir_channel_endpoint(XrLirType type) {
    return xr_lir_channel_element(type, true) || xr_lir_channel_element(type, false);
}

static inline bool xr_lir_channel_byte_array_endpoint(XrLirType type) {
    return xr_lir_channel_element(type, true) == XR_LIR_ARRAY || xr_lir_channel_element(type, false) == XR_LIR_ARRAY;
}

/* An owned payload with no identity and no finalizer: Strings, String-keyed
 * integer Maps and Arrays whose elements are fixed scalars or Strings. One live
 * owner of such a value can share a physical home along a MOVE chain, and a
 * private Cell round trip can hand the same owner back instead of copying it.
 * Every producer and consumer of those facts asks this one predicate. */
static inline bool xr_lir_identity_free_owner(XrLirType type, XrLirType element) {
    if (type == XR_LIR_STRING || type == XR_LIR_MAP_STRING_I64) return true;
    return type == XR_LIR_ARRAY && (element == XR_LIR_I64 || element == XR_LIR_U8 ||
        element == XR_LIR_U64 || element == XR_LIR_F64 || element == XR_LIR_STRING);
}
/* Formal types that may receive a transferred reference. The verifier also
 * requires an Array formal's element to satisfy xr_lir_identity_free_owner. */
static inline bool xr_lir_consumable_type(XrLirType type) {
    return type == XR_LIR_STRING || type == XR_LIR_ARRAY || type == XR_LIR_MAP_STRING_I64;
}
/* The Cell form of an identity-free owner whose round trip can be forwarded. */
static inline bool xr_lir_identity_free_cell(XrLirType cell, XrLirType element) {
    return cell == XR_LIR_MAP_STRING_I64_CELL ||
        (cell == XR_LIR_ARRAY_CELL && xr_lir_identity_free_owner(XR_LIR_ARRAY, element));
}

/* String and Array instruction results own references. Ordinary call parameters borrow
 * through that call; a language binding explicitly retains its parameter.
 * Selected edges transfer each managed argument into an owned block parameter.
 * One reference cannot fill two parameters without an explicit retain.
 * Loop backedges transfer established String and Array owners through their
 * actual incoming states. Call-window borrows retire before a backedge.
 * RET transfers an owned result. Managed Cells own one independent reference
 * and their storage remains in the defining activation. ARRAY_REF synchronously
 * borrows one mutable Array binding, either a live Cell or module reference.
 * STRING_REF borrows the actual String binding under the same synchronous
 * lifetime. Neither reference has a return, edge, storage or external-argument
 * representation. */
/* GO publishes independent Checked suspension, affinity and lifetime facts
 * in bits. XR_LIR_GO_BACKGROUND marks an unscoped spawn that the program's
 * end cancels instead of waiting for. XR_LIR_GO_PINNED runs the task on a
 * thread of its own for its whole life; it excludes XR_LIR_GO_MAIN.
 * XR_LIR_GO_THREAD makes the result a Thread handle: the spawn is pinned,
 * never suspends, never runs in the background and inherits ContextKey bindings.
 * Only THREAD_JOIN and THREAD_DONE read such a handle. */
enum {
    XR_LIR_GO_SYNC = 0,
    XR_LIR_GO_MAY_SUSPEND = 1,
    XR_LIR_GO_MAIN = 2,
    XR_LIR_GO_BACKGROUND = 4,
    XR_LIR_GO_PINNED = 8,
    XR_LIR_GO_THREAD = 16
};
enum { XR_LIR_SCOPE_CHECKED = 1, XR_LIR_SCOPE_CAPTURE_SLOTS = 2 };
/* TASK_AWAIT_RAISE on a borrowed task parameter leaves the handle with its owner. */
enum { XR_LIR_AWAIT_BORROWED = 1 };
/* A TASK_AWAIT or TASK_WAIT_RESULT marked LANDED, in a recovered function,
 * lands its failure on one more edge after its ordinary ones, whose target
 * receives the status first. It never consumes its operand. */
enum { XR_LIR_AWAIT_CONSUME = 1, XR_LIR_AWAIT_LANDED = 2 };
/* NULLABLE_UNWRAP bits: the producer proves the value present, so the
 * unwrap is no failure point; the backends still check it. */
enum { XR_LIR_UNWRAP_PRESENT = 1 };
enum { XR_LIR_TASK_OWNER_MAX = UINT8_MAX + 1u };

typedef enum XrLirOp {
    XR_LIR_OP_INVALID,
#define XR_LIR_OP(name, text, arity) XR_LIR_##name,
#include "xlir_ops.def"
#undef XR_LIR_OP
    XR_LIR_OP_COUNT
} XrLirOp;
static inline bool xr_lir_guarded_call(XrLirOp op) {
    return op == XR_LIR_GUARDED_UNIT_CALL || op == XR_LIR_GUARDED_I64_CALL;
}

/* These operations perform the registered release themselves on failure.
 * Only their successful continuation still carries the logical claim. */
static inline bool xr_lir_guard_released_on_failure(XrLirOp op) {
    return xr_lir_guarded_call(op) || op == XR_LIR_GUARDED_CLASS_SLOT_READ || op == XR_LIR_GUARDED_CLASS_SLOT_WRITE;
}

enum { XR_LIR_TEST_DEADLINE_GUARD = 1 };
static inline bool xr_lir_test_deadline_guard(XrLirOp op, uint64_t bits) {
    return bits == XR_LIR_TEST_DEADLINE_GUARD &&
        (op == XR_LIR_TASK_BEGIN_CANCEL_UNWIND || op == XR_LIR_TASK_RAISE_CANCEL);
}

/* A merge forwards at most this many receivers. */
#define XR_LIR_STREAM_SOURCES 64u
static inline bool xr_lir_channel_stream(XrLirOp op) {
    return op == XR_LIR_CHANNEL_PRODUCE || op == XR_LIR_CHANNEL_MERGE;
}
/* A Class RMW stores the field above the low word and its order below
 * this dispatch bit. An ordinary Atomic operation keeps its existing bits. */
#define XR_LIR_CLASS_RMW_SUBTRACT (UINT32_C(1) << 31)
static inline bool xr_lir_class_rmw_subtract(uint64_t bits) {
    return ((uint32_t)bits & XR_LIR_CLASS_RMW_SUBTRACT) != 0;
}
static inline uint32_t xr_lir_class_rmw_order(uint64_t bits) {
    return (uint32_t)bits & ~XR_LIR_CLASS_RMW_SUBTRACT;
}
static inline bool xr_lir_buffer_pointer_op(XrLirOp op) {
    return op >= XR_LIR_BUFFER_PTR_READONLY && op <= XR_LIR_BUFFER_PTR_MOVE;
}

static inline bool xr_lir_atomic_op(XrLirOp op) {
    return op >= XR_LIR_ATOMIC_NEW && op <= XR_LIR_ATOMIC_COMPARE_EXCHANGE;
}
static inline bool xr_lir_parallel_op(XrLirOp op) {
    return op >= XR_LIR_PARALLEL_RANGE && op <= XR_LIR_PARALLEL_PLAN_MAP_INTO;
}
static inline bool xr_lir_parallel_map_into(XrLirOp op) {
    return op == XR_LIR_PARALLEL_MAP_INTO || op == XR_LIR_PARALLEL_PLAN_MAP_INTO;
}
static inline bool xr_lir_parallel_reduce_type(XrLirType type) {
    return type == XR_LIR_I64 || type == XR_LIR_U8 || type == XR_LIR_U64 || type == XR_LIR_F64;
}
static inline bool xr_lir_generator_op(XrLirOp op) {
    return (op >= XR_LIR_GENERATOR_NEW && op <= XR_LIR_ITERATOR_CLOSE) ||
        op == XR_LIR_ITERATOR_NTH || op == XR_LIR_STRING_RUNES;
}
typedef enum XrLirPredicate {
    XR_LIR_PREDICATE_NONE,
    XR_LIR_EQ,
    XR_LIR_NE,
    XR_LIR_LT,
    XR_LIR_LE,
    XR_LIR_GT,
    XR_LIR_GE
} XrLirPredicate;
typedef enum XrLirFunctionKind {
    XR_LIR_FUNCTION_DEFINITION,
    XR_LIR_FUNCTION_EXTERNAL
} XrLirFunctionKind;
typedef enum XrLirExternKind {
    XR_LIR_EXTERN_NONE,
    XR_LIR_EXTERN_CLOCK_REALTIME,
    XR_LIR_EXTERN_CLOCK_CPU,
    XR_LIR_EXTERN_CLOCK_MONOTONIC,
    XR_LIR_EXTERN_UTC_OFFSET_AT,
    XR_LIR_EXTERN_ASSERT_CONDITION,
    XR_LIR_EXTERN_STDLIB_MATH_LERP,
#define XR_MATH_LIR_EXTERN(tag, name, arity) XR_LIR_EXTERN_MATH_##tag,
    XR_MATH_HOST_OPERATIONS(XR_MATH_LIR_EXTERN)
#undef XR_MATH_LIR_EXTERN
    XR_LIR_EXTERN_MATH_RANDOM,
    XR_LIR_EXTERN_MATH_RANDOM_INT,
    XR_LIR_EXTERN_PACKAGE_C_I64,
    XR_LIR_EXTERN_OS_CPU_COUNT,
    XR_LIR_EXTERN_RUNTIME_FINALIZER_COUNT,
    XR_LIR_EXTERN_RUNTIME_LIVE_BYTES,
    XR_LIR_EXTERN_RUNTIME_LIVE_OBJECTS,
    XR_LIR_EXTERN_RUNTIME_SHARED_BYTES,
    XR_LIR_EXTERN_SYS_THREAD_YIELD,
    XR_LIR_EXTERN_OS_TOTAL_MEMORY,
    XR_LIR_EXTERN_OS_UPTIME,
    XR_LIR_EXTERN_OS_FREE_MEMORY,
    XR_LIR_EXTERN_OS_PPID,
    XR_LIR_EXTERN_OS_GETPID
} XrLirExternKind;

typedef struct XrLirMathExternal {
    const char *name;
    uint32_t parameter_count;
    XrLirType parameter_type;
    XrLirType result_type;
} XrLirMathExternal;

typedef struct XrLirHostExternal {
    const char *name;
    XrLirType result;
    uint32_t parameter_count;
} XrLirHostExternal;

XR_FUNC XrLirHostExternal xr_lir_host_external(XrLirExternKind kind);
XR_FUNC bool xr_lir_host_external_signature(XrLirHostExternal, const char *, size_t,
    const XrLirType *, uint32_t, XrLirType);
XR_FUNC XrLirMathExternal xr_lir_math_external(XrLirExternKind kind);
XR_FUNC bool xr_lir_math_external_signature(XrLirMathExternal, const char *, size_t,
    const XrLirType *, uint32_t, XrLirType);

/* The linked scalar leaf has a single admitted symbol and signature. */
XR_FUNC bool xr_lir_math_lerp_external_signature(const char *, size_t,
    const XrLirType *, uint32_t, XrLirType);

/* Handles are valid only while their module is alive. Zero IDs are invalid. */
typedef struct XrLirFunction {
    const XrLirModule *module;
    uint32_t id;
} XrLirFunction;
typedef struct XrLirLiteral {
    const XrLirModule *module;
    uint32_t id;
} XrLirLiteral;
typedef struct XrLirBlock {
    const XrLirModule *module;
    uint32_t function, id;
} XrLirBlock;
typedef struct XrLirValue {
    const XrLirModule *module;
    uint32_t function, id;
} XrLirValue;

typedef struct XrLirSource {
    const char *path;
    size_t path_length;
    uint32_t line, column, end_line, end_column;
} XrLirSource;
typedef struct XrLirDiagnostic {
    XrLirStatus status;
    uint32_t function, block, instruction, edge;
    XrLirSource source;
    char message[192];
} XrLirDiagnostic;

typedef struct XrLirIntrinsic {
    uint32_t id;
    const XrLirType *parameters;
    uint32_t parameter_count;
    XrLirType result;
    bool scalar_sync;
    uint32_t operation;
} XrLirIntrinsic;
typedef struct XrLirFunctionView {
    const char *name;
    size_t name_length;
    const XrLirType *parameter_types;
    const uint32_t *parameters;
    uint32_t parameter_count, block_count, value_count, entry;
    XrLirType result;
    XrLirFunctionKind kind;
    XrLirExternKind extern_kind;
    const struct XrLirFunctionCallableParameter *callable_parameters;
    uint32_t callable_parameter_count;
    uint32_t scope_count;
    XrLirType error;
    uint32_t initializer_module; /* One-based module ordinal for a typed initializer. */
    uint32_t cleanup_owner;
    /* Sorted formals whose caller transfers one owned reference to this body. */
    const uint32_t *consumed_parameters;
    uint32_t consumed_parameter_count;
    /* Span of the source worker name within the owned symbol. */
    uint32_t task_name_offset, task_name_length;
    /* A package C function bound to the root thread, to its caller's
     * pinned thread, or that may block its thread. */
    bool package_main_only, package_pinned, package_blocks;
    /* The element type of a generator body, or zero. A generator body runs
     * only through its Iterator: GENERATOR_NEW binds its arguments and each
     * pull resumes it until its next GENERATOR_YIELD or its return. */
    XrLirType generator;
    /* The declared summary, and the verified fact of a finished module: the
     * function can leave through a panic, a business error or a physical
     * failure. */
    bool cannot_fail, may_fail;
    /* The function runs only outside every recovery boundary. */
    bool fast;
    /* A panic handler of this module can be active while the function runs:
     * every failure point takes a failure edge. */
    bool recovered;
    /* A recovered function entered only outside every recovery boundary:
     * where none of its own handlers is active it may call code that runs
     * outside every boundary. */
    bool rooted;
} XrLirFunctionView;
/* The Xray name of a function: its symbol without the identity prefix that
 * lowering adds and without the suffix of a consuming or fast twin. A name the
 * compiler made starts with '$'; the slice then leaves the '$' out and
 * internal is set, for the caller to mark it as such. */
static inline void xr_lir_function_display_name(const XrLirFunctionView *f, const char **name, size_t *length,
    bool *internal) {
    const char *text = f->name;
    size_t size = text ? f->name_length : 0, at = 0;
    if (size > 1 && text[0] == 'f') {
        at = 1;
        while (at < size && text[at] >= '0' && text[at] <= '9') ++at;
        at = at > 1 && at < size && text[at] == '_' ? at + 1 : 0;
    }
    static const char consume[] = "$consume";
    static const char fast[] = "$fast";
    size_t suffix = sizeof(consume) - 1;
    if (size - at > suffix && !memcmp(text + size - suffix, consume, suffix)) size -= suffix;
    suffix = sizeof(fast) - 1;
    if (size - at > suffix && !memcmp(text + size - suffix, fast, suffix)) size -= suffix;
    *internal = at < size && text[at] == '$';
    if (*internal) ++at;
    *name = text ? text + at : NULL;
    *length = size - at;
}
static inline bool xr_lir_function_consumes(const XrLirFunctionView *f, uint32_t parameter) {
    for (uint32_t i = 0; i < f->consumed_parameter_count; ++i)
        if (f->consumed_parameters[i] == parameter) return true;
    return false;
}
typedef struct XrLirBlockView {
    const uint32_t *parameters;
    uint32_t parameter_count, instruction_count;
} XrLirBlockView;
typedef struct XrLirEdgeView {
    uint32_t target;
    const uint32_t *arguments;
    uint32_t argument_count;
} XrLirEdgeView;
typedef struct XrLirInstructionView {
    XrLirOp op;
    XrLirType type;
    XrLirPredicate predicate;
    uint32_t result, callee, intrinsic;
    uint64_t bits;
    const uint32_t *operands;
    uint32_t operand_count, edge_count;
    XrLirEdgeView edges[2];
    XrLirSource source;
} XrLirInstructionView;

/* This verified helper is a complete nonallocating lexical cleanup. */
XR_FUNC bool xr_lir_class_guard_cleanup(const XrLirModule *, uint32_t function, bool allow_counted, XrLirInstructionView *);

static inline bool xr_lir_task_timeout(XrLirOp op) {
    return op == XR_LIR_TASK_TIMEOUT_UNIT || op == XR_LIR_TASK_TIMEOUT_I64 || op == XR_LIR_TASK_TIMEOUT_ERROR;
}

static inline bool xr_lir_checked_channel(XrLirOp op) {
    return op == XR_LIR_CHECKED_CHANNEL_NEW || op == XR_LIR_CHECKED_CHANNEL_FIELD;
}
/* MANAGED_FAILURE interpretations, derived from its checked predecessor. */
enum {
    XR_LIR_MANAGED_STATUS = 0, XR_LIR_MANAGED_SHIFT = 1, XR_LIR_MANAGED_DIRECT = 2,
    XR_LIR_MANAGED_NULL_UNWRAP = 3, XR_LIR_MANAGED_PIPE_OPEN = 4, XR_LIR_MANAGED_PIPE_CALL = 5,
    XR_LIR_MANAGED_STRING_RECV = 6, XR_LIR_MANAGED_PIPE_ROOT = 7, XR_LIR_MANAGED_PIPE_READ = 8
};

static inline bool xr_lir_checked_sync_call(XrLirOp op) {
    return op == XR_LIR_CHECKED_PIPE_CALL || op == XR_LIR_CHECKED_EXEC_SPAWN;
}

static inline bool xr_lir_pending_cleanup_failure(XrLirOp op) {
    return xr_lir_checked_sync_call(op) || op == XR_LIR_CHECKED_EXEC_PIPE_OPEN ||
        op == XR_LIR_CHECKED_PIPE_READ || op == XR_LIR_CHECKED_CAPTURE_NEW || op == XR_LIR_CHECKED_CAPTURE_BYTE ||
        op == XR_LIR_CHECKED_PROCESS_WAIT || op == XR_LIR_CHECKED_CAPTURE_PUSH ||
        op == XR_LIR_CHECKED_CAPTURE_EMPTY;
}

static inline uint32_t xr_lir_managed_failure_mode(XrLirOp op) {
    if (op == XR_LIR_CHECKED_PIPE_OPEN) return XR_LIR_MANAGED_PIPE_OPEN;
    if (op == XR_LIR_CHECKED_EXEC_PIPE_OPEN || op == XR_LIR_CHECKED_CAPTURE_NEW ||
        op == XR_LIR_CHECKED_CAPTURE_BYTE || op == XR_LIR_CHECKED_PROCESS_WAIT ||
        op == XR_LIR_CHECKED_CAPTURE_PUSH || op == XR_LIR_CHECKED_CAPTURE_EMPTY) return XR_LIR_MANAGED_PIPE_ROOT;
    if (xr_lir_checked_sync_call(op)) return XR_LIR_MANAGED_PIPE_CALL;
    if (op == XR_LIR_CHECKED_PIPE_READ) return XR_LIR_MANAGED_PIPE_READ;
    if (op == XR_LIR_CHECKED_STRING_RECV) return XR_LIR_MANAGED_STRING_RECV;
    if (op == XR_LIR_CHECKED_DIRECT_CALL) return XR_LIR_MANAGED_DIRECT;
    if (op == XR_LIR_CHECKED_NULLABLE_I64_UNWRAP) return XR_LIR_MANAGED_NULL_UNWRAP;
    return op == XR_LIR_CHECKED_CLASS_ARRAY_SHIFT_I64 ? XR_LIR_MANAGED_SHIFT : XR_LIR_MANAGED_STATUS;
}

static inline bool xr_lir_checked_managed(XrLirOp op) {
    return xr_lir_checked_channel(op) || op == XR_LIR_CHECKED_TASK_AGGREGATE || op == XR_LIR_CHECKED_PIPE_OPEN ||
        xr_lir_pending_cleanup_failure(op) || op == XR_LIR_CHECKED_CLASS_ARRAY_PUSH || op == XR_LIR_CHECKED_CLASS_ARRAY_SHIFT_I64 ||
        op == XR_LIR_CHECKED_DIRECT_CALL || op == XR_LIR_CHECKED_NULLABLE_I64_UNWRAP ||
        op == XR_LIR_CHECKED_STRING_RECV || op == XR_LIR_SCOPE_AWAIT_RESULT;
}
static inline bool xr_lir_channel_wait_guard(XrLirOp op) {
    return op == XR_LIR_CHANNEL_SEND_GUARD || op == XR_LIR_CHANNEL_RECV_DISCARD_GUARD;
}

/* The operand types PRINT formats itself. Every other printable value is
 * first converted to its display String. */
static inline bool xr_lir_print_operand(XrLirType type) {
    return type == XR_LIR_I64 || type == XR_LIR_U8 || type == XR_LIR_F64 || type == XR_LIR_RUNE ||
        type == XR_LIR_I1 || type == XR_LIR_STRING;
}

static inline bool xr_lir_typed_invoke(XrLirOp op) {
    return op == XR_LIR_INVOKE || op == XR_LIR_INVOKE_INDIRECT;
}

/* Checked calls produce the first receiver parameter on either selected edge.
 * An ordinary forwarded argument starts after that value. An await's second
 * edge receives the awaited worker's business error. */
static inline bool xr_lir_await_landed(const XrLirInstructionView *term) {
    return (term->op == XR_LIR_TASK_AWAIT || term->op == XR_LIR_TASK_WAIT_RESULT || term->op == XR_LIR_SCOPE_JOIN) &&
        term->bits == XR_LIR_AWAIT_LANDED;
}
/* A throwing worker already uses both edges. In a recovered function
 * its second edge dispatches on the pending status before reading E. */
static inline bool xr_lir_await_error(const XrLirInstructionView *term) {
    return (term->op == XR_LIR_TASK_AWAIT || term->op == XR_LIR_SCOPE_JOIN) &&
        term->edge_count == 2 && !term->bits;
}
/* A terminator whose last edge is its failure landing: a landed await, a
 * try assertion that panics where a panic handler or cleanup code is active,
 * or the failure exit of a timed task scope in such a function, which has
 * drained its group or never opened it. The landing's first parameter
 * receives the status. */
static inline bool xr_lir_failure_landed(const XrLirInstructionView *term) {
    return xr_lir_await_landed(term) || ((term->op == XR_LIR_PANIC_ERROR || term->op == XR_LIR_SCOPE_RAISE_DRAINED ||
        term->op == XR_LIR_SCOPE_RAISE_OPEN) && term->edge_count == 1);
}
static inline uint32_t xr_lir_edge_parameter_offset(const XrLirInstructionView *term,
    uint32_t edge) {
    return (term->op == XR_LIR_TASK_AWAIT && (edge || term->type != XR_LIR_UNIT)) ||
        (xr_lir_failure_landed(term) && edge + 1 == term->edge_count) ||
        (term->op == XR_LIR_SCOPE_JOIN && edge) || term->op == XR_LIR_HOST_DIRECTORY_NEXT_CHECKED ||
        (xr_lir_checked_managed(term->op) && (edge || term->type != XR_LIR_UNIT)) || term->op == XR_LIR_CHECKED_EMPTY_ARRAY ||
        (xr_lir_typed_invoke(term->op) && (edge || term->type != XR_LIR_UNIT)) ||
        (term->op == XR_LIR_FAIL_BR && edge);
}

/* Queries require a finished module. Out-of-range queries preserve no view.
 * Local IDs in views are one-based within the indicated function. All borrowed
 * arrays, names and paths remain valid until module destruction. */
/* A non-NULL module must be live. Successful finish verifies SSA and owned
 * value flow before publication. NULL, unfinished and failed modules are unreadable. */
XR_FUNC bool xr_lir_module_is_readable(const XrLirModule *module);
XR_FUNC uint32_t xr_lir_function_count(const XrLirModule *module);
XR_FUNC uint32_t xr_lir_literal_count(const XrLirModule *module);
XR_FUNC XrLirStatus xr_lir_literal_at(const XrLirModule *, uint32_t ordinal, XrLirLiteral *);
XR_FUNC XrLirStatus xr_lir_literal_view(const XrLirModule *, XrLirLiteral, const uint8_t **, size_t *);
/* Intrinsic signatures include unused entries. Query parameter slices borrow
 * the finished module; a receiving builder must copy them before it dies. */
XR_FUNC uint32_t xr_lir_intrinsic_count(const XrLirModule *module);
XR_FUNC XrLirStatus xr_lir_intrinsic_at(const XrLirModule *, uint32_t ordinal, XrLirIntrinsic *);
XR_FUNC XrLirStatus xr_lir_intrinsic_view(const XrLirModule *, uint32_t id, XrLirIntrinsic *);
XR_FUNC XrLirStatus xr_lir_function_at(const XrLirModule *, uint32_t ordinal, XrLirFunction *);
XR_FUNC XrLirStatus xr_lir_function_view(const XrLirModule *, XrLirFunction, XrLirFunctionView *);
/* Starts a go(main) or calls a function bound to the main thread. A program
 * that reaches such an instruction keeps its root on the entry thread: a root
 * continuation counts as the main task wherever it runs. */
XR_FUNC bool xr_lir_instruction_needs_main(const XrLirModule *, const XrLirInstructionView *);
XR_FUNC XrLirStatus xr_lir_startup_entry(const XrLirModule *, XrLirFunction *, uint32_t *module_count);
XR_FUNC XrLirStatus xr_lir_block_at(const XrLirModule *, XrLirFunction, uint32_t ordinal,
                                    XrLirBlock *);
XR_FUNC XrLirStatus xr_lir_block_view(const XrLirModule *, XrLirBlock, XrLirBlockView *);
/* Reads the exact finished CFG's common construction fact. Failure preserves
 * output; an unfinished or missing analysis never means a nonrepeating block. */
XR_FUNC XrLirStatus xr_lir_block_may_repeat(const XrLirModule *, XrLirBlock, bool *output);
XR_FUNC XrLirStatus xr_lir_instruction_view(const XrLirModule *, XrLirBlock, uint32_t ordinal,
                                            XrLirInstructionView *);
XR_FUNC XrLirStatus xr_lir_value_type(const XrLirModule *, XrLirValue, XrLirType *);
/* Builtin names are context-free; constructed shapes use the module type query. */
XR_FUNC const char *xr_lir_type_name(XrLirType type);
XR_FUNC const char *xr_lir_op_name(XrLirOp op);

#endif  // XLIR_H
