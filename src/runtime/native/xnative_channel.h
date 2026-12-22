/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XNATIVE_CHANNEL_H
#define XNATIVE_CHANNEL_H
#include "xnative_value_plan.h"
#include "xray_native_channel.h"
#include "xray_native_runtime.h"

struct XrtScheduler;

typedef struct XrtChannelTypes {
    XrtBillingOwner *billing;
    XrtManagedOps *ops;
} XrtChannelTypes;

typedef struct XrtChannelPair {
    XrtManagedHeader *sender, *receiver;
} XrtChannelPair;

typedef enum XrtChannelResult {
    XRT_CHANNEL_SENT, XRT_CHANNEL_VALUE, XRT_CHANNEL_FULL, XRT_CHANNEL_EMPTY,
    XRT_CHANNEL_CLOSED, XRT_CHANNEL_NO_RECEIVERS, XRT_CHANNEL_CANCELLED,
    XRT_CHANNEL_TIMED_OUT, XRT_CHANNEL_BAD_CLOCK
} XrtChannelResult;

/* SINGLE execution owns these values, selections and callbacks.
 * Prepare endpoint metadata once per execution. A pair owns two independent
 * managed references; ordinary managed copies/drops implement endpoint aliasing. */
XR_FUNC XrtManagedStatus xrt_channel_types_init(XrtBillingOwner *, XrtChannelTypes *empty);
XR_FUNC void xrt_channel_types_drop(XrtChannelTypes *);
/* origin is where the program makes the channel, which a deadlock report
 * names; zero when unknown. */
XR_FUNC XrtManagedStatus xrt_channel_new(const XrtChannelTypes *, XrtValuePlan *element,
    int64_t capacity, uint32_t origin, XrtChannelPair *empty);
/* Borrow the queue's actual payload plan while the endpoint is owned. */
XR_FUNC const XrtValuePlan *xrt_channel_endpoint_plan(const XrtManagedHeader *, XrtValueKind);
XR_FUNC const XrtValuePlan *xrt_channel_endpoint_string_plan(const XrtManagedHeader *, XrtValueKind);
XR_FUNC const XrtValuePlan *xrt_channel_endpoint_i64_plan(const XrtManagedHeader *, XrtValueKind);
XR_FUNC bool xrt_channel_endpoint_matches(const XrtManagedHeader *, XrtValueKind);
XR_FUNC bool xrt_channel_byte_sender_owned_by(const XrtManagedHeader *, const XrtBillingOwner *);
/* The caller has admitted the genuine String backing and keeps it live. */
XR_FUNC XrtManagedStatus xrt_channel_try_send_string(XrtManagedHeader *sender, XrtManagedHeader *string,
    XrtChannelResult *);
XR_FUNC XrtManagedStatus xrt_channel_close(XrtManagedHeader *endpoint);
/* A stream is a channel fed by pump tasks (produce, merge). It takes over
 * their handles once. A failing pump leaves its failure before it releases
 * the sender; a receive that reads the end of the stream fails with it. */
XR_FUNC XrtManagedStatus xrt_channel_stream_adopt(XrtManagedHeader *receiver, struct XrtScheduler *,
    const XrtTaskHandle *pumps, uint32_t count);
XR_FUNC void xrt_channel_stream_fail(XrtManagedHeader *sender, uint32_t pump, const struct XrtExecutionFailure *);
XR_FUNC XrtStatus xrt_channel_stream_end(XrtExec *, XrtManagedHeader *receiver, uint32_t source);
/* Records a collected stream failure on exec, or a managed failure when its
 * copy failed, and returns the status. */
XR_FUNC XrtStatus xrt_channel_stream_deliver(XrtExec *, struct XrtExecutionFailure *owned, bool copied,
    uint32_t source);
XR_FUNC XrtManagedStatus xrt_channel_is_closed(XrtManagedHeader *endpoint, bool *closed);
XR_FUNC XrtManagedStatus xrt_channel_capacity(XrtManagedHeader *endpoint, int64_t *capacity);

/* The caller has a real typed value (or empty destination) for the same
 * element plan. NO_RECEIVERS is distinct from sending on a closed sender. */
XR_FUNC XrtManagedStatus xrt_channel_try_send(XrtManagedHeader *sender,
    const XrtValuePlan *element, const void *value, XrtChannelResult *);
XR_FUNC XrtManagedStatus xrt_channel_try_recv(XrtManagedHeader *receiver,
    const XrtValuePlan *element, void *empty, XrtChannelResult *);
typedef struct XrtChannelWait XrtChannelWait;
typedef struct XrtChannelWake {
    void (*ready)(void *context);
    XrtManagedLease lease;
} XrtChannelWake;

/* Owner-domain blocking operation. A pending wait owns its endpoint and
 * message and never refers to a suspended frame. Wake runs outside queue
 * locks after terminal publication. It may resolve a scheduler promise.
 * Cancellation races delivery; exactly one terminal outcome is retained.
 * The caller owns the returned token even when completion was immediate. */
XR_FUNC XrtManagedStatus xrt_channel_wait_send(XrtManagedHeader *sender, const XrtValuePlan *,
    const void *message, XrtChannelWake, XrtChannelWait **empty);
XR_FUNC XrtManagedStatus xrt_channel_wait_recv(XrtManagedHeader *receiver, const XrtValuePlan *,
    XrtChannelWake, XrtChannelWait **empty);
XR_FUNC XrtManagedStatus xrt_channel_wait_take(XrtChannelWait *, const XrtValuePlan *,
    void *empty, bool *ready, XrtChannelResult *);
/* One owned byte-array receive in its active scheduler and billing domain.
 * A pending begin sets the private wake token. Finish consumes the token
 * and transfers one owner on Value. Unwinding drops the same wait token. */
XR_FUNC XrtManagedStatus xrt_channel_array_u8_recv_begin(XrtScheduler *, XrtManagedHeader *,
    XrtChannelI64Wait *, XrtManagedHeader **empty, XrtChannelResult *);
XR_FUNC XrtManagedStatus xrt_channel_array_u8_recv_finish(XrtChannelI64Wait *,
    XrtManagedHeader **empty, XrtChannelResult *);
/* The register VM supplies its own cancellation checkpoint before this
 * step. Resume uses the already authenticated endpoint in the wait token. */
XR_FUNC XrtChannelArrayU8Result xrt_channel_array_u8_recv_step(XrtExec *, XrtScheduler *, XrtManagedHeader *,
    XrtChannelI64Wait *, uint32_t source);
typedef enum XrtChannelDeadlineState {
    XRT_CHANNEL_DEADLINE_WAITING, XRT_CHANNEL_DEADLINE_DUE,
    XRT_CHANNEL_DEADLINE_BAD_CLOCK, XRT_CHANNEL_DEADLINE_CANCELLED
} XrtChannelDeadlineState;

/* Take the outcome of a completed held operation and recycle its waiter in
 * one pass; completion already unlinked it, so no lock is taken. Returns
 * false, changing nothing, for any other waiter or state. */
XR_FUNC bool xrt_channel_held_take(XrtChannelWait *, int64_t *value, bool *sending, XrtChannelResult *);
XR_FUNC XrtChannelStringResult xrt_channel_string_begin(XrtExec *, XrtScheduler *, XrtManagedHeader *, bool sending,
    XrtManagedHeader *, XrtChannelI64Wait *, uint32_t source);
XR_FUNC bool xrt_channel_wait_finish(XrtChannelWait *, XrtChannelResult);
XR_FUNC bool xrt_channel_wait_cancel(XrtChannelWait *);
XR_FUNC void xrt_channel_wait_drop(XrtChannelWait *);
/* Terminal semantics shared by generated C and the register VM: a send on a
 * closed transmitter panics, loss of the receiving side cancels the task. */
XR_FUNC XrtChannelI64Result xrt_channel_i64_outcome(XrtExec *, bool sending, XrtChannelResult, int64_t value, uint32_t source_id);
/* Take a parked operation's result and drop its token. A timed take reports
 * Timeout and Closed as regular outcomes. */
XR_FUNC XrtChannelI64Result xrt_channel_i64_finish_wait(XrtExec *, XrtChannelI64Wait *, bool timed, uint32_t source_id);
/* A timed operation whose try found it blocked: parks the running task, or
 * the root, on its held waiter and arms the deadline on it. Returns the
 * outcome of an attempt that completed instead, as a timed take reports it;
 * a parked operation fills the empty token and returns zero. */
XR_FUNC bool xrt_channel_timed_yield(XrtScheduler *, XrtManagedHeader *endpoint, bool sending, int64_t word,
    XrtChannelResult, XrtChannelI64Wait *empty);
XR_FUNC XrtChannelI64Result xrt_channel_i64_timed_begin(XrtExec *, XrtScheduler *, XrtManagedHeader *endpoint, bool sending,
    int64_t value, int64_t milliseconds, XrtChannelI64Wait *empty, uint32_t source_id);
XR_FUNC XrtChannelStringResult xrt_channel_string_timed_begin(XrtExec *, XrtScheduler *, XrtManagedHeader *endpoint,
    bool sending, XrtManagedHeader *value, int64_t milliseconds, XrtChannelI64Wait *empty, uint32_t source_id);
/* The native begin without its cancellation checkpoint, for the register VM,
 * which decides cancellation from its own mask before each operation. */
XR_FUNC XrtChannelI64Result xrt_channel_i64_begin(XrtExec *, XrtManagedHeader *endpoint, bool sending, int64_t value,
    XrtChannelI64Wait *empty, uint32_t source_id);

typedef enum XrtChannelArmKind {
    XRT_CHANNEL_ARM_RECEIVE, XRT_CHANNEL_ARM_SEND, XRT_CHANNEL_ARM_CLOSED
} XrtChannelArmKind;

typedef struct XrtChannelArm {
    XrtChannelArmKind kind;
    XrtManagedHeader *endpoint;
    const XrtValuePlan *element;
    const void *message;
} XrtChannelArm;
typedef struct XrtChannelSelection XrtChannelSelection;
typedef enum XrtChannelChoice {
    XRT_CHANNEL_PENDING, XRT_CHANNEL_REROLL, XRT_CHANNEL_SELECTED, XRT_CHANNEL_DEFAULT,
    XRT_CHANNEL_TIMEOUT, XRT_CHANNEL_IMPOSSIBLE, XRT_CHANNEL_CLOCK_FAILED, XRT_CHANNEL_STOPPED
} XrtChannelChoice;
typedef enum XrtChannelFallback {
    XRT_CHANNEL_WAIT, XRT_CHANNEL_OTHERWISE, XRT_CHANNEL_AFTER
} XrtChannelFallback;
typedef struct XrtChannelWinner {
    XrtChannelChoice choice;
    uint32_t arm;
    XrtChannelResult result;
} XrtChannelWinner;

/* Preparation owns the endpoints and send messages. Polling takes a joint
 * snapshot and commits at most one arm. Entropy must be uniform; REROLL
 * requests another draw. The timer owner supplies due against its deadline.
 * The selecting task serializes poll, deadline, watch registration and take.
 * A received value remains owned until take or selection drop. */
XR_FUNC XrtManagedStatus xrt_channel_select_new(XrtBillingOwner *, const XrtChannelArm *,
    uint32_t count, XrtChannelFallback, XrtChannelSelection **empty);
XR_FUNC XrtManagedStatus xrt_channel_select_poll(XrtChannelSelection *, uint64_t entropy,
    bool due, XrtChannelWinner *);
XR_FUNC XrtManagedStatus xrt_channel_select_deadline(XrtChannelSelection *, uint64_t entropy,
    XrtChannelDeadlineState timer_state, XrtChannelWinner *);
XR_FUNC XrtManagedStatus xrt_channel_select_take(XrtChannelSelection *, const XrtValuePlan *, void *empty);
XR_FUNC XrtManagedStatus xrt_channel_select_outcome(XrtChannelSelection *,
    XrtChannelWinner, XrtChannelArmKind *, XrtChannelI64SelectResult *received);
/* A closed arm that fires on a stream has read its end: it collects a
 * failed pump's failure into empty as a receive would, and *copied tells
 * whether the copy succeeded. */
XR_FUNC bool xrt_channel_select_stream_failure(XrtChannelSelection *, XrtChannelWinner,
    struct XrtExecutionFailure *empty, bool *copied);
XR_FUNC void xrt_channel_select_drop(XrtChannelSelection *);

/* Register a one-shot wake after a pending poll. All queues are checked
 * together with registration, so a producer arriving between poll and park
 * cannot be lost. On an unbuffered channel, send and receive arms offer
 * a rendezvous to ordinary peers or another selection. Matching one offer
 * commits both participants and invalidates its siblings; a selection
 * cannot rendezvous with itself. The owner polls again after the wake to
 * receive the winning tag.
 * Dropping the watch revokes its registrations. A ready callback claimed
 * before revocation can run after drop returns and holds the wake lease. */
typedef struct XrtChannelSelectWatch XrtChannelSelectWatch;
XR_FUNC XrtManagedStatus xrt_channel_select_watch(XrtChannelSelection *, XrtChannelWake,
    XrtChannelSelectWatch **empty);
XR_FUNC void xrt_channel_select_watch_drop(XrtChannelSelectWatch *);

/* A select's deadline: one timer, armed without the scheduler lock and kept
 * across every wait of that select. The public facade arms positive delays
 * only when the initial readiness probe cannot commit an arm. Its notification
 * records the outcome and wakes the watch waiting at that moment. Polling
 * through it refreshes the timer first, and a decided poll stops it. */
typedef struct XrtChannelDeadline XrtChannelDeadline;
XR_FUNC XrtManagedStatus xrt_channel_deadline_new(XrtScheduler *, int64_t milliseconds,
    XrtChannelDeadline **empty);
XR_FUNC void xrt_channel_deadline_drop(XrtChannelDeadline *);
XR_FUNC XrtManagedStatus xrt_channel_select_poll_until(XrtChannelSelection *, XrtChannelDeadline *,
    uint64_t entropy, XrtChannelWinner *);
/* The running task, or the root, waits for a pending selection on its own
 * wakeup, with no scheduler record: the watch unparks it when an arm may be
 * ready, when the deadline falls due, or when a cancellation revokes the
 * wait before a peer committed an arm. The caller's step returns
 * XRT_TASK_PARKED and polls again when it resumes. The watch's blocks come
 * from the scheduler's processor caches. */
/* Counts a select that was decided without waiting. Returns true, with the
 * winner kept in the selection and the running task's wakeup already due,
 * when the budget ran out; the step then parks and resumes to the winner. */
XR_FUNC bool xrt_channel_select_yield(XrtScheduler *, XrtChannelSelection *, XrtChannelWinner);
XR_FUNC XrtChannelWinner xrt_channel_select_decided(const XrtChannelSelection *);
XR_FUNC XrtManagedStatus xrt_channel_select_park(XrtScheduler *, XrtChannelSelection *,
    XrtChannelDeadline *, XrtChannelSelectWatch **empty);
/* Once its watch is dropped: whether a peer committed an arm while the
 * selection waited. Such an arm is a delivery the next poll must report;
 * otherwise the wake only said an arm may be ready. */
XR_FUNC bool xrt_channel_select_committed(XrtChannelSelection *);
#endif
