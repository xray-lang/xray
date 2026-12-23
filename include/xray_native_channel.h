/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XRAY_NATIVE_CHANNEL_H
#define XRAY_NATIVE_CHANNEL_H
#include <string.h>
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
/* The owner forms carry one counted reference: a String, an Array, a Map or
 * any other value that is one. A send takes the reference over whatever comes
 * of it, and a receive that completes hands one to the caller. */
XRAY_API uint32_t xrt_native_channel_owner_try_send(XrtManagedHeader *, XrtManagedHeader *owned, uint32_t source);
XRAY_API uint32_t xrt_native_channel_owner_try_recv(XrtManagedHeader *, XrtManagedHeader **empty, uint32_t source);
XRAY_API uint32_t xrt_native_channel_i64_try_send(XrtManagedHeader *, int64_t value, uint32_t source_id);
XRAY_API uint32_t xrt_native_channel_i64_try_recv(XrtManagedHeader *, int64_t *value, uint32_t source_id);
typedef struct XrtChannelI64Wait {
    struct XrtChannelWait *operation;
    XrtTaskHandle ready;
    /* Cancellation mask of the step that parks on this token. */
    bool masked;
} XrtChannelI64Wait;
/* A channel of any scalar carries words; a real travels as its bits. */
static inline int64_t xrt_channel_f64_word(double value) {
    int64_t word;
    memcpy(&word, &value, sizeof(word));
    return word;
}
static inline double xrt_channel_word_f64(int64_t word) {
    double value;
    memcpy(&value, &word, sizeof(value));
    return value;
}
static inline int64_t xrt_channel_f32_word(float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return (int64_t)bits;
}
static inline float xrt_channel_word_f32(int64_t word) {
    uint32_t bits = (uint32_t)word;
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}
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
XRAY_API XrtChannelOwnerResult xrt_native_channel_owner_timed_finish_status(XrtChannelI64Wait *, uint32_t source);
/* A begin is a cancellation checkpoint: a pending cancellation of the running
 * task is delivered before the operation is attempted. The scheduler is the
 * one xrt_native_task_scheduler returns. A zero-initialized
 * token stays empty when the operation completes inline. Otherwise it owns
 * one registration and records the step's cancellation mask. Move the token to
 * the task frame and await its borrowed ready ID before taking the result.
 * Drop it on unwind. The result has tag 0 (Sent/Value) or 3 (Recv.Closed). */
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
/* Timed operations report Timeout (2) or Closed (3) as regular outcomes.
 * Failure stays pending on the execution. */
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
