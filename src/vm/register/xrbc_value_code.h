/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_code.h - Cold typed operations over common stable SSA homes
 *
 * KEY CONCEPT:
 *   Code owns raw descriptions only. Managed operands name the common SSA
 *   homes, while scalar and POD locations retain their ordinary bytecode ABI.
 */
#ifndef XRBC_VALUE_CODE_H
#define XRBC_VALUE_CODE_H
#include "base/xchecks.h"
#include "xrbc_value_homes.h"
#include "xray_native_pod.h"
#include "lir/xlir_map.h"
#include "xray_native_value_image.h"
#include "runtime/native/xnative_value_image.h"

/* Check a typed word after its module and home directories are available. */
XR_FUNC bool xr_rbc_value_instruction_valid(const XrRbcModule *, const XrRbcFunction *, size_t pc);

typedef enum XrRbcValueLocationKind {
    XR_RBC_VALUE_NOWHERE, XR_RBC_VALUE_REGISTER, XR_RBC_VALUE_SPILL, XR_RBC_VALUE_AGGREGATE
} XrRbcValueLocationKind;
typedef struct XrRbcValueLocation {
    XrRbcValueLocationKind kind;
    uint32_t index;
} XrRbcValueLocation;

typedef enum XrRbcValueOperation {
    XR_RBC_VALUE_STRING_LITERAL, XR_RBC_VALUE_STRING_I64, XR_RBC_VALUE_STRING_F64,
    XR_RBC_VALUE_STRING_CONCAT, XR_RBC_VALUE_COPY, XR_RBC_VALUE_MOVE, XR_RBC_VALUE_DROP,
    /* PRINT writes one line from its argument span of count operand SSA
     * ids, then count XrRbcPrintKind values; String operands are borrowed. */
    XR_RBC_VALUE_PRINT, XR_RBC_VALUE_STRING_LENGTH,
    XR_RBC_VALUE_STRING_EQUAL, XR_RBC_VALUE_STRING_NOT_EQUAL, XR_RBC_VALUE_ARRAY_EQUAL,
    XR_RBC_VALUE_STATE_READ, XR_RBC_VALUE_STATE_WRITE,
    XR_RBC_VALUE_STATE_CONSTRUCT, XR_RBC_VALUE_STATE_INITIALIZE, XR_RBC_VALUE_STATE_GROUP_INITIALIZE,
    XR_RBC_VALUE_CALL, XR_RBC_VALUE_RETURN, XR_RBC_VALUE_EDGE,
    XR_RBC_VALUE_ARRAY, XR_RBC_VALUE_BINDING_NEW, XR_RBC_VALUE_BINDING_READ,
    XR_RBC_VALUE_BINDING_WRITE, XR_RBC_VALUE_BINDING_DROP, XR_RBC_VALUE_MAP, XR_RBC_VALUE_DISPLAY,
    XR_RBC_VALUE_RECORD_NEW, XR_RBC_VALUE_RECORD_FIELD, XR_RBC_VALUE_CLASS_NEW, XR_RBC_VALUE_CLASS_FIELD,
    XR_RBC_VALUE_NULLABLE_NONE,
    XR_RBC_VALUE_NULLABLE_SOME, XR_RBC_VALUE_NULLABLE_IS_SOME, XR_RBC_VALUE_NULLABLE_UNWRAP,
    XR_RBC_VALUE_FUNCTION_NEW, XR_RBC_VALUE_FUNCTION_CALL, XR_RBC_VALUE_FUNCTION_ALIAS,
    XR_RBC_VALUE_FUNCTION_SCOPE_EXIT, XR_RBC_VALUE_SLICE, XR_RBC_VALUE_STRING_APPEND_OWNED,
    XR_RBC_VALUE_CELL, XR_RBC_VALUE_MAP_LITERAL, XR_RBC_VALUE_STRING_APPEND_BINDING,
    XR_RBC_VALUE_SET,
    XR_RBC_VALUE_ASSERT_CONDITION, XR_RBC_VALUE_I64_TRY_PARSE, XR_RBC_VALUE_F64_TRY_PARSE,
    XR_RBC_VALUE_BOOL_TRY_PARSE,
    XR_RBC_VALUE_CLASS_ARRAY_WRITE, XR_RBC_VALUE_CLASS_ARRAY_PUSH, XR_RBC_VALUE_CLASS_ARRAY_SHIFT_I64,
    /* Class-identity union observation: ADOPT retains a handle under another
     * nominal class row; IS tests the live handle's nominal identity. */
    XR_RBC_VALUE_CLASS_ADOPT, XR_RBC_VALUE_CLASS_IS,
    /* Tagged sum over one stored tag and one active owner-free variant payload.
     * SUM_NEW names its variant in index and its fields in the argument span;
     * SUM_TAG reads the tag; SUM_GET names one flattened payload field;
     * SUM_TAKE moves a String field into the result's owner and empties it. */
    XR_RBC_VALUE_SUM_NEW, XR_RBC_VALUE_SUM_TAG, XR_RBC_VALUE_SUM_GET, XR_RBC_VALUE_SUM_TAKE,
    XR_RBC_VALUE_SUM_WIDEN,
    XR_RBC_VALUE_CLASS_SCALAR_WRITE, XR_RBC_VALUE_HOST_PATH_BOOL,
    XR_RBC_VALUE_HOST_FILE_OPEN_WRITE, XR_RBC_VALUE_HOST_FILE_CLOSE, XR_RBC_VALUE_HOST_FILE_WRITE,
    XR_RBC_VALUE_HOST_FILE_STANDARD, XR_RBC_VALUE_HOST_FILE_FLUSH,
    XR_RBC_VALUE_STRING_BYTE_LENGTH,
    XR_RBC_VALUE_HOST_PATH_CLASS, XR_RBC_VALUE_HOST_FILE_READ, XR_RBC_VALUE_HOST_OPTIONAL_STRING_QUERY,
    /* A textual leaf: the callable in index selects creation or path query. */
    XR_RBC_VALUE_HOST_TEXT_RESULT,
    /* Directory uses a checked callable id and a scalar or managed home. */
    XR_RBC_VALUE_HOST_DIRECTORY,
    XR_RBC_VALUE_STRING_SLICE,
    /* STRING_REPLACE borrows source/other/index; first selects all matches. */
    XR_RBC_VALUE_STRING_REPLACE,
    XR_RBC_VALUE_STRING_INDEX_OF,
    /* Last occurrence over two String borrows; both operands stay borrowed. */
    XR_RBC_VALUE_STRING_LAST_INDEX_OF,
    /* Ordered comparison over two String borrows; index is the LIR predicate. */
    XR_RBC_VALUE_STRING_ORDER,
    /* One predicate over two String borrows: index is the runtime test ordinal. */
    XR_RBC_VALUE_STRING_TEST,
    XR_RBC_VALUE_INVOKE, XR_RBC_VALUE_INVOKE_RESULT, XR_RBC_VALUE_INVOKE_ERROR,
    XR_RBC_VALUE_RETURN_ERROR, XR_RBC_VALUE_PANIC_ERROR, XR_RBC_VALUE_UNCAUGHT_ERROR,
    XR_RBC_VALUE_CLASS_STRING_WRITE,
    XR_RBC_VALUE_HOST_DIRECTORY_CLEANUP_CLOSE, XR_RBC_VALUE_HOST_DIRECTORY_CLEANUP_POLL,
    XR_RBC_VALUE_HOST_DIRECTORY_FRAME, XR_RBC_VALUE_HOST_DIRECTORY_NEXT_CHECKED,
    XR_RBC_VALUE_CHECKED_RESULT, XR_RBC_VALUE_CHECKED_ERROR,
    XR_RBC_VALUE_HOST_DIRECTORY_CLOSE_CHECKED, XR_RBC_VALUE_HOST_DIRECTORY_RETURN_GUARD,
    XR_RBC_VALUE_HOST_DIRECTORY_FAIL,
    XR_RBC_VALUE_CHECKED_EMPTY_ARRAY, XR_RBC_VALUE_MANAGED_FAILURE, XR_RBC_VALUE_CHECKED_ARRAY_PUSH,
    /* Held Arrays. HOLD moves source's owner into result's home and loads
     * the view register named by window; index 1 marks a chain that writes.
     * UNHOLD moves source's owner into result's home and ends the view
     * register named by window. HELD_WRITE completes the held SET or PUSH
     * word right before it when that word found the owner shared, the index
     * out of bounds or no spare capacity: it writes through source's home
     * with the ordinary copy-on-write update, then reloads the view. */
    XR_RBC_VALUE_ARRAY_HOLD, XR_RBC_VALUE_ARRAY_UNHOLD, XR_RBC_VALUE_ARRAY_HELD_WRITE,
    XR_RBC_VALUE_ARRAY_HELD_DROP,
    /* A consumed formal's reference moves from the caller's actual home into
     * result's home without a reference-count change. */
    XR_RBC_VALUE_PARAMETER_ADOPT,
    /* Held Strings. HOLD and UNHOLD move source's owner into result's home.
     * HELD_APPEND appends other's bytes to source's held owner, in place when
     * it is unshared with room and otherwise through the ordinary append. */
    XR_RBC_VALUE_STRING_HOLD, XR_RBC_VALUE_STRING_UNHOLD, XR_RBC_VALUE_STRING_HELD_APPEND,
    XR_RBC_VALUE_TASK_OWNER_SPAWN,
    XR_RBC_VALUE_CHANNEL_NEW, XR_RBC_VALUE_CHANNEL_TRY_SEND, XR_RBC_VALUE_CHANNEL_TRY_RECV,
    XR_RBC_VALUE_CHANNEL_CAPACITY, XR_RBC_VALUE_CHANNEL_IS_CLOSED, XR_RBC_VALUE_CHANNEL_CLOSE,
    XR_RBC_VALUE_CHANNEL_SEND, XR_RBC_VALUE_CHANNEL_RECV, XR_RBC_VALUE_CHANNEL_SELECT, XR_RBC_VALUE_CHANNEL_RECV_OR,
    XR_RBC_VALUE_CHANNEL_SEND_TIMEOUT, XR_RBC_VALUE_CHANNEL_RECV_TIMEOUT,
    XR_RBC_VALUE_ATOMIC_NEW, XR_RBC_VALUE_ATOMIC_LOAD, XR_RBC_VALUE_ATOMIC_STORE,
    XR_RBC_VALUE_ATOMIC_FETCH_ADD, XR_RBC_VALUE_ATOMIC_FETCH_SUB, XR_RBC_VALUE_ATOMIC_SWAP,
    XR_RBC_VALUE_ATOMIC_TOGGLE, XR_RBC_VALUE_ATOMIC_COMPARE_EXCHANGE,
    XR_RBC_VALUE_TASK_STRING_RESULT, XR_RBC_VALUE_TASK_POLL,
    XR_RBC_VALUE_TASK_ARRAY_RESULT,
    XR_RBC_VALUE_CHANNEL_SEND_GUARD,
    XR_RBC_VALUE_TASK_LOCAL_LOOKUP, XR_RBC_VALUE_TASK_LOCAL_PUSH, XR_RBC_VALUE_TASK_LOCAL_POP,
    XR_RBC_VALUE_CHANNEL_RECV_DISCARD_GUARD, XR_RBC_VALUE_CHECKED_TASK_AGGREGATE, XR_RBC_VALUE_TASK_TIMEOUT_I64, XR_RBC_VALUE_TASK_TIMEOUT_ERROR,
    /* A completed task's business error: result receives the error, window
     * a nonzero status when there is one. */
    XR_RBC_VALUE_TASK_ERROR,
    /* The exact error a TaskResult Error field holds erased. */
    XR_RBC_VALUE_TASK_ERROR_EXACT,
    XR_RBC_VALUE_ERROR_SNAPSHOT, XR_RBC_VALUE_ERROR_IS, XR_RBC_VALUE_ERROR_NARROW,
    XR_RBC_VALUE_SCOPE_ERROR,
    /* GENERATOR_NEW constructs result's Iterator over the generator body in
     * index, called with the scalar arguments first/count. GENERATOR_YIELD
     * parks the running body after handing out source's element; result,
     * its closing flag, reads zero when the body resumes. The pulls borrow
     * source's Iterator: HAS_NEXT and NEXT write result, CLOSE releases. */
    XR_RBC_VALUE_GENERATOR_NEW, XR_RBC_VALUE_GENERATOR_YIELD,
    XR_RBC_VALUE_ITERATOR_HAS_NEXT, XR_RBC_VALUE_ITERATOR_NEXT, XR_RBC_VALUE_ITERATOR_CLOSE,
    /* Streams make result's Receiver. PRODUCE reads source's capacity and
     * borrows other's Iterator; MERGE borrows the receivers first/count. */
    XR_RBC_VALUE_CHANNEL_PRODUCE, XR_RBC_VALUE_CHANNEL_MERGE,
    /* NTH reads the signed skip count from other. */
    XR_RBC_VALUE_ITERATOR_NTH,
    XR_RBC_VALUE_STRING_RUNE,
    XR_RBC_VALUE_INVOKE_INDIRECT,
    XR_RBC_VALUE_HOST_STRING_QUERY,
    XR_RBC_VALUE_HOST_PROCESS_EXIT,
    XR_RBC_VALUE_STRING_RUNES,
    /* source is the Class, other the distance, and first/count names the count operand. */
    XR_RBC_VALUE_CLASS_ARRAY_REPEAT_BYTES,
    XR_RBC_VALUE_NET_RESOLVE,
    XR_RBC_VALUE_UNICODE_PROPERTY_ID, XR_RBC_VALUE_UNICODE_HAS_PROPERTY,
    XR_RBC_VALUE_CLASS_ARRAY_SET,
    XR_RBC_VALUE_CHECKED_CLASS_ARRAY_PUSH, XR_RBC_VALUE_CLEANUP_CLASS_BOOL_CLEAR,
    XR_RBC_VALUE_CHECKED_CLASS_ARRAY_SHIFT_I64,
    XR_RBC_VALUE_NET_CONNECT, XR_RBC_VALUE_NET_CONN_CODE,
    XR_RBC_VALUE_CLASS_ATOMIC_I64_RMW,
    XR_RBC_VALUE_CHECKED_DIRECT_CALL, XR_RBC_VALUE_CLASS_ARRAY_PUSH_STATUS,
    XR_RBC_VALUE_CHECKED_NULLABLE_I64_UNWRAP,
    XR_RBC_VALUE_NET_CONN_CLOSE,
    XR_RBC_VALUE_NET_LISTEN, XR_RBC_VALUE_NET_LISTENER_PORT, XR_RBC_VALUE_NET_LISTENER_CLOSE,
    XR_RBC_VALUE_HOST_LOAD_AVERAGE,
    XR_RBC_VALUE_HOST_PROCESS_SIGNAL, XR_RBC_VALUE_HOST_ENVIRONMENT_EDIT,
    XR_RBC_VALUE_NET_ACCEPT, XR_RBC_VALUE_NET_ACCEPT_DEADLINE,
    XR_RBC_VALUE_HOST_ENVIRONMENT_SNAPSHOT,
    XR_RBC_VALUE_BUFFER_ALLOC, XR_RBC_VALUE_BUFFER_LENGTH,
    XR_RBC_VALUE_HOST_CHDIR, XR_RBC_VALUE_BUFFER_BORROW_PTR,
    XR_RBC_VALUE_HOST_PIPE_OPEN, XR_RBC_VALUE_HOST_PIPE_CLOSE,
    XR_RBC_VALUE_BUFFER_RESIZE, XR_RBC_VALUE_HOST_CHMOD,
    XR_RBC_VALUE_BUFFER_PTR_READONLY, XR_RBC_VALUE_BUFFER_PTR_OFFSET,
    XR_RBC_VALUE_BUFFER_PTR_LOAD, XR_RBC_VALUE_BUFFER_PTR_STORE,
    XR_RBC_VALUE_BUFFER_PTR_COPY, XR_RBC_VALUE_BUFFER_PTR_MOVE,
    XR_RBC_VALUE_MEM_FENCE, XR_RBC_VALUE_HOST_PIPE_READ, XR_RBC_VALUE_HOST_PIPE_WRITE,
    XR_RBC_VALUE_GUARDED_UNIT_CALL,
    /* Net TLS borrows source storage and other hostname, reads the deadline
     * from window and borrows the one ALPN byte array in the argument span. */
    XR_RBC_VALUE_NET_TLS_HANDSHAKE,
    XR_RBC_VALUE_HOST_ONCE_GATE, XR_RBC_VALUE_HOST_ONCE_ACQUIRE,
    XR_RBC_VALUE_NET_CONN_SET_DEADLINE,
    /* An owned Net read takes source storage, other is the length bound and
     * window is the absolute deadline. The result owns a nullable byte Array. */
    XR_RBC_VALUE_NET_TLS_READ_OWNED, XR_RBC_VALUE_NET_TCP_READ_OWNED, XR_RBC_VALUE_NET_CONN_IS_TLS,
    /* first/count carries start, count, requested workers and a NoSuspend Fn. */
    XR_RBC_VALUE_PARALLEL_RANGE, XR_RBC_VALUE_PARALLEL_MAP,
    /* Reduce adds its initial i64 before the body and binary merge callable. */
    XR_RBC_VALUE_PARALLEL_REDUCE,
    /* MapInto adds a borrowed Array ref; index names its replacement event. */
    XR_RBC_VALUE_PARALLEL_MAP_INTO,
    XR_RBC_VALUE_PARALLEL_PLAN_LIMIT,
    /* first/count carries Plan, start, count, requested workers, and the lane callback. */
    XR_RBC_VALUE_PARALLEL_PLAN_RANGE,
    /* Insert the initial i64 before the lane mapper and binary combine. */
    XR_RBC_VALUE_PARALLEL_PLAN_REDUCE,
    XR_RBC_VALUE_PARALLEL_PLAN_MAP,
    XR_RBC_VALUE_PARALLEL_PLAN_MAP_INTO,
    /* source is the business error whose propagation runs the cleanup code
     * up to REPLACED_ERROR_LEAVE; index is its error metadata literal. */
    XR_RBC_VALUE_REPLACED_ERROR,
    /* Snapshot source only at the failed cleanup's landing, returning
     * the status of the pending failure in result. */
    XR_RBC_VALUE_FAIL_REPLACE,
    /* The activation leaves with its failure still pending; the landing
     * released its owners. */
    XR_RBC_VALUE_FAIL_RETURN,
    XR_RBC_VALUE_NET_LISTENER_CODE, XR_RBC_VALUE_NET_STREAM_READ_OWNED, XR_RBC_VALUE_NET_WRITE,
    XR_RBC_VALUE_CHECKED_PIPE_CALL, XR_RBC_VALUE_NET_CONN_SHUTDOWN, XR_RBC_VALUE_NET_READ_INTO,
    XR_RBC_VALUE_NET_SOCKET_FD, XR_RBC_VALUE_HOST_EXEC_SHELL_SPAWN,
    XR_RBC_VALUE_CHECKED_STRING_RECV, XR_RBC_VALUE_NET_TLS_PROTOCOL,
    XR_RBC_VALUE_HOST_PROCESS_SPAWN, XR_RBC_VALUE_NET_SOCKET_ERRNO, XR_RBC_VALUE_NET_UDP_BIND,
    XR_RBC_VALUE_HOST_PIPE_CLEANUP_CLOSE, XR_RBC_VALUE_HOST_PIPE_CLEANUP_FINISH,
    XR_RBC_VALUE_TASK_CAPTURE_RESULT,
    XR_RBC_VALUE_CHECKED_CAPTURE_NEW, XR_RBC_VALUE_SCOPE_AWAIT_RESULT,
    XR_RBC_VALUE_CHECKED_CAPTURE_BYTE, XR_RBC_VALUE_CHECKED_PROCESS_WAIT,
    XR_RBC_VALUE_CHECKED_CAPTURE_PUSH, XR_RBC_VALUE_CHECKED_CAPTURE_EMPTY,
    XR_RBC_VALUE_NET_UDP_MULTICAST_BIND, XR_RBC_VALUE_NET_UDP_SEND,
    XR_RBC_VALUE_NET_UDP_PEER_HOST, XR_RBC_VALUE_NET_UDP_PEER_PORT,
    XR_RBC_VALUE_CLASS_REFERENCE_CLEAR, XR_RBC_VALUE_NET_TLS_SERVER_CONTEXT,
    XR_RBC_VALUE_CLASS_I64_REF_CALL, XR_RBC_VALUE_GUARDED_I64_CALL,
    XR_RBC_VALUE_CLEANUP_CLASS_READ_RELEASE, XR_RBC_VALUE_GUARDED_I64_READ_CALL,
    XR_RBC_VALUE_PROTECTED_SLOT_NEW, XR_RBC_VALUE_PROTECTED_SLOT_READ,
    XR_RBC_VALUE_GUARDED_CLASS_SLOT_READ, XR_RBC_VALUE_PROTECTED_I64_CALL,
    XR_RBC_VALUE_GUARDED_CLASS_SLOT_WRITE,
    /* Bind every key of the Context in source as one group; TASK_LOCAL_POP removes it. */
    XR_RBC_VALUE_CONTEXT_SPREAD
} XrRbcValueOperation;

typedef struct XrRbcValueAccess {
    XrRbcValueOperation operation;
    /* SSA ids in this function, including borrowed formals. Zero is absent.
     * A scalar operand/result resolves through locations; a managed one uses
     * the real common home, never a register address as an owning place. */
    uint32_t result, source, other;
    /* Literal/module-slot/callee/selected-home-edge ordinal, according to op.
     * CALL arguments are SSA ids in the immutable arguments span; window is
     * its ordinary physical call window. INVOKE uses source as a flag for
     * a selected-edge transfer following each receiver. INVOKE_INDIRECT shares
     * that geometry; index names the callable signature and arguments starts
     * with the callable value, followed by its formals. A Slice result also uses other for
     * its one-based common HomeCall, including the proven actual origin and
     * caller landing. RETURN source names its SSA result and Slice index its
     * one-based common RETURN_TRANSFER event.
     * EDGE uses first/count source/target SSA pairs, count measuring pairs,
     * for type-zero transport absent from common typed homes. Its index is
     * UINT32_MAX when there is no common typed edge, never ambiguous edge zero.
     * A sealed Array capacity ENTRY or LATCH uses a one-based window. */
    /* ARRAY/MAP index is the verified catalog role, first/count its complete
     * SSA operands. Mutations operate directly on their binding.
     * Keyed Map reads also project source/other to local Frame owner slots
     * (one-based, zero for a borrowed Map or String origin). For a Map
     * formal, window is its zero-based parameter, otherwise UINT32_MAX.
     * Local keyed edits project source to the writable binding slot and
     * other to the borrowed key slot. */
    /* SET index is the dedicated LIR operation and other its one-based common
     * SET_OPERATION event. */
    /* CLASS_ARRAY_SET uses source for the instance, index for its field
     * ordinal, other for the item, and first/count for the signed index SSA
     * operand. */
    /* SLICE index is its closed role, first/count its full SSA operand span.
     * Only NEW over a real State reference uses source=XR_LIR_STATE_REF as the
     * received closed READ binding role, not another SSA operand or write cap.
     * window is a one-based common loan event for construction/END, zero for
     * readers and materialization. Natural bytes never carry a keeper owner. */
    /* STRING_APPEND_OWNED index is its one-based APPEND_TRANSFER event.
     * source moves, other borrows, and result has its own receiving slot. */
    /* STRING_SLICE borrows source, with the start and end SSA ids in other and index. */
    /* STRING_INDEX_OF borrows source and other and names the start SSA id in index. */
    /* STRING_TEST borrows source and other; index is its runtime test ordinal. */
    /* String BINDING accesses and STRING_APPEND_BINDING index their exact
     * common event. A writing access uses window=UINT32_MAX. The receiving
     * binding retains a borrowed formal before it replaces the old owner. */
    /* CELL index is its exact one-based common Cell event. Aliases use other
     * for a physical scope capability; operation hooks keep their normal SSA
     * operands. Scope exit and RELEASE never read retired natural bytes. */
    /* HOST_FILE_WRITE takes the byte offset from one ordinary argument row. */
    /* TASK_OWNER_SPAWN retains the managed values in the ordered argument span.
     * Its window holds XR_RBC_SPAWN_MAIN for main affinity,
     * XR_RBC_SPAWN_BACKGROUND for a background task and XR_RBC_SPAWN_PINNED
     * for a task on a thread of its own. XR_RBC_SPAWN_THREAD, always with
     * XR_RBC_SPAWN_PINNED, starts the body of a Thread handle. */
    /* CHECKED_EMPTY_ARRAY carries the exact Array image row in index. The
     * common checked receivers use index to name their producing access. */
    /* CHECKED_TASK_AGGREGATE uses first/source for the complete item span and
     * index for the aggregate role. count stays the selected-edge flag. */
    /* CHECKED_STRING_RECV uses index for an optional timeout operand. */
    /* CLASS_ATOMIC_I64_RMW names the field in index, order in first, and subtraction in count. */
    /* CHECKED_CLASS_ARRAY_PUSH uses first for the item's SSA ID and its
     * replacement workspace, in that order. SHIFT uses only the workspace.
     * window is the status register for both operations. */
    /* CHECKED_DIRECT_CALL names its exact callee in index. PUSH_STATUS
     * uses the ordinary Class Array push fields and an owner-free result. */
    /* GUARDED_UNIT_CALL borrows the Fn in source and its defer receiver in
     * other. Index is the Fn signature, first is the field, and count is the
     * optional one-based containing field. GUARDED_I64_CALL adds its scalar result
     * and uses window as the checked index of its single language argument. */
    uint32_t index, first, count, window;
} XrRbcValueAccess;
XR_STATIC_ASSERT(sizeof(XrRbcValueAccess)==32,"ordinary typed access rows occupy thirty-two bytes");
enum { XR_RBC_SPAWN_MAIN = 1, XR_RBC_SPAWN_BACKGROUND = 2, XR_RBC_SPAWN_PINNED = 4, XR_RBC_SPAWN_THREAD = 8 };

static inline bool rbc_value_checked_managed(XrRbcValueOperation operation) {
    return operation == XR_RBC_VALUE_CHECKED_EMPTY_ARRAY ||
        operation == XR_RBC_VALUE_CHECKED_TASK_AGGREGATE || operation == XR_RBC_VALUE_CHECKED_CLASS_ARRAY_PUSH ||
        operation == XR_RBC_VALUE_CHECKED_CLASS_ARRAY_SHIFT_I64 || operation == XR_RBC_VALUE_CHECKED_DIRECT_CALL ||
        operation == XR_RBC_VALUE_CHECKED_NULLABLE_I64_UNWRAP ||
        operation == XR_RBC_VALUE_CHECKED_PIPE_CALL || operation == XR_RBC_VALUE_CHECKED_STRING_RECV ||
        operation == XR_RBC_VALUE_CHECKED_CAPTURE_NEW ||
        operation == XR_RBC_VALUE_SCOPE_AWAIT_RESULT || operation == XR_RBC_VALUE_CHECKED_CAPTURE_BYTE ||
        operation == XR_RBC_VALUE_CHECKED_PROCESS_WAIT || operation == XR_RBC_VALUE_CHECKED_CAPTURE_PUSH ||
        operation == XR_RBC_VALUE_CHECKED_CAPTURE_EMPTY;
}
static inline bool rbc_value_checked_primitive(XrRbcValueOperation operation) {
    return operation == XR_RBC_VALUE_HOST_DIRECTORY_NEXT_CHECKED || rbc_value_checked_managed(operation);
}

static inline XrRbcValueAccess rbc_capture_new_access(XrRbcValueAccess access) {
    return (XrRbcValueAccess){.operation=XR_RBC_VALUE_CLASS_NEW,.result=access.result,.first=access.first,
        .count=access.index ? access.index : 2};
}

static inline XrRbcValueAccess rbc_capture_push_access(XrRbcValueAccess access) {
    return (XrRbcValueAccess){.operation=XR_RBC_VALUE_ARRAY,.index=XR_LIR_ARRAY_OP_PUSH,
        .first=access.first,.count=2,.window=access.index};
}

/* A read operand of an owner word, resolved once at emission: the payload
 * offset and Frame slot of a plain local owner; with offset UINT32_MAX, the
 * zero-based ordinal of a borrowed formal; with offset XR_RBC_OWNER_LITERAL,
 * the zero-based module literal index of a borrowed String literal, read
 * from the execution's literal table. */
typedef struct XrRbcOwnerOperand {
    uint32_t offset, slot;
} XrRbcOwnerOperand;
#define XR_RBC_OWNER_LITERAL (UINT32_MAX - 1u)
/* A Map word's key operand names a one-based local slot, or with this bit a
 * zero-based module literal index read from the execution's literal table. */
#define XR_RBC_LITERAL_OPERAND UINT32_C(0x80000000)
#define XR_RBC_OWNER_OPERANDS 2u
/* An owner read word's operands and, for a Map index whose result is a plain
 * register, that register; UINT32_MAX otherwise. */
typedef struct XrRbcOwnerPlan {
    XrRbcOwnerOperand operands[XR_RBC_OWNER_OPERANDS];
    uint32_t result;
} XrRbcOwnerPlan;
/* One formal of a planned owner call: a plain scalar copied from caller
 * register from to callee register to, or, with to UINT32_MAX, an owner
 * formal naming caller value from (the call's result for a landing formal)
 * and that value's caller Frame slot. */
typedef struct XrRbcCallFormal {
    uint32_t from, to;
    size_t slot;
} XrRbcCallFormal;
#define XR_RBC_CALL_PLAN_FORMALS 8u
/* A selected owner call resolved once at emission, compiler-owned code only.
 * callee is NULL where the call keeps resolving its formals each time. A
 * landing argument moves between the two caller slots when they differ. */
typedef struct XrRbcCallPlan {
    const struct XrRbcValueCode *callee;
    const XrRbcCallFormal *formals;
    size_t landing_from, landing_to;
} XrRbcCallPlan;
typedef struct XrRbcValueCode {
    const XrLirValueHomes *homes;
    const XrRbcValueLocation *locations; /* SSA indexed, including unused zero. */
    uint32_t value_count;
    const uint32_t *parameters; /* Logical LIR parameter SSA ids, in order. */
    uint32_t parameter_count;
    const uint32_t *task_parameter_errors; /* Exact error image rows of borrowed formals. */
    /* Value-indexed error identities of TaskResult, its Nullable wrapper,
     * and its projected Error owner. Zero means no exact business error. */
    const uint32_t *task_value_errors;
    /* Sealed SSA identities of boolean words in a shared scalar register or spill. */
    const uint8_t *boolean_values;
    /* Bit p is set when formal p is a plain scalar; filled after compilation
     * for the first 64 formals, which every register call window covers. */
    uint64_t scalar_formals;
    uint32_t error_type; /* Exact one-based value image row for a business error. */
    uint32_t task_error_literal; /* One-based resolved metadata for a worker with an error payload. */
    uint32_t task_error_key; /* Nominal error type named by that literal. */
    uint32_t directory_frame_source; /* Eager owned frame source before any guest cleanup registration. */
    bool error_unit, strict_utf8;
    /* Common String bindings need cold setup before any checked operand borrow.
     * The compiler projects this bit once; ordinary scalar functions never
     * acquire a typed activation or execute a new dispatch path. */
    bool string_binding_setup;
    bool map_formal_reads; /* Prepare borrowed Map addresses only for keyed formal reads. */
    /* Value -> one-based module literal index of a borrowed String literal,
     * zero otherwise; NULL when the function borrows none. */
    const uint32_t *literals;
    const XrRbcValueAccess *accesses;
    size_t access_count;
    /* One per access, filled only for owner read words of compiler-owned
     * code; NULL when the function has none. */
    const XrRbcOwnerPlan *owner_plans;
    /* One per access, filled only for planned owner calls of compiler-owned
     * code, with call_formals holding their rows; NULL when there are none. */
    const XrRbcCallPlan *call_plans;
    const XrRbcCallFormal *call_formals;
    const uint32_t *arguments;
    size_t argument_count;
    const struct XrtPodDisplay *displays;
    size_t display_count;
    const uint32_t *scope_values; /* Physical scope ordinal -> original SSA capability. */
    uint32_t scope_count;
    uint32_t process_constructor_source; /* Eager allocation uses the verified constructor's first owning instruction. */
} XrRbcValueCode;

static inline bool rbc_value_boolean(const XrRbcValueCode *code, uint32_t value) {
    return code && code->boolean_values && value && value <= code->value_count &&
        ((code->boolean_values[value / 8u] >> (value % 8u)) & 1u);
}

static inline bool rbc_value_checked_class_edit(const XrRbcValueCode *code, XrRbcValueAccess access,
    XrRbcValueAccess *edit) {
    bool shift = access.operation == XR_RBC_VALUE_CHECKED_CLASS_ARRAY_SHIFT_I64;
    if (!shift && (!code->arguments || access.first >= code->argument_count)) return false;
    *edit = (XrRbcValueAccess){.operation=shift ? access.operation : XR_RBC_VALUE_CLASS_ARRAY_PUSH,
        .index=access.index,.source=access.source,.result=shift ? access.result : 0,
        .other=shift ? 0 : code->arguments[access.first]};
    return true;
}
/* The one-based module literal index a borrowed String literal reads. */
static inline uint32_t rbc_value_literal_index(const XrRbcValueCode *code, uint32_t value) {
    return code->literals && value && value <= code->value_count ? code->literals[value] : 0;
}
/* A Map word's key or source operand: the literal flag with a borrowed
 * literal's index, a one-based local slot, or zero to resolve dynamically. */
static inline uint32_t rbc_local_borrow_operand(const XrRbcValueCode *code, uint32_t value) {
    uint32_t literal = rbc_value_literal_index(code, value);
    return literal ? XR_RBC_LITERAL_OPERAND | (literal - 1) : rbc_local_borrow_slot(code->homes, value);
}

/* The start of an access's operand span in its function's argument table.
 * A function whose accesses name no operand never allocates that table, and
 * offsetting a null pointer is undefined even by zero, so an access without
 * operands has no span pointer at all. Readers of a span take it from here
 * rather than offsetting the table themselves. */
static inline const uint32_t *rbc_value_arguments(const XrRbcValueCode *code,
    XrRbcValueAccess access) {
    return access.count ? code->arguments + access.first : NULL;
}

/* A plain local owner of one Header: a String or container value in its own
 * Frame home, reached directly rather than through a binding, formal, borrow,
 * literal cache, view or callable transport. The generic path re-derives
 * exactly these facts on every execution; a specialized word relies on them. */
static inline bool rbc_value_header_owner(const XrtValueImage *image, const XrRbcValueCode *code, uint32_t value) {
    const XrLirValueHomes *homes = code->homes;
    if (!image || !image->types || !homes || !homes->values || !code->locations || !value ||
        value > code->value_count || value > homes->value_count) return false;
    const XrLirValueHome *home = &homes->values[value];
    if (!home->type || home->type > image->type_count || home->parameter || home->borrow_source ||
        home->owner_count != 1 || home->size != sizeof(XrtManagedHeader *) || home->byte_count ||
        home->transport != XR_LIR_CALLABLE_TRANSPORT_NONE || home->cell_transport || home->view_workspace ||
        home->view_storage != XR_LIR_SLICE_STORAGE_NONE || home->literal_borrow || home->offset == SIZE_MAX ||
        home->first_owner >= homes->frame.slot_count || !homes->frame.owned_offsets ||
        homes->frame.owned_offsets[home->first_owner] != home->offset ||
        code->locations[value].kind != XR_RBC_VALUE_NOWHERE || (homes->bindings && homes->bindings[value].type))
        return false;
    XrtValueKind kind = image->types[home->type - 1].kind;
    return kind == XRT_VALUE_STRING || xrt_value_kind_is_array(kind) || kind == XRT_VALUE_MAP_STRING_I64 ||
        kind == XRT_VALUE_MAP_STRING_STRING || kind == XRT_VALUE_MAP_STRING_JSON_SCALAR || kind == XRT_VALUE_SET_I64;
}
/* A member of the landing chain: one Array, String or Map Header that stays
 * in the caller's result landing for the whole call. Owner words reach it through the landing
 * formal's caller owner field, exactly like a borrowed formal. */
static inline bool rbc_value_landing_owner(const XrtValueImage *image, const XrRbcValueCode *code, uint32_t value) {
    const XrLirValueHomes *homes = code->homes;
    if (!image || !image->types || !homes || !homes->values || !homes->landing_parameter || !code->locations ||
        !value || value > code->value_count || value > homes->value_count) return false;
    const XrLirValueHome *home = &homes->values[value];
    return home->landing && home->parameter == homes->landing_parameter && home->type &&
        home->type <= image->type_count && home->owner_count == 1 && home->size == sizeof(XrtManagedHeader *) &&
        !home->byte_count && home->offset == SIZE_MAX && home->first_owner == SIZE_MAX &&
        code->locations[value].kind == XR_RBC_VALUE_NOWHERE &&
        (!homes->bindings || !homes->bindings[value].type) && (xrt_value_kind_is_array(image->types[home->type - 1].kind) ||
            image->types[home->type - 1].kind == XRT_VALUE_STRING ||
            image->types[home->type - 1].kind == XRT_VALUE_MAP_STRING_I64);
}
/* A borrowed formal that an owner call fills from a plain local owner of its
 * caller: owner reads use the caller's owner field while this activation
 * runs, and an activation entered any other way takes the generic step. */
static inline bool rbc_value_header_formal(const XrtValueImage *image, const XrRbcValueCode *code, uint32_t value) {
    const XrLirValueHomes *homes = code->homes;
    if (!image || !image->types || !homes || !homes->values || !code->locations || !code->parameters || !value ||
        value > code->value_count || value > homes->value_count) return false;
    const XrLirValueHome *home = &homes->values[value];
    return home->parameter && home->parameter <= code->parameter_count &&
        code->parameters[home->parameter - 1] == value && home->type && home->type <= image->type_count &&
        !home->borrow_source && home->owner_count == 1 && home->size == sizeof(XrtManagedHeader *) &&
        !home->byte_count && home->transport == XR_LIR_CALLABLE_TRANSPORT_NONE && !home->cell_transport &&
        !home->view_workspace && home->view_storage == XR_LIR_SLICE_STORAGE_NONE && !home->literal_borrow &&
        code->locations[value].kind == XR_RBC_VALUE_NOWHERE && !(homes->bindings && homes->bindings[value].type);
}
/* A read operand: a plain local owner or such a borrowed formal. */
static inline bool rbc_value_header_operand(const XrtValueImage *image, const XrRbcValueCode *code, uint32_t value) {
    return rbc_value_header_owner(image, code, value) || rbc_value_header_formal(image, code, value);
}
/* An edge whose only remaining pair is one direct Header move. */
static inline bool rbc_value_owner_edge(const XrRbcValueCode *code, XrRbcValueAccess access) {
    const XrLirValueHomes *homes = code->homes;
    if (access.index == UINT32_MAX || !homes || !homes->edges || access.index >= homes->edge_count ||
        access.count != 1 || access.other || access.window || !code->arguments ||
        access.first > code->argument_count || code->argument_count - access.first < 2) return false;
    const XrLirHomeEdge *edge = &homes->edges[access.index];
    if (!edge->direct_header_move || edge->count != 1 || !homes->transfers ||
        edge->first >= homes->transfer_count) return false;
    const XrLirHomeTransfer *transfer = &homes->transfers[edge->first];
    return code->arguments[access.first] == transfer->source && code->arguments[access.first + 1] == transfer->target;
}
/* A local record or tuple without owner leaves, in its own Frame payload
 * home and reached directly rather than through a binding, formal, borrow,
 * view, Cell, callable transport, shared chain or value-home row. Its value
 * is exactly its bytes: the generic step copies them with memmove, clears
 * them with memset, and publishes an edge through its static spans. */
static inline bool rbc_value_byte_local(const XrtValueImage *image, const XrRbcValueCode *code, uint32_t value) {
    const XrLirValueHomes *homes = code->homes;
    if (!image || !image->types || !homes || !homes->values || !code->locations || !value ||
        value > code->value_count || value > homes->value_count) return false;
    const XrLirValueHome *home = &homes->values[value];
    if (!home->type || home->type > image->type_count || home->parameter || home->borrow_source ||
        home->owner_count || !home->size || home->offset == SIZE_MAX || home->size > SIZE_MAX - home->offset ||
        home->transport != XR_LIR_CALLABLE_TRANSPORT_NONE || home->cell_transport || home->view_workspace ||
        home->view_storage != XR_LIR_SLICE_STORAGE_NONE || home->literal_borrow || home->module_array_slot ||
        home->stationary_owner || home->landing || home->value_home || home->temporary_value_home ||
        code->locations[value].kind != XR_RBC_VALUE_NOWHERE || (homes->bindings && homes->bindings[value].type) ||
        (home->byte_count && !homes->bytes) || home->first_bytes > homes->byte_count ||
        home->byte_count > homes->byte_count - home->first_bytes) return false;
    const XrtValueImageType *row = &image->types[home->type - 1];
    if (!xrt_value_kind_has_fields(row->kind) || !xrt_value_image_type_owner_free(row) ||
        row->size != home->size || xrt_value_image_record_has_atomic_field(image, row)) return false;
    for (size_t b = 0; b < home->byte_count; ++b) {
        XrLirHomeBytes span = homes->bytes[home->first_bytes + b];
        if (span.offset > home->size || span.size > home->size - span.offset) return false;
    }
    return true;
}
/* Two such values of one type whose payload bytes do not overlap. */
static inline bool rbc_value_byte_pair(const XrRbcValueCode *code, uint32_t to, uint32_t from) {
    const XrLirValueHome *a = &code->homes->values[to], *b = &code->homes->values[from];
    return a->type == b->type && a->size == b->size &&
        (a->offset + a->size <= b->offset || b->offset + b->size <= a->offset);
}
enum { XR_RBC_BYTE_EDGE_TRANSFERS = 16 };
/* An edge whose every transfer copies such a value into another of its type
 * or passes it to itself, whose remaining pairs all name typed targets, and
 * whose destinations overlap none of its sources apart from those passed to
 * themselves. The generic transaction snapshots every source and then writes
 * each destination's spans in transfer order, so a value passed to itself
 * keeps its bytes; copying the other spans straight from the unchanged
 * sources in that order writes the same bytes. */
static inline bool rbc_value_byte_edge(const XrtValueImage *image, const XrRbcValueCode *code,
    XrRbcValueAccess access) {
    const XrLirValueHomes *homes = code->homes;
    if (access.operation != XR_RBC_VALUE_EDGE || access.result || access.source || access.other || access.window ||
        access.index == UINT32_MAX || !homes || !homes->edges || access.index >= homes->edge_count ||
        !homes->transfers || access.first > code->argument_count ||
        access.count > (code->argument_count - access.first) / 2 || (access.count && !code->arguments)) return false;
    const XrLirHomeEdge *edge = &homes->edges[access.index];
    if (edge->direct_header_move || !edge->count || edge->count > XR_RBC_BYTE_EDGE_TRANSFERS ||
        edge->first > homes->transfer_count || edge->count > homes->transfer_count - edge->first) return false;
    const XrLirHomeTransfer *transfers = homes->transfers + edge->first;
    for (size_t p = 0; p < edge->count; ++p) {
        const XrLirHomeTransfer *transfer = &transfers[p];
        if (transfer->source_workspace || transfer->target_workspace ||
            transfer->borrowed_owner_workspace != SIZE_MAX || transfer->source_storage != XR_LIR_SLICE_STORAGE_NONE ||
            transfer->hold_transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_NONE ||
            (transfer->transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_NONE &&
                transfer->transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_BORROW &&
                transfer->transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_COPY &&
                transfer->transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_MOVE) ||
            !rbc_value_byte_local(image, code, transfer->source) ||
            !rbc_value_byte_local(image, code, transfer->target)) return false;
    }
    for (size_t p = 0; p < edge->count; ++p)
        for (size_t q = 0; q < edge->count; ++q)
            if ((p != q || transfers[p].target != transfers[p].source) &&
                !rbc_value_byte_pair(code, transfers[p].target, transfers[q].source)) return false;
    for (uint32_t p = 0; p < access.count; ++p) {
        uint32_t target = code->arguments[access.first + (size_t)p * 2 + 1];
        if (!target || target > homes->value_count || !homes->values[target].type) return false;
    }
    return true;
}
/* A copy between two such values: the generic step moves the whole value. */
static inline bool rbc_value_byte_copy(const XrtValueImage *image, const XrRbcValueCode *code,
    XrRbcValueAccess access) {
    return access.operation == XR_RBC_VALUE_COPY && !access.other && access.result != access.source &&
        rbc_value_byte_local(image, code, access.result) && rbc_value_byte_local(image, code, access.source) &&
        rbc_value_byte_pair(code, access.result, access.source);
}
/* A drop of such a value: the generic step clears its bytes. */
static inline bool rbc_value_byte_drop(const XrtValueImage *image, const XrRbcValueCode *code,
    XrRbcValueAccess access) {
    return access.operation == XR_RBC_VALUE_DROP && !access.result && !access.other &&
        rbc_value_byte_local(image, code, access.source);
}
static inline XrtValueKind rbc_value_home_kind(const XrtValueImage *image, const XrRbcValueCode *code, uint32_t value) {
    return image->types[code->homes->values[value].type - 1].kind;
}
static inline bool rbc_value_register_operand(const XrRbcValueCode *code, uint32_t value) {
    return code->locations && value && value <= code->value_count &&
        (code->locations[value].kind == XR_RBC_VALUE_REGISTER || code->locations[value].kind == XR_RBC_VALUE_SPILL);
}
/* A read Array operand whose backing stores fixed scalars or Strings. */
static inline bool rbc_value_backed_array(const XrtValueImage *image, const XrRbcValueCode *code, uint32_t value) {
    if (!rbc_value_header_operand(image, code, value)) return false;
    return xrt_value_kind_is_scalar_array(rbc_value_home_kind(image, code, value));
}
/* String reads use a plain local owner. A literal operand of equality or
 * length is materialized: literal cache borrows only serve owned appends and
 * borrowed Map keys. */
static inline bool rbc_value_local_string(const XrtValueImage *image, const XrRbcValueCode *code, uint32_t value) {
    return rbc_value_header_owner(image, code, value) && rbc_value_home_kind(image, code, value) == XRT_VALUE_STRING;
}
static inline bool rbc_value_read_string(const XrtValueImage *image, const XrRbcValueCode *code, uint32_t value) {
    return rbc_value_header_operand(image, code, value) && rbc_value_home_kind(image, code, value) == XRT_VALUE_STRING;
}
/* A hold or unhold whose operand and result share one local owner slot only
 * starts or ends the view register; the owner stays where it is. */
static inline bool rbc_value_held_word(const XrtValueImage *image, const XrRbcValueCode *code,
    XrRbcValueAccess access) {
    if ((access.operation != XR_RBC_VALUE_ARRAY_HOLD && access.operation != XR_RBC_VALUE_ARRAY_UNHOLD) ||
        access.other || access.first || access.count) return false;
    if (rbc_value_landing_owner(image, code, access.source) && rbc_value_landing_owner(image, code, access.result))
        return true;
    return rbc_value_header_owner(image, code, access.source) && rbc_value_header_owner(image, code, access.result) &&
        code->homes->values[access.source].first_owner == code->homes->values[access.result].first_owner;
}
/* A held String append onto a local or landing owner whose suffix is a read
 * operand or a borrowed literal keeper. */
static inline bool rbc_value_held_append_word(const XrtValueImage *image, const XrRbcValueCode *code,
    XrRbcValueAccess access) {
    if (access.operation != XR_RBC_VALUE_STRING_HELD_APPEND || access.result || access.index || access.count ||
        access.window || access.first || !access.other || access.other > code->value_count ||
        access.other > code->homes->value_count) return false;
    if (!rbc_value_local_string(image, code, access.source) && !rbc_value_landing_owner(image, code, access.source))
        return false;
    const XrLirValueHome *suffix = &code->homes->values[access.other];
    return suffix->literal_borrow ? rbc_value_literal_index(code, access.other) != 0 :
        rbc_value_read_string(image, code, access.other);
}
/* A borrowed String literal, read from the execution's literal table. */
static inline bool rbc_value_literal_keeper(const XrRbcValueCode *code, uint32_t value) {
    return rbc_value_literal_index(code, value) != 0;
}
/* An i64 Map index whose Map and key are local owners and whose result is a
 * register: the word reads both Headers from their slots and probes inline. */
static inline bool rbc_value_map_index_word(const XrtValueImage *image, const XrRbcValueCode *code,
    XrRbcValueAccess access) {
    if (access.operation != XR_RBC_VALUE_MAP || access.index != XR_LIR_MAP_OP_INDEX || access.count != 2 ||
        !code->arguments || access.first > code->argument_count || access.count > code->argument_count - access.first)
        return false;
    const uint32_t *args = rbc_value_arguments(code, access);
    return rbc_value_header_operand(image, code, args[0]) &&
        rbc_value_home_kind(image, code, args[0]) == XRT_VALUE_MAP_STRING_I64 &&
        (rbc_value_read_string(image, code, args[1]) || rbc_value_literal_keeper(code, args[1])) &&
        rbc_value_register_operand(code, access.result);
}
static inline bool rbc_value_array_word(const XrtValueImage *image, const XrRbcValueCode *code,
    XrRbcValueAccess access, uint32_t operation) {
    if (access.operation != XR_RBC_VALUE_ARRAY || access.index != operation || access.source || access.other ||
        access.window != UINT32_MAX || !code->arguments || access.first > code->argument_count ||
        access.count > code->argument_count - access.first) return false;
    const uint32_t *args = rbc_value_arguments(code, access);
    if (operation == XR_LIR_ARRAY_OP_LEN)
        return access.count == 1 && rbc_value_backed_array(image, code, args[0]) &&
            rbc_value_register_operand(code, access.result);
    if (access.count != 2 || !rbc_value_backed_array(image, code, args[0]) || !rbc_value_register_operand(code, args[1]))
        return false;
    return rbc_value_home_kind(image, code, args[0]) == XRT_VALUE_ARRAY_STRING ?
        rbc_value_local_string(image, code, access.result) : rbc_value_register_operand(code, access.result);
}
/* A read of a local Cell that is not forwarded copies its Header owner into a
 * plain local owner of the same type. */
static inline bool rbc_value_binding_copy(const XrtValueImage *image, const XrRbcValueCode *code,
    XrRbcValueAccess access) {
    const XrLirValueHomes *homes = code->homes;
    if (access.operation != XR_RBC_VALUE_BINDING_READ || access.other || access.first || access.count ||
        access.window || !homes || !homes->bindings || !access.source || access.source > code->value_count ||
        access.source > homes->value_count || !rbc_value_header_owner(image, code, access.result)) return false;
    if (access.index && (!homes->events || access.index > homes->event_count ||
        homes->events[access.index - 1].forwarding_mode || homes->events[access.index - 1].transfer_mode)) return false;
    const XrLirHomeBinding *binding = &homes->bindings[access.source];
    const XrLirValueHome *cell = &homes->values[access.source];
    return binding->type && binding->kind == XR_LIR_HOME_BINDING_LOCAL && !binding->parameter && !binding->source &&
        binding->type == homes->values[access.result].type && !cell->parameter && !cell->borrow_source &&
        binding->first_owner < homes->frame.slot_count && homes->frame.owned_offsets &&
        homes->frame.owned_offsets[binding->first_owner] == binding->offset;
}
/* A binding created from or read back into its owner by a forwarding move,
 * which admission pairs with the release word it replaces. */
static inline bool rbc_value_binding_move(const XrRbcValueCode *code, XrRbcValueAccess access) {
    const XrLirValueHomes *homes = code->homes;
    return (access.operation == XR_RBC_VALUE_BINDING_NEW || access.operation == XR_RBC_VALUE_BINDING_READ) &&
        access.index && homes && homes->events && access.index <= homes->event_count &&
        homes->events[access.index - 1].forwarding_mode == XR_LIR_OWNERSHIP_TRANSFER_MOVE;
}
/* A Set or push of an i64 Array through its local binding, carrying the
 * common operation ordinal of a local update. */
/* A scalar without a typed home, a binding or a Frame home. */
static inline bool rbc_value_plain_scalar(const XrRbcValueCode *code, uint32_t value) {
    const XrLirValueHomes *homes = code->homes;
    return rbc_value_register_operand(code, value) && (!homes || (homes->values && value <= homes->value_count &&
        !homes->values[value].type && (!homes->bindings || !homes->bindings[value].type)));
}
/* Whether formal p is a plain scalar, from the mask compilation filled. */
static inline bool rbc_value_scalar_formal(const XrRbcValueCode *code, uint32_t p) {
    return p < 64u ? (code->scalar_formals >> p) & 1u : rbc_value_plain_scalar(code, code->parameters[p]);
}
/* A direct call whose every argument is a plain scalar for a scalar formal or
 * a plain local owner its callee borrows through an owner formal of the same
 * type. Its callee description is the only fact outside the caller's code. */
static inline bool rbc_value_call_word(const XrtValueImage *image, const XrRbcValueCode *code,
    const XrRbcValueCode *callee, XrRbcValueAccess access) {
    if (access.operation != XR_RBC_VALUE_CALL || access.source || access.other || !callee || !callee->locations ||
        callee->error_type || callee->directory_frame_source || callee->parameter_count != access.count ||
        (access.count && (!callee->parameters || !code->arguments)) || access.first > code->argument_count ||
        access.count > code->argument_count - access.first) return false;
    const XrLirValueHomes *formals = callee->homes;
    for (uint32_t p = 0; p < access.count; ++p) {
        uint32_t from = code->arguments[access.first + p], to = callee->parameters[p];
        if (!to || to > callee->value_count) return false;
        if (rbc_value_plain_scalar(callee, to)) {
            if (!rbc_value_plain_scalar(code, from)) return false;
            continue;
        }
        if (!formals || !formals->values || to > formals->value_count ||
            (formals->bindings && formals->bindings[to].type)) return false;
        const XrLirValueHome *formal = &formals->values[to];
        if (!rbc_value_header_owner(image, code, from) || !formal->type || formal->type != code->homes->values[from].type ||
            formal->parameter != p + 1 || !formal->owner_count || formal->borrow_source)
            return false;
    }
    return true;
}
/* Owner words run on an owned activation's Frame view and otherwise take the
 * generic step for the same access. The byte words move no owner but follow
 * the same rule. */
static inline bool rbc_value_owner_word(XrRbcOp op) {
    return (op >= XR_RBC_OWNER_DROP && op <= XR_RBC_OWNER_RETURN) || op == XR_RBC_OWNER_MAP_INDEX ||
        op == XR_RBC_OWNER_ARRAY_HOLD || op == XR_RBC_OWNER_ARRAY_UNHOLD || op == XR_RBC_OWNER_ADOPT ||
        op == XR_RBC_OWNER_STRING_APPEND || (op >= XR_RBC_VALUE_BYTE_EDGE && op <= XR_RBC_VALUE_BYTE_DROP);
}
XR_STATIC_ASSERT(XR_RBC_OWNER_RETURN - XR_RBC_OWNER_DROP == 10, "the eleven owner words are adjacent");
XR_STATIC_ASSERT(XR_RBC_VALUE_BYTE_DROP - XR_RBC_VALUE_BYTE_EDGE == 2, "the three byte words are adjacent");
/* Emission and admission select every word from the same admitted access
 * description and its image: a specialized word only where its static
 * premises hold. A direct call
 * also needs its callee's description, which emission supplies only once
 * every function exists; without it a call keeps the generic word. */
static inline XrRbcOp rbc_value_access_opcode(const XrtValueImage *image, const XrRbcValueCode *code, uint32_t index,
    const XrRbcValueCode *callee) {
    if (!code->accesses || index >= code->access_count) return XR_RBC_VALUE_ACCESS;
    XrRbcValueAccess access = code->accesses[index];
    if (access.operation == XR_RBC_VALUE_PARAMETER_ADOPT && rbc_value_header_owner(image, code, access.result))
        return XR_RBC_OWNER_ADOPT;
    if (rbc_value_held_append_word(image, code, access)) return XR_RBC_OWNER_STRING_APPEND;
    if (rbc_value_held_word(image, code, access))
        return access.operation == XR_RBC_VALUE_ARRAY_HOLD ? XR_RBC_OWNER_ARRAY_HOLD : XR_RBC_OWNER_ARRAY_UNHOLD;
    if (access.operation == XR_RBC_VALUE_MAP) {
        if (rbc_value_map_index_word(image, code, access)) return XR_RBC_OWNER_MAP_INDEX;
        if (xr_lir_map_reads_key(access.index)) return XR_RBC_MAP_READ;
        if (access.source && (access.index == XR_LIR_MAP_OP_SET || access.index == XR_LIR_MAP_OP_REMOVE))
            return XR_RBC_MAP_EDIT;
    }
    if (access.operation == XR_RBC_VALUE_STRING_LITERAL && code->homes && code->homes->values &&
        access.result && access.result <= code->homes->value_count &&
        code->homes->values[access.result].literal_borrow) return XR_RBC_STRING_LITERAL_BORROW;
    if (access.operation == XR_RBC_VALUE_DROP && !access.result && !access.other &&
        rbc_value_header_owner(image, code, access.source)) return XR_RBC_OWNER_DROP;
    if (rbc_value_byte_drop(image, code, access)) return XR_RBC_VALUE_BYTE_DROP;
    if (rbc_value_byte_copy(image, code, access)) return XR_RBC_VALUE_BYTE_COPY;
    if (access.operation == XR_RBC_VALUE_COPY && !access.other && access.result != access.source &&
        rbc_value_header_owner(image, code, access.result) && rbc_value_header_owner(image, code, access.source) &&
        code->homes->values[access.result].type == code->homes->values[access.source].type)
        return XR_RBC_OWNER_COPY;
    if (access.operation == XR_RBC_VALUE_EDGE && !access.result && !access.source && rbc_value_owner_edge(code, access))
        return XR_RBC_OWNER_EDGE;
    if (rbc_value_byte_edge(image, code, access)) return XR_RBC_VALUE_BYTE_EDGE;
    if (rbc_value_array_word(image, code, access, XR_LIR_ARRAY_OP_GET)) return XR_RBC_OWNER_ARRAY_GET;
    if (rbc_value_array_word(image, code, access, XR_LIR_ARRAY_OP_LEN)) return XR_RBC_OWNER_ARRAY_LEN;
    if (rbc_value_binding_copy(image, code, access)) return XR_RBC_OWNER_CELL_READ;
    if ((access.operation == XR_RBC_VALUE_STRING_EQUAL || access.operation == XR_RBC_VALUE_STRING_NOT_EQUAL) &&
        !access.index && !access.first && !access.count && !access.window &&
        rbc_value_read_string(image, code, access.source) && rbc_value_read_string(image, code, access.other) &&
        rbc_value_register_operand(code, access.result)) return XR_RBC_OWNER_STRING_EQUAL;
    if ((access.operation == XR_RBC_VALUE_STRING_LENGTH || access.operation == XR_RBC_VALUE_STRING_BYTE_LENGTH) &&
        !access.other && !access.index && !access.first && !access.count && !access.window &&
        rbc_value_read_string(image, code, access.source) && rbc_value_register_operand(code, access.result))
        return XR_RBC_OWNER_STRING_LENGTH;
    if (rbc_value_binding_move(code, access)) return XR_RBC_OWNER_BINDING_MOVE;
    if (rbc_value_call_word(image, code, callee, access)) return XR_RBC_OWNER_CALL;
    if (access.operation == XR_RBC_VALUE_RETURN && !access.index && !access.other && !access.result &&
        !access.first && !access.count && !access.window &&
        (!access.source || rbc_value_plain_scalar(code, access.source) ||
            rbc_value_header_owner(image, code, access.source) || rbc_value_landing_owner(image, code, access.source)))
        return XR_RBC_OWNER_RETURN;
    return XR_RBC_VALUE_ACCESS;
}

/* Pair existing bytecode words so both original source positions and
 * transfer facts remain available. The query, a keyed read or an owner Map
 * index, must read this exact keeper. */
static inline bool rbc_literal_map_pair(const XrRbcValueCode *code, uint32_t first, uint32_t second) {
    uint32_t read_op = second & 65535u;
    if (((first >> 8) & 255u) || (read_op != XR_RBC_MAP_READ && read_op != XR_RBC_OWNER_MAP_INDEX) ||
        (first >> 16) >= code->access_count || (second >> 16) >= code->access_count) return false;
    const XrRbcValueAccess literal = code->accesses[first >> 16];
    const XrRbcValueAccess read = code->accesses[second >> 16];
    return rbc_value_access_opcode(NULL, code, first >> 16, NULL) == XR_RBC_STRING_LITERAL_BORROW &&
        (read_op == XR_RBC_MAP_READ ? rbc_value_access_opcode(NULL, code, second >> 16, NULL) == XR_RBC_MAP_READ :
            read.operation == XR_RBC_VALUE_MAP && read.index == XR_LIR_MAP_OP_INDEX) &&
        read.other && read.other == rbc_local_borrow_operand(code, literal.result) &&
        read.count == 2 && code->arguments && read.first <= code->argument_count &&
        code->argument_count - read.first >= 2 && code->arguments[(size_t)read.first + 1] == literal.result;
}

static inline uint32_t rbc_map_formal(const XrRbcValueCode *code, uint32_t value) {
    if (!code->homes || !value || value > code->homes->value_count) return UINT32_MAX;
    const XrLirValueHome *home = &code->homes->values[value];
    uint32_t parameter = home->parameter - 1;
    return parameter < code->parameter_count && code->parameters && code->parameters[parameter] == value ?
        parameter : UINT32_MAX;
}

typedef struct XrRbcValueRuntime XrRbcValueRuntime;
#endif // XRBC_VALUE_CODE_H
