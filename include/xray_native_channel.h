/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XRAY_NATIVE_CHANNEL_H
#define XRAY_NATIVE_CHANNEL_H
#include "xray_native_managed_root.h"
#include "xray_native_task.h"
#include "xray_native_value_image.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Both endpoint outputs are true-empty. Success fills both; a failure leaves
 * both empty, and the unchecked form records it on the execution. */
XRAY_API XrtManagedStatus xrt_native_channel_new_checked(int64_t capacity, XrtValueKind element, uint32_t source,
    XrtManagedHeader **sender, XrtManagedHeader **receiver);
XRAY_API void xrt_native_channel_new(int64_t capacity, XrtValueKind element, XrtManagedHeader **sender,
    XrtManagedHeader **receiver, uint32_t source);
XRAY_API uint32_t xrt_native_channel_string_try_send(XrtManagedHeader *, XrtManagedHeader *value, uint32_t source);
XRAY_API uint32_t xrt_native_channel_string_try_recv(XrtManagedHeader *, XrtManagedHeader **value, uint32_t source);
XRAY_API uint32_t xrt_native_channel_array_u8_try_send(XrtManagedHeader *, XrtManagedHeader *value, uint32_t source);
XRAY_API uint32_t xrt_native_channel_array_u8_try_recv(XrtManagedHeader *, XrtManagedHeader **value, uint32_t source);
XRAY_API uint32_t xrt_native_channel_i64_try_send(XrtManagedHeader *, int64_t value, uint32_t source_id);
XRAY_API uint32_t xrt_native_channel_i64_try_recv(XrtManagedHeader *, int64_t *value, uint32_t source_id);
typedef struct XrtChannelI64Wait {
    struct XrtChannelWait *operation;
    XrtTaskHandle ready;
    /* Cancellation mask of the step that parks on this token. */
    bool masked;
} XrtChannelI64Wait;
/* Internal OsOnce gate: its private Boolean view follows the real token.
 * An unfinished acquisition owns a wait and returns any delivered token
 * before dropping it. Successful acquisition leaves release to its caller. */
typedef struct XrtOnceGateWait {
    XrtChannelI64Wait channel;
    XrtManagedHeader *gate;
} XrtOnceGateWait;
XRAY_API XrtManagedHeader *xrt_native_once_gate_new(uint32_t source);
/* Acquisition returns false when the caller must park on the wait. It
 * returns true when it took the token, or when the task was cancelled; the
 * cancellation is then pending on the execution and the wait stays empty. */
XRAY_API bool xrt_native_once_gate_acquire(XrtManagedHeader *, XrtOnceGateWait *empty, uint32_t source);
/* Returns true, with the failure pending, when the wait ended without the
 * token. */
XRAY_API bool xrt_native_once_gate_finish(XrtOnceGateWait *, XrtTaskResult, uint32_t source);
XRAY_API void xrt_native_once_gate_drop(XrtOnceGateWait *);
/* Both members fill a register, so a result passes through calls unchanged. */
typedef struct XrtChannelI64Result {
    uint64_t tag;
    int64_t value;
} XrtChannelI64Result;

/* An owned byte array is present only on Recv.Value. The wait token uses
 * the same spill and drop contract as the other blocking channel forms. */
typedef struct XrtChannelArrayU8Result { uint32_t tag; XrtManagedHeader *value; } XrtChannelArrayU8Result;
XRAY_API XrtChannelArrayU8Result xrt_native_channel_array_u8_recv_begin(XrtScheduler *, XrtManagedHeader *,
    XrtChannelI64Wait *empty, uint32_t source);
XRAY_API XrtChannelArrayU8Result xrt_native_channel_array_u8_finish(XrtChannelI64Wait *, uint32_t source);
/* Each blocking begin and finish raises a failure; its _status form leaves
 * the failure in the execution's status for a caller with a failure edge. */
XRAY_API XrtChannelArrayU8Result xrt_native_channel_array_u8_recv_begin_status(XrtScheduler *, XrtManagedHeader *,
    XrtChannelI64Wait *empty, uint32_t source);
XRAY_API XrtChannelArrayU8Result xrt_native_channel_array_u8_finish_status(XrtChannelI64Wait *, uint32_t source);

/* A successful string receive transfers one managed owner to the caller.
 * Pending string waits use the same registration and cancellation token. */
typedef struct XrtChannelStringResult { uint32_t tag; XrtManagedHeader *value; } XrtChannelStringResult;
XRAY_API XrtChannelStringResult xrt_native_channel_string_send_begin(XrtScheduler *, XrtManagedHeader *,
    XrtManagedHeader *, XrtChannelI64Wait *empty, uint32_t source);
/* A lexical cleanup landing retains the scalar reason before running guest cleanups. */
typedef enum XrtChannelSendFailureKind {
    XRT_SEND_OK, XRT_SEND_CLOSED, XRT_SEND_CANCELLED, XRT_CHANNEL_GUARD_RANGE, XRT_CHANNEL_GUARD_CLOCK
} XrtChannelSendFailureKind;
typedef struct XrtChannelSendFailure {
    XrtChannelSendFailureKind kind;
    uint32_t source;
    XrtTaskHandle cancel_scope;
} XrtChannelSendFailure;
XRAY_API bool xrt_native_channel_string_send_guard(XrtManagedHeader *sender, XrtManagedHeader *value,
    XrtChannelI64Wait *empty, XrtChannelSendFailure *failure, uint32_t source);
XRAY_API bool xrt_native_channel_string_send_guard_resume(XrtChannelI64Wait *wait, XrtTaskResult dependency,
    XrtChannelSendFailure *failure, uint32_t source);
XRAY_API bool xrt_native_channel_i64_send_guard(XrtManagedHeader *sender, int64_t value,
    XrtChannelI64Wait *empty, XrtChannelSendFailure *failure, uint32_t source);
XRAY_API bool xrt_native_channel_i64_send_guard_resume(XrtChannelI64Wait *wait, XrtTaskResult dependency,
    XrtChannelSendFailure *failure, uint32_t source);
XRAY_API bool xrt_native_channel_i64_recv_discard_guard(XrtManagedHeader *receiver,
    XrtChannelI64Wait *empty, XrtChannelSendFailure *failure, uint32_t source);
XRAY_API bool xrt_native_channel_string_recv_discard_guard(XrtManagedHeader *receiver,
    XrtChannelI64Wait *empty, XrtChannelSendFailure *failure, uint32_t source);
XRAY_API bool xrt_native_channel_string_recv_guard(XrtManagedHeader *receiver, XrtChannelI64Wait *empty,
    XrtChannelStringResult *answer, XrtChannelSendFailure *failure, uint32_t source);
XRAY_API bool xrt_native_channel_string_recv_guard_resume(XrtChannelI64Wait *wait, XrtTaskResult dependency,
    XrtChannelStringResult *answer, XrtChannelSendFailure *failure, uint32_t source);
XRAY_API bool xrt_native_channel_string_recv_timeout_guard(XrtManagedHeader *receiver, int64_t ms,
    XrtChannelI64Wait *empty, XrtChannelStringResult *answer, XrtChannelSendFailure *failure, uint32_t source);
XRAY_API bool xrt_native_channel_string_recv_timeout_guard_resume(XrtChannelI64Wait *wait, XrtTaskResult dependency,
    XrtChannelStringResult *answer, XrtChannelSendFailure *failure, uint32_t source);
XRAY_API void xrt_native_channel_send_fail(XrtChannelSendFailure failure);
XRAY_API XrtChannelStringResult xrt_native_channel_string_recv_begin(XrtScheduler *, XrtManagedHeader *,
    XrtChannelI64Wait *empty, uint32_t source);
XRAY_API XrtChannelStringResult xrt_native_channel_string_finish(XrtChannelI64Wait *, uint32_t source);
XRAY_API XrtChannelStringResult xrt_native_channel_string_send_begin_status(XrtScheduler *, XrtManagedHeader *,
    XrtManagedHeader *, XrtChannelI64Wait *empty, uint32_t source);
XRAY_API XrtChannelStringResult xrt_native_channel_string_recv_begin_status(XrtScheduler *, XrtManagedHeader *,
    XrtChannelI64Wait *empty, uint32_t source);
XRAY_API XrtChannelStringResult xrt_native_channel_string_finish_status(XrtChannelI64Wait *, uint32_t source);
XRAY_API XrtChannelStringResult xrt_native_channel_string_send_timeout_begin(XrtManagedHeader *, XrtManagedHeader *,
    int64_t ms, XrtChannelI64Wait *, uint32_t source);
XRAY_API XrtChannelStringResult xrt_native_channel_string_recv_timeout_begin(XrtManagedHeader *, int64_t ms,
    XrtChannelI64Wait *, uint32_t source);
XRAY_API XrtChannelStringResult xrt_native_channel_string_timed_finish(XrtChannelI64Wait *, uint32_t source);
/* Status forms of the timed String operations: a failure stays in the
 * execution's status for the caller to leave with. */
XRAY_API XrtChannelStringResult xrt_native_channel_string_send_timeout_begin_status(XrtManagedHeader *,
    XrtManagedHeader *, int64_t ms, XrtChannelI64Wait *, uint32_t source);
XRAY_API XrtChannelStringResult xrt_native_channel_string_recv_timeout_begin_status(XrtManagedHeader *, int64_t ms,
    XrtChannelI64Wait *, uint32_t source);
XRAY_API XrtChannelStringResult xrt_native_channel_string_timed_finish_status(XrtChannelI64Wait *, uint32_t source);
/* A begin is a cancellation checkpoint: a pending cancellation of the running
 * task is delivered before the operation is attempted. The scheduler is the
 * one xrt_native_task_scheduler returns. A zero-initialized
 * token stays empty when the operation completes inline. Otherwise it owns
 * one registration and records the step's cancellation mask. Move the token to
 * the task frame and await its borrowed ready ID before taking the result.
 * Drop it on unwind. The result has tag 0 (Sent/Value) or 3 (Recv.Closed). */
XRAY_API XrtChannelI64Result xrt_native_channel_i64_send_begin(XrtScheduler *, XrtManagedHeader *,
    int64_t value, XrtChannelI64Wait *empty, uint32_t source_id);
XRAY_API XrtChannelI64Result xrt_native_channel_i64_recv_begin(XrtScheduler *, XrtManagedHeader *,
    XrtChannelI64Wait *empty, uint32_t source_id);
XRAY_API XrtChannelI64Result xrt_native_channel_i64_finish(XrtChannelI64Wait *, uint32_t source_id);
XRAY_API XrtChannelI64Result xrt_native_channel_i64_send_begin_status(XrtScheduler *, XrtManagedHeader *,
    int64_t value, XrtChannelI64Wait *empty, uint32_t source_id);
XRAY_API XrtChannelI64Result xrt_native_channel_i64_recv_begin_status(XrtScheduler *, XrtManagedHeader *,
    XrtChannelI64Wait *empty, uint32_t source_id);
XRAY_API XrtChannelI64Result xrt_native_channel_i64_finish_status(XrtChannelI64Wait *, uint32_t source_id);
/* Resume a step parked on the token: check the dependency as the step's
 * result check would, link the parked managed frame (when *parked holds one)
 * into root, the Root it was parked from, storing its homes in the empty
 * homes, then take the result as finish does. */
XRAY_API XrtChannelI64Result xrt_native_channel_i64_resume(XrtChannelI64Wait *, XrtTaskResult dependency,
    XrtManagedRoot *root, XrtManagedFrame **parked, XrtManagedFrameLocations *homes, uint32_t source_id);
/* The same, leaving a failure in the execution's status; a failed dependency
 * also drops the wait, and the frame is linked as before. */
XRAY_API XrtChannelI64Result xrt_native_channel_i64_resume_status(XrtChannelI64Wait *, XrtTaskResult dependency,
    XrtManagedRoot *root, XrtManagedFrame **parked, XrtManagedFrameLocations *homes, uint32_t source_id);
/* A lexical scope owns an abrupt channel outcome until all its members
 * have finished. On failure the wait is empty and the body must leave. */
XRAY_API bool xrt_native_scope_string_send(XrtTaskScope *, XrtManagedHeader *, XrtManagedHeader *,
    XrtChannelI64Wait *, uint32_t source);
XRAY_API bool xrt_native_scope_string_send_resume(XrtTaskScope *, XrtChannelI64Wait *,
    XrtTaskResult dependency, uint32_t source);
XRAY_API bool xrt_native_scope_send(XrtTaskScope *, XrtManagedHeader *, int64_t,
    XrtChannelI64Wait *, uint32_t source_id);
XRAY_API bool xrt_native_scope_send_resume(XrtTaskScope *, XrtChannelI64Wait *,
    XrtTaskResult dependency, uint32_t source_id);
XRAY_API bool xrt_native_scope_close(XrtTaskScope *, XrtManagedHeader *, uint32_t source_id);
/* Timed operations report Timeout (2) or Closed (3) as regular outcomes.
 * Finish a pending timed token with timed_finish. */
XRAY_API XrtChannelI64Result xrt_native_channel_i64_send_timeout_begin(XrtManagedHeader *, int64_t value,
    int64_t milliseconds, XrtChannelI64Wait *empty, uint32_t source_id);
XRAY_API XrtChannelI64Result xrt_native_channel_i64_recv_timeout_begin(XrtManagedHeader *,
    int64_t milliseconds, XrtChannelI64Wait *empty, uint32_t source_id);
XRAY_API XrtChannelI64Result xrt_native_channel_i64_timed_finish(XrtChannelI64Wait *, uint32_t source_id);
/* Status forms of the timed i64 operations. */
XRAY_API XrtChannelI64Result xrt_native_channel_i64_send_timeout_begin_status(XrtManagedHeader *, int64_t value,
    int64_t ms, XrtChannelI64Wait *, uint32_t source_id);
XRAY_API XrtChannelI64Result xrt_native_channel_i64_recv_timeout_begin_status(XrtManagedHeader *,
    int64_t ms, XrtChannelI64Wait *, uint32_t source_id);
XRAY_API XrtChannelI64Result xrt_native_channel_i64_timed_finish_status(XrtChannelI64Wait *, uint32_t source_id);
XRAY_API void xrt_native_channel_i64_wait_drop(XrtChannelI64Wait *);
/* A stream is a receiver fed by pump tasks; the creator holds only the
 * receiver. produce moves an unstarted Iterator into one pump that sends its
 * elements into a stream of the given capacity and closes it once the
 * Iterator is exhausted. merge starts one forwarder per source receiver into
 * an unbuffered stream that closes once every source has closed. Releasing
 * every receiver cancels the pumps at their next send, which releases their
 * sources. A pump's panic is raised by the receive that reads the end of the
 * stream and counts as observed. The result goes to the frame slot. A merge
 * has at least one and at most XRT_STREAM_SOURCES sources. */
#define XRT_STREAM_SOURCES 64u
XRAY_API XrtManagedHeader *xrt_native_channel_produce_i64(int64_t capacity, XrtManagedHeader *iterator,
    uint32_t source);
XRAY_API XrtManagedHeader *xrt_native_channel_merge_i64(XrtManagedHeader *const *receivers, uint32_t count,
    uint32_t source);
/* Allocate a zeroed suspension frame. On success immediately move the token
 * into it. On failure the registration is revoked before unwinding. */
XRAY_API void *xrt_native_channel_i64_spill(size_t size, XrtChannelI64Wait *, uint32_t source_id);

/* Arms and their original indices stay in source order. A fallback wins at
 * index count. A received value is present only on a successful receive.
 * A parked token owns its selection and the original absolute deadline. */
typedef enum XrtChannelI64ArmKind {
    XRT_SELECT_I64_RECEIVE, XRT_SELECT_I64_SEND, XRT_SELECT_I64_CLOSED,
    XRT_SELECT_STRING_RECEIVE, XRT_SELECT_STRING_SEND, XRT_SELECT_STRING_CLOSED
} XrtChannelI64ArmKind;
typedef enum XrtChannelI64Fallback {
    XRT_SELECT_I64_WAIT, XRT_SELECT_I64_DEFAULT, XRT_SELECT_I64_AFTER
} XrtChannelI64Fallback;
typedef struct XrtChannelI64SelectArm {
    XrtChannelI64ArmKind kind;
    XrtManagedHeader *endpoint;
    union { int64_t value; XrtManagedHeader *text; };
} XrtChannelI64SelectArm;
/* The winning arm determines the payload. A received text is an owned reference. */
typedef struct XrtChannelI64SelectResult {
    uint32_t arm;
    bool received;
    union { int64_t value; XrtManagedHeader *text; };
} XrtChannelI64SelectResult;
typedef struct XrtChannelI64Select {
    struct XrtChannelSelection *selection;
    struct XrtChannelDeadline *deadline;
    struct XrtChannelSelectWatch *watch;
    XrtTaskHandle ready;
    uint32_t count;
} XrtChannelI64Select;
XRAY_API XrtChannelI64SelectResult xrt_native_channel_i64_select_begin(const XrtChannelI64SelectArm *,
    uint32_t count, XrtChannelI64Fallback, int64_t milliseconds, XrtChannelI64Select *empty, uint32_t source_id);
/* Large sites fill a billed table without putting it on the C stack.
 * begin_owned consumes a table from arms_new, including on a guest unwind.
 * Use arms_drop if evaluation of an input fails before begin_owned. */
XRAY_API XrtChannelI64SelectArm *xrt_native_channel_i64_select_arms_new(uint32_t count, uint32_t source_id);
XRAY_API void xrt_native_channel_i64_select_arms_drop(XrtChannelI64SelectArm *, uint32_t count);
XRAY_API XrtChannelI64SelectResult xrt_native_channel_i64_select_begin_owned(XrtChannelI64SelectArm *,
    uint32_t count, XrtChannelI64Fallback, int64_t milliseconds, XrtChannelI64Select *empty, uint32_t source_id);
/* The status forms of begin and begin_owned leave a failure pending in the
 * execution's status, as resume does, instead of raising it. */
XRAY_API XrtChannelI64SelectResult xrt_native_channel_i64_select_begin_status(const XrtChannelI64SelectArm *,
    uint32_t count, XrtChannelI64Fallback, int64_t milliseconds, XrtChannelI64Select *empty, uint32_t source_id);
XRAY_API XrtChannelI64SelectResult xrt_native_channel_i64_select_begin_owned_status(XrtChannelI64SelectArm *,
    uint32_t count, XrtChannelI64Fallback, int64_t milliseconds, XrtChannelI64Select *empty, uint32_t source_id);
/* A resumed select leaves a failure, such as a cancellation delivered at
 * the wake, pending in the execution's status for its caller. */
XRAY_API XrtChannelI64SelectResult xrt_native_channel_i64_select_resume(XrtChannelI64Select *, uint32_t source_id);
XRAY_API void xrt_native_channel_i64_select_drop(XrtChannelI64Select *);
XRAY_API void *xrt_native_channel_i64_select_spill(size_t size, XrtChannelI64Select *, uint32_t source_id);

XRAY_API int64_t xrt_native_channel_capacity(XrtManagedHeader *, uint32_t source_id);
XRAY_API bool xrt_native_channel_is_closed(XrtManagedHeader *, uint32_t source_id);
XRAY_API void xrt_native_channel_close(XrtManagedHeader *, uint32_t source_id);

#ifdef __cplusplus
}
#endif
#endif
