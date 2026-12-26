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

/* Both endpoint outputs are empty on entry. A failed construction terminates
 * before either endpoint can be published. */
XRAY_API void xrt_native_channel_new(int64_t capacity, XrtValueKind element, XrtManagedHeader **sender,
    XrtManagedHeader **receiver, uint32_t source);
/* A channel whose messages are the references that row ELEMENT of the image
 * describes. */
XRAY_API void xrt_native_channel_owner_new(int64_t capacity, const XrtValueImage *, uint32_t element,
    XrtManagedHeader **sender, XrtManagedHeader **receiver, uint32_t source);
/* What an operation answers, in the order in which the language declares the
 * variants of SendResult, TrySendResult and Recv. A send that no receiver and
 * no queue took over answers Closed or Full with its message; a blocking send
 * is never Full. */
typedef enum XrtSendAnswer { XRT_SEND_SENT, XRT_SEND_CLOSED, XRT_SEND_FULL } XrtSendAnswer;
typedef enum XrtRecvAnswer { XRT_RECV_VALUE, XRT_RECV_EMPTY, XRT_RECV_TIMEOUT, XRT_RECV_CLOSED } XrtRecvAnswer;
/* The owner forms carry one counted reference: a String, an Array, a Map or
 * any other value that is one. A send takes the reference over, and an answer
 * that carries a message or a received value hands one to the caller. The
 * nonblocking send empties the place of the reference only when it is sent. */
XRAY_API uint32_t xrt_native_channel_owner_try_send(XrtManagedHeader *, XrtManagedHeader **owned, uint32_t source);
XRAY_API uint32_t xrt_native_channel_owner_try_recv(XrtManagedHeader *, XrtManagedHeader **empty, uint32_t source);
XRAY_API uint32_t xrt_native_channel_i64_try_send(XrtManagedHeader *, int64_t value, uint32_t source_id);
XRAY_API uint32_t xrt_native_channel_i64_try_recv(XrtManagedHeader *, int64_t *value, uint32_t source_id);
typedef struct XrtChannelI64Wait {
    struct XrtChannelWait *operation;
    XrtTaskHandle ready;
    /* Cancellation mask of the step that parks on this token. */
    bool masked;
} XrtChannelI64Wait;
/* Both members fill a register, so a result passes through calls unchanged. */
typedef struct XrtChannelI64Result {
    uint64_t tag;
    int64_t value;
} XrtChannelI64Result;
/* The tag of an untimed i64 operation that left a failure in the status.
 * Any other tag means the status is still clear, so a step reads the
 * execution context only after a failure. */
#define XRT_CHANNEL_ANSWER_FAILED UINT64_C(255)

/* Each blocking begin and finish leaves a failure in the execution's status.
 * The wait token uses the same spill and drop contract as the i64 forms. */
typedef struct XrtChannelOwnerResult { uint32_t tag; XrtManagedHeader *value; } XrtChannelOwnerResult;
XRAY_API XrtChannelOwnerResult xrt_native_channel_owner_send_begin_status(XrtScheduler *, XrtManagedHeader *,
    XrtManagedHeader *owned, XrtChannelI64Wait *empty, uint32_t source);
XRAY_API XrtChannelOwnerResult xrt_native_channel_owner_recv_begin_status(XrtScheduler *, XrtManagedHeader *,
    XrtChannelI64Wait *empty, uint32_t source);
XRAY_API XrtChannelOwnerResult xrt_native_channel_owner_finish_status(XrtChannelI64Wait *, uint32_t source);
XRAY_API XrtChannelOwnerResult xrt_native_channel_owner_send_timeout_begin_status(XrtManagedHeader *,
    XrtManagedHeader *owned, int64_t ms, XrtChannelI64Wait *, uint32_t source);
XRAY_API XrtChannelOwnerResult xrt_native_channel_owner_recv_timeout_begin_status(XrtManagedHeader *, int64_t ms,
    XrtChannelI64Wait *, uint32_t source);
/* A begin is a cancellation checkpoint: a pending cancellation of the running
 * task is delivered before the operation is attempted. The scheduler is the
 * one xrt_native_task_scheduler returns. A zero-initialized
 * token stays empty when the operation completes inline. Otherwise it owns
 * one registration and records the step's cancellation mask. Move the token to
 * the task frame and await its borrowed ready ID before taking the result.
 * Drop it on unwind, which also ends the message of a send. */
XRAY_API XrtChannelI64Result xrt_native_channel_i64_send_begin_status(XrtScheduler *, XrtManagedHeader *,
    int64_t value, XrtChannelI64Wait *empty, uint32_t source_id);
XRAY_API XrtChannelI64Result xrt_native_channel_i64_recv_begin_status(XrtScheduler *, XrtManagedHeader *,
    XrtChannelI64Wait *empty, uint32_t source_id);
XRAY_API XrtChannelI64Result xrt_native_channel_i64_finish_status(XrtChannelI64Wait *, uint32_t source_id);
/* Resume a step parked on the token: check the dependency as the step's
 * result check would, link the parked managed frame (when *parked holds one)
 * into root, the Root it was parked from, storing its homes in the empty
 * homes, then take the result as finish does. A failed dependency also drops
 * the wait and leaves the failure pending after the frame is linked. */
XRAY_API XrtChannelI64Result xrt_native_channel_i64_resume_status(XrtChannelI64Wait *, XrtTaskResult dependency,
    XrtManagedRoot *root, XrtManagedFrame **parked, XrtManagedFrameLocations *homes, uint32_t source_id);
/* A timed operation whose time ran out answers Full or Timeout. Failure stays
 * pending on the execution. */
XRAY_API XrtChannelI64Result xrt_native_channel_i64_send_timeout_begin_status(XrtManagedHeader *, int64_t value,
    int64_t ms, XrtChannelI64Wait *, uint32_t source_id);
XRAY_API XrtChannelI64Result xrt_native_channel_i64_recv_timeout_begin_status(XrtManagedHeader *,
    int64_t ms, XrtChannelI64Wait *, uint32_t source_id);
XRAY_API void xrt_native_channel_i64_wait_drop(XrtChannelI64Wait *);
/* A stream is a receiver fed by pump tasks; the creator holds only the
 * receiver. produce moves an unstarted Iterator into one pump that sends its
 * elements into a stream of the given capacity and closes it once the
 * Iterator is exhausted. ELEMENT names the messages as it does for a channel;
 * the owner form takes the row of the image that describes them. merge starts
 * one forwarder per source receiver into an unbuffered stream of the messages
 * of those sources, which closes once every source has closed. Releasing
 * every receiver ends the pumps at their next send, which releases their
 * sources. The result goes to the frame slot. A merge has at least one and at
 * most XRT_STREAM_SOURCES sources. */
#define XRT_STREAM_SOURCES 64u
XRAY_API XrtManagedHeader *xrt_native_channel_produce(int64_t capacity, XrtManagedHeader *iterator,
    XrtValueKind element, uint32_t source);
XRAY_API XrtManagedHeader *xrt_native_channel_owner_produce(int64_t capacity, XrtManagedHeader *iterator,
    const XrtValueImage *, uint32_t element, uint32_t source);
XRAY_API XrtManagedHeader *xrt_native_channel_merge(XrtManagedHeader *const *receivers, uint32_t count,
    uint32_t source);
/* Allocate a zeroed suspension frame. On success immediately move the token
 * into it. On failure the registration is revoked before unwinding. */
XRAY_API void *xrt_native_channel_i64_spill(size_t size, XrtChannelI64Wait *, uint32_t source_id);

/* An I64 arm belongs to a channel of scalar words and an OWNER arm to one of
 * counted references. A send borrows its reference and shares it.
 * Arms and their original indices stay in source order. A fallback wins at
 * index count. A received value is present only on a successful receive.
 * A parked token owns its selection and the original absolute deadline. */
typedef enum XrtChannelI64ArmKind {
    XRT_SELECT_I64_RECEIVE, XRT_SELECT_I64_SEND, XRT_SELECT_I64_CLOSED,
    XRT_SELECT_OWNER_RECEIVE, XRT_SELECT_OWNER_SEND, XRT_SELECT_OWNER_CLOSED
} XrtChannelI64ArmKind;
typedef enum XrtChannelI64Fallback {
    XRT_SELECT_I64_WAIT, XRT_SELECT_I64_DEFAULT, XRT_SELECT_I64_AFTER
} XrtChannelI64Fallback;
typedef struct XrtChannelI64SelectArm {
    XrtChannelI64ArmKind kind;
    XrtManagedHeader *endpoint;
    union { int64_t value; XrtManagedHeader *owner; };
} XrtChannelI64SelectArm;
/* The winning arm determines the payload. A received reference is owned. */
typedef struct XrtChannelI64SelectResult {
    uint32_t arm;
    bool received;
    union { int64_t value; XrtManagedHeader *owner; };
} XrtChannelI64SelectResult;
typedef struct XrtChannelI64Select {
    struct XrtChannelSelection *selection;
    struct XrtChannelDeadline *deadline;
    struct XrtChannelSelectWatch *watch;
    XrtTaskHandle ready;
    uint32_t count;
} XrtChannelI64Select;
/* Large sites fill a billed table without putting it on the C stack.
 * begin_owned_status consumes the table even on a failed selection.
 * Use arms_drop if evaluation fails before that transfer. */
XRAY_API XrtChannelI64SelectArm *xrt_native_channel_i64_select_arms_new(uint32_t count, uint32_t source_id);
XRAY_API void xrt_native_channel_i64_select_arms_drop(XrtChannelI64SelectArm *, uint32_t count);
/* Begin, resume and spill leave failures pending on the execution. */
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
