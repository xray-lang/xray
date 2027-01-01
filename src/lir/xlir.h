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
#include "../shared/xnative_registry.h"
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
    XR_LIR_MAP_STRING_I64,
    XR_LIR_MAP_STRING_I64_CELL,
    XR_LIR_MAP_STRING_I64_REF,
    XR_LIR_I64_REF,
    XR_LIR_SENDER_I64, XR_LIR_RECEIVER_I64,
    XR_LIR_TASK_GROUP,
    XR_LIR_SENDER_STRING, XR_LIR_RECEIVER_STRING,
    XR_LIR_ATOMIC_I64, XR_LIR_ATOMIC_BOOL, XR_LIR_ATOMIC_F64,
    XR_LIR_ERASED_ERROR,
    XR_LIR_JSON_CONTAINER, /* Physical JSON arm, never an SSA value type. */
    XR_LIR_RUNE,
    XR_LIR_KEEPER, /* Of released members of the module State. */
    XR_LIR_TYPE_COUNT
};

static inline bool xr_lir_atomic_handle(XrLirType type) {
    return type == XR_LIR_ATOMIC_I64 || type == XR_LIR_ATOMIC_BOOL || type == XR_LIR_ATOMIC_F64;
}
static inline XrLirType xr_lir_atomic_payload(XrLirType type) {
    if (type == XR_LIR_ATOMIC_F64) return XR_LIR_F64;
    return type == XR_LIR_ATOMIC_BOOL ? XR_LIR_I1 : type == XR_LIR_ATOMIC_I64 ? XR_LIR_I64 : XR_LIR_TYPE_INVALID;
}

static inline bool xr_lir_failure_snapshot(XrLirType type) {
    return type == XR_LIR_ERASED_ERROR;
}

/* Workers borrow published constants from their receiving execution. The
 * trailing State capability is injected by dispatch, outside the user span. */
static inline uint32_t xr_lir_worker_arguments(uint32_t count, const XrLirType *types) {
    return count - (count && types && types[count - 1] == XR_LIR_STATE);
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
/* The upper half of the bits of a GO or SCOPED_GO names the literal that holds
 * the name of the task. Without one the task has the name of its worker. */
enum { XR_LIR_GO_NAME_SHIFT = 32 };
/* A TASK_AWAIT or TASK_WAIT_RESULT marked LANDED, in a recovered function,
 * lands its failure on one more edge after its ordinary ones, whose target
 * receives the status first. A SCOPE_JOIN never lands: a request that arrives
 * while a group is joined is delivered at the next wait after it. A plain one
 * takes the group that a SCOPE_WAIT has drained. One marked ABANDON cancels the
 * members that still run before it waits. One marked CANCELLED does the same for the cancellation set aside before it,
 * which goes on over the first edge. The second edge, of a group whose members
 * throw, is taken when the group itself had cancelled the member its body
 * waited for: that cancellation ends here and the group's error leaves. The
 * upper half of the bits of a TASK_AWAIT or a SCOPE_JOIN names the literal that
 * describes the error of its second edge, unless the ordinal of a variant is
 * all of it. */
enum { XR_LIR_AWAIT_LANDED = 1, XR_LIR_AWAIT_ABANDON = 2, XR_LIR_AWAIT_CANCELLED = 4 };
enum { XR_LIR_SCOPE_ERROR_LIMIT = 256 }; /* The enums in the union that a group passes on. */
/* VALUE_DROP bits, for the handle of a task: only the wait that has just ended
 * ever named the handle, so the delivered value goes with it and its receiver
 * owns it alone. */
enum { XR_LIR_RELEASE_DELIVERED = 1 };
/* NULLABLE_UNWRAP bits. PRESENT: the producer proves the value present, so the
 * unwrap is no failure point; the backends still check it. LENT, for
 * NULLABLE_SOME too: the payload is a function without an owner in this
 * function, so the result has none either and ends with the call. */
enum { XR_LIR_UNWRAP_PRESENT = 1, XR_LIR_NULLABLE_LENT = 2 };
/* The bits of a retain whose result shares no container with its operand. Every
 * Array, Map and Set in the value gets storage of its own there and then. */
enum { XR_LIR_RETAIN_SEPARATE = 1 };

typedef enum XrLirOp {
    XR_LIR_OP_INVALID,
#define XR_LIR_OP(name, text, arity) XR_LIR_##name,
#include "xlir_ops.def"
#undef XR_LIR_OP
    XR_LIR_OP_COUNT
} XrLirOp;
/* Reads, empties or replaces one field where it is, in an object or in a
 * record that a reference names. */
static inline bool xr_lir_field_access(XrLirOp op) {
    return op == XR_LIR_CLASS_FIELD || op == XR_LIR_CLASS_TAKE || op == XR_LIR_CLASS_WRITE;
}
/* The two operations whose result is the owner a Cell held. */
static inline bool xr_lir_cell_load(XrLirOp op) {
    return op == XR_LIR_CELL_READ || op == XR_LIR_CELL_TAKE;
}
static inline bool xr_lir_test_deadline_guard(XrLirOp op) {
    return op == XR_LIR_TEST_DEADLINE;
}

/* A merge forwards at most this many receivers. */
#define XR_LIR_STREAM_SOURCES 64u
static inline bool xr_lir_channel_stream(XrLirOp op) {
    return op == XR_LIR_CHANNEL_PRODUCE || op == XR_LIR_CHANNEL_MERGE;
}
static inline bool xr_lir_buffer_pointer_op(XrLirOp op) {
    return op >= XR_LIR_BUFFER_PTR_READONLY && op <= XR_LIR_BUFFER_PTR_COPY;
}

static inline bool xr_lir_atomic_op(XrLirOp op) {
    return op >= XR_LIR_ATOMIC_NEW && op <= XR_LIR_ATOMIC_COMPARE_EXCHANGE;
}
/* A batch, as opposed to the question how many lanes one may have. */
static inline bool xr_lir_parallel_batch(XrLirOp op) {
    return op == XR_LIR_PARALLEL_RANGE || op == XR_LIR_PARALLEL_FILL;
}
/* The operand with the callback of a batch. Words come before it, and the
 * Array that a fill extends behind it. */
static inline uint32_t xr_lir_batch_callback(XrLirOp op) {
    return op == XR_LIR_PARALLEL_FILL ? 5 : 6;
}
static inline bool xr_lir_generator_op(XrLirOp op) {
    return (op >= XR_LIR_GENERATOR_NEW && op <= XR_LIR_ITERATOR_CLOSE) || op == XR_LIR_STRING_RUNES;
}
/* What the task made of an Array of tasks waits for. */
typedef enum XrLirTaskGather { XR_LIR_GATHER_FIRST, XR_LIR_GATHER_ALL } XrLirTaskGather;
/* What a yield hands over and what a take receives. */
typedef enum XrLirIteratorLane { XR_LIR_ITERATOR_VALUE, XR_LIR_ITERATOR_ERROR } XrLirIteratorLane;
typedef enum XrLirIteratorPull {
    XR_LIR_PULL_HAS_NEXT,
    XR_LIR_PULL_NEXT,
    XR_LIR_PULL_NTH,
    /* The body of an Iterator of this type can wait, so the pull can park. */
    XR_LIR_PULL_WAITS = 4
} XrLirIteratorPull;
typedef enum XrLirRuneProperty {
    XR_LIR_RUNE_LETTER,
    XR_LIR_RUNE_NUMBER,
    XR_LIR_RUNE_ALPHANUMERIC,
    XR_LIR_RUNE_WHITESPACE
} XrLirRuneProperty;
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
    /* A scalar host function of the native registry; native_entry holds its number. */
    XR_LIR_EXTERN_NATIVE,
    XR_LIR_EXTERN_ASSERT_CONDITION,
    XR_LIR_EXTERN_OVERFLOW_CHECK,
    /* A linked library function, named by its C symbol. */
    XR_LIR_EXTERN_LIBRARY_F64_TERNARY,
    XR_LIR_EXTERN_PACKAGE_C_I64
} XrLirExternKind;

XR_FUNC bool xr_lir_external_signature(XrLirExternKind kind, uint32_t native_entry, const char *name,
    size_t length, const XrLirType *parameters, uint32_t count, XrLirType result);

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
    /* The one-based formal that a returned Slice borrows from, or zero for any
     * other result. A formal that is a view lends its own storage. Any other
     * formal lends the value that it stands for, and the result then has a
     * keeper of the part that the callee chose. */
    uint32_t result_lender;
    XrLirFunctionKind kind;
    XrLirExternKind extern_kind;
    uint32_t native_entry;
    const struct XrLirFunctionCallableParameter *callable_parameters;
    uint32_t callable_parameter_count;
    XrLirType error;
    uint32_t initializer_module; /* One-based module ordinal for a typed initializer. */
    /* Sorted formals whose caller transfers one owned reference to this body. */
    const uint32_t *consumed_parameters;
    uint32_t consumed_parameter_count;
    /* Span of the source worker name within the owned symbol. */
    uint32_t task_name_offset, task_name_length;
    uint32_t task_error_literal; /* Nonzero for a worker with an owned error payload. */
    /* Declared to run only on the main thread. A root that carries this keeps
     * its thread and is the main domain; any other may move once it waits.
     * A package C function may instead need its caller's pinned thread, or
     * may block its thread. */
    bool main_only, package_pinned, package_blocks;
    /* The type of the Iterator that drives a generator body, or zero. The body
     * runs only through it: GENERATOR_NEW binds its arguments and each
     * pull resumes it until its next GENERATOR_YIELD or its return. */
    XrLirType generator;
    /* Business errors follow the declaration. Cancellation is delivered only
     * where a task may suspend. */
    bool may_error, may_suspend, suspend_conditional;
    bool test_error_boundary, test_deadline_guarded;
} XrLirFunctionView;
/* The Xray name of a function: its symbol without the identity prefix that
 * lowering adds and without the suffix of a consuming specialization. A name the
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
    size_t suffix = sizeof(consume) - 1;
    if (size - at > suffix && !memcmp(text + size - suffix, consume, suffix)) size -= suffix;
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

/* The operand types PRINT formats itself. Every other printable value is
 * first converted to its display String. */
static inline bool xr_lir_print_operand(XrLirType type) {
    return type == XR_LIR_I64 || type == XR_LIR_U8 || type == XR_LIR_F64 || type == XR_LIR_RUNE ||
        type == XR_LIR_I1 || type == XR_LIR_STRING;
}

/* Bits of a call through a function value. The checked program proves of a
 * marked call that nothing it runs waits, whatever the value names. */
enum { XR_LIR_CALL_SYNC = 1 };
static inline bool xr_lir_indirect_call(XrLirOp op) {
    return op == XR_LIR_CALL_INDIRECT || op == XR_LIR_INVOKE_INDIRECT;
}
static inline bool xr_lir_indirect_wait(const XrLirInstructionView *v) {
    return xr_lir_indirect_call(v->op) && !(v->bits & XR_LIR_CALL_SYNC);
}

static inline bool xr_lir_typed_invoke(XrLirOp op) {
    return op == XR_LIR_INVOKE || op == XR_LIR_INVOKE_INDIRECT || op == XR_LIR_STRING_DECODE;
}
/* A retain that also gives the value containers of its own. */
static inline bool xr_lir_retain_separates(const XrLirInstructionView *v) {
    return (v->op == XR_LIR_ARRAY_RETAIN || v->op == XR_LIR_MAP_RETAIN ||
        v->op == XR_LIR_VALUE_RETAIN) && v->bits == XR_LIR_RETAIN_SEPARATE;
}

/* Checked calls produce the first receiver parameter on either selected edge.
 * An ordinary forwarded argument starts after that value. An await's second
 * edge receives the awaited worker's business error. */
static inline bool xr_lir_await_landed(const XrLirInstructionView *term) {
    return (term->op == XR_LIR_TASK_AWAIT || term->op == XR_LIR_TASK_WAIT_RESULT) &&
        (term->bits & XR_LIR_AWAIT_LANDED);
}
/* A throwing worker already uses both edges. In a recovered function
 * its second edge dispatches on the pending status before reading E. */
static inline bool xr_lir_await_error(const XrLirInstructionView *term) {
    return (term->op == XR_LIR_TASK_AWAIT || term->op == XR_LIR_SCOPE_JOIN) &&
        term->edge_count == 2 && !((uint32_t)term->bits & ~(uint32_t)(XR_LIR_AWAIT_ABANDON | XR_LIR_AWAIT_CANCELLED));
}
static inline uint32_t xr_lir_spawn_facts(const XrLirInstructionView *spawn) {
    return (uint32_t)spawn->bits;
}
static inline uint32_t xr_lir_spawn_name(const XrLirInstructionView *spawn) {
    return (uint32_t)(spawn->bits >> XR_LIR_GO_NAME_SHIFT);
}
/* The literal that describes the error which the second edge of a TASK_AWAIT or
 * a SCOPE_JOIN receives. Zero when the ordinal of a variant is all of it. */
static inline uint32_t xr_lir_received_error_literal(const XrLirInstructionView *wait) {
    return (uint32_t)(wait->bits >> 32);
}
/* A terminator whose last edge is its failure landing: a landed await, or a
 * try assertion with an edge of its own. The landing's first parameter
 * receives the status. */
static inline bool xr_lir_failure_landed(const XrLirInstructionView *term) {
    return xr_lir_await_landed(term) || (term->op == XR_LIR_PANIC_ERROR && term->edge_count == 1);
}
static inline uint32_t xr_lir_edge_parameter_offset(const XrLirInstructionView *term,
    uint32_t edge) {
    return (term->op == XR_LIR_TASK_AWAIT && (edge || term->type != XR_LIR_UNIT)) ||
        (xr_lir_failure_landed(term) && edge + 1 == term->edge_count) ||
        (term->op == XR_LIR_SCOPE_JOIN && edge) ||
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
/* Scope error queries over a finished module handle. */
XR_FUNC XrLirType xr_lir_function_scope_thrown(const XrLirModule *, XrLirFunction,
    uint32_t group, XrLirType passed);
XR_FUNC uint32_t xr_lir_function_scope_member_error(const XrLirModule *, XrLirFunction,
    const XrLirInstructionView *spawn);
/* Declared business error of a TaskResult type or a value carrying one. */
XR_FUNC XrLirType xr_lir_task_result_error(const XrLirModule *, XrLirType);
XR_FUNC XrLirType xr_lir_value_task_error(const XrLirModule *, XrLirValue);
/* Builtin names are context-free; constructed shapes use the module type query. */
XR_FUNC const char *xr_lir_type_name(XrLirType type);
XR_FUNC const char *xr_lir_op_name(XrLirOp op);

#endif  // XLIR_H
