/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XRAY_NATIVE_TASK_H
#define XRAY_NATIVE_TASK_H
#include "xray_native_function.h"
#include "xray_native_managed.h"
#include "xray_native_managed_root.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* A task handle names one task record of the execution's scheduler. Its
 * holder owns one reference, so the record stays valid until the holder
 * releases it; NULL names no task. */
typedef struct XrtTask *XrtTaskHandle;
enum { XRT_TASK_LOCAL_OWNER_MAX = UINT8_MAX + 1u, XRT_TASK_LOCAL_OWNER_INLINE = 2 };
/* Each occupied slot holds the actual owner of one ordinary Task handle. */
typedef struct XrtTaskLocalOwners {
    XrtTaskHandle *slots;
    uint32_t count;
} XrtTaskLocalOwners;
struct XrtManagedFrame;
XRAY_API int64_t xrt_native_panic_info_code(const XrtManagedHeader *, uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_panic_info_message(const XrtManagedHeader *, uint32_t source_id);
/* The variant ordinal of the business error a TaskResult Error field holds,
 * below the error's variant count. */
XRAY_API uint32_t xrt_native_task_error_ordinal(const XrtManagedHeader *, uint32_t variants, uint32_t source_id);
struct XrtValueImage;
/* A failure to copy the result raises; the _status form leaves it in the
 * execution's status for a caller with a failure edge. */
XRAY_API void xrt_native_task_poll_into(XrtTaskHandle, const struct XrtValueImage *,
    uint32_t optional_type, void *destination, uint32_t source_id);
XRAY_API void xrt_native_task_poll_into_status(XrtTaskHandle, const struct XrtValueImage *,
    uint32_t optional_type, void *destination, uint32_t source_id);
/* The task scheduler of the execution running on this thread. A task never
 * moves to another scheduler, so a step may keep it across suspensions and
 * pass it to the operations that park the running task. */
typedef struct XrtScheduler XrtScheduler;
XRAY_API XrtScheduler *xrt_native_task_scheduler(void);
/* A positive sleep owns its timer until finish or unwind. The generic
 * waiter exposes a promise. A suspending activation parks directly and
 * passes ready to its continuation. Zero leaves the token empty. Begin,
 * yield and finish return true when they failed, with the failure pending
 * on the running execution. */
typedef struct XrtSleepWait {
    struct XrtSleepOperation *operation;
    XrtTaskHandle ready;
} XrtSleepWait;
XRAY_API bool xrt_native_sleep_begin(int64_t milliseconds, XrtSleepWait *empty, uint32_t source_id);
XRAY_API bool xrt_native_sleep_park_begin(int64_t milliseconds, XrtSleepWait *empty, uint32_t source_id);
XRAY_API bool xrt_native_yield_begin(XrtSleepWait *empty, uint32_t source_id);
XRAY_API bool xrt_native_sleep_finish(XrtSleepWait *, uint32_t source_id);
XRAY_API void xrt_native_sleep_drop(XrtSleepWait *);
XRAY_API void *xrt_native_sleep_spill(size_t frame_size, XrtSleepWait *, uint32_t source_id);

typedef enum XrtTaskResultKind {
    XRT_TASK_VALUE, XRT_TASK_ERROR, XRT_TASK_PANIC, XRT_TASK_CANCELLED, XRT_TASK_STRING, XRT_TASK_ARRAY_I64,
    /* Internal resumable call results and the private OS capture task. */
    XRT_TASK_ARRAY_STRING, XRT_TASK_NET_SOCKET,
    /* A null managed field is None. Some owns the Array or Class. */
    XRT_TASK_NULLABLE_ARRAY_U8,
    XRT_TASK_NULLABLE_CAPTURE,
    XRT_TASK_NULLABLE_EXEC_RESULT
} XrtTaskResultKind;
static inline bool xrt_task_managed_kind(XrtTaskResultKind kind) {
    return kind == XRT_TASK_STRING || kind == XRT_TASK_ARRAY_I64 ||
        kind == XRT_TASK_ARRAY_STRING || kind == XRT_TASK_NET_SOCKET ||
        kind == XRT_TASK_NULLABLE_ARRAY_U8 || kind == XRT_TASK_NULLABLE_CAPTURE ||
        kind == XRT_TASK_NULLABLE_EXEC_RESULT;
}
struct XrtExecutionFailure;
typedef struct XrtTaskResult {
    XrtTaskResultKind kind;
    uint32_t source_id;
    /* A completing worker transfers one managed result owner to its task. Observing
     * the result borrows that owner while the task handle remains live. */
    union { int64_t value; XrtManagedHeader *string; XrtManagedHeader *managed; };
    /* Identity of the scope that issued a delivered cancellation, or NULL.
     * It is compared, never dereferenced. */
    XrtTaskHandle cancel_scope;
    /* When present, borrowed for the lifetime of the observed task handle. */
    const struct XrtExecutionFailure *failure;
} XrtTaskResult;
/* Sleep failures carry the original scalar value, clock or panic details. */
typedef struct XrtSleepFailure {
    uint32_t kind, source, code, clock, close_source;
    XrtTaskHandle scope;
    uint64_t primary, secondary;
} XrtSleepFailure;
struct XrtNativeClassField;
/* A false turn parks on sleep.ready or leaves a verified failure pending
 * for the caller's lexical cleanup. The receiver is borrowed during a turn. */
XRAY_API bool xrt_native_process_wait_checked(const struct XrtNativeClassField *, XrtSleepWait *,
    XrtTaskResult, int64_t *result, uint32_t source);
XRAY_API void xrt_native_process_wait_capture_sleep_failure(XrtSleepFailure, uint32_t source);
XRAY_API bool xrt_native_sleep_guard_begin(int64_t, XrtSleepWait *, XrtSleepFailure *, bool masked, uint32_t source);
XRAY_API bool xrt_native_sleep_guard_park_begin(int64_t, XrtSleepWait *, XrtSleepFailure *, bool masked, uint32_t source);
XRAY_API bool xrt_native_yield_guard_begin(XrtSleepWait *, XrtSleepFailure *, bool masked, uint32_t source);
XRAY_API bool xrt_native_sleep_guard_resume(XrtSleepWait *, XrtTaskResult, XrtSleepFailure *, uint32_t source);
XRAY_API void *xrt_native_sleep_guard_spill(size_t frame_size, XrtSleepWait *, XrtSleepFailure *, uint32_t source);
/* Retain every changed parameter before detaching the active homes. On failure
 * the caller still owns its original activation and can run lexical cleanups. */
struct XrtManagedRoot;
XRAY_API bool xrt_native_sleep_guard_park(XrtSleepWait *, XrtSleepFailure *, struct XrtManagedRoot *,
    struct XrtManagedFrame *active, struct XrtManagedFrame **parked, const XrtManagedFrameCapture *, size_t, uint32_t source);
/* The fail entries below record their failure on the running execution and
 * return; the caller leaves with it. */
XRAY_API void xrt_native_sleep_fail(XrtSleepFailure failure);

/* Encode an unsigned return in the scalar step payload without narrowing an
 * out-of-range value. Conversion back to uint64_t recovers the same number. */
static inline int64_t xrt_task_scalar_from_u64(uint64_t value) {
    return value <= INT64_MAX ? (int64_t)value : -1 - (int64_t)(UINT64_MAX - value);
}
typedef struct XrtTaskScope XrtTaskScope;
typedef enum XrtScopeExit {
    XRT_SCOPE_NORMAL, XRT_SCOPE_TRANSFER, XRT_SCOPE_PARENT_CANCEL, XRT_SCOPE_MEMBER_CANCEL
} XrtScopeExit;
/* A lexical ordinary scope owns direct members independently of their language
 * handles. Register each immediately after spawn, before dispatching any work.
 * Leave after body cleanups and local drops. Its borrowed join handle remains
 * valid until drop, and may itself park the caller. Drop on all exit paths. */
XRAY_API XrtTaskScope *xrt_native_scope_open(uint32_t source_id);
XRAY_API XrtTaskHandle xrt_native_scope_leave(XrtTaskScope *, XrtScopeExit, XrtTaskResult body, uint32_t source_id);
XRAY_API void xrt_native_scope_drop(XrtTaskScope *);
typedef struct XrtTaskStep XrtTaskStep;
typedef XrtTaskStep (*XrtTaskResume)(void *frame, XrtTaskResult dependency);
typedef void (*XrtTaskFrameDrop)(void *frame);
/* A continuation yields its own turn without acquiring a dependency. */
#define XRT_TASK_YIELD ((XrtTaskHandle)(uintptr_t)2)
struct XrtTaskStep {
    /* A zero wait_for completes the task with result. XRT_TASK_YIELD gives up a turn
     * without a dependency. For a wait or yield the scheduler owns the
     * continuation, and repeating the frame and destructor transfers them. */
    XrtTaskResult result;
    XrtTaskHandle wait_for;
    XrtTaskResume resume;
    void *frame;
    XrtTaskFrameDrop drop_frame;
    /* The pending operation is a cleanup or implicit join cancellation barrier. */
    bool cancel_masked;
    /* Wake on the dependency's completion. A cancellation of the waiter still
     * reaches the continuation as cancellation. */
    bool completion_only;
    /* The step left with a failure the running execution holds; nothing
     * else in the step is defined. A caller that drives the step directly
     * returns it at once, and the scheduler lands the failure. */
    bool failed;
    /* Where the step waits, for diagnostics; zero when unknown. */
    uint32_t wait_source;
};
/* A generated caller frame begins with this header. Its resume callback
 * receives the callee's result, including cancellation and panic. The frame
 * destructor releases captured owners and frees the frame. */
typedef struct XrtTaskCaller {
    struct XrtTaskCaller *next;
    XrtTaskResume resume;
    XrtTaskFrameDrop drop;
    bool cancel_masked;
} XrtTaskCaller;
typedef XrtTaskResult (*XrtNativeTaskWorker)(const int64_t *arguments, uint32_t argument_count);
typedef XrtTaskStep (*XrtNativeTaskStart)(const int64_t *arguments, uint32_t argument_count);

typedef XrtTaskStep (*XrtNativeTaskOwnedStart)(void *context);

/* Reserve the caller's first suspend frame before accepting a child. A failed
 * submission records the failure and returns 0; later submissions
 * in that block also return 0. Poll transfers the reserved frame only when
 * pending. Finish drops the scope before delivering its original failure. */
XRAY_API XrtTaskScope *xrt_native_scope_open_reserved(size_t frame_size, uint32_t source_id);
XRAY_API XrtManagedStatus xrt_native_scope_open_checked(size_t frame_size, XrtTaskScope **);
XRAY_API void xrt_native_scope_drop_unopened(XrtTaskScope *);
XRAY_API void xrt_native_scope_open_fail(XrtManagedStatus, uint32_t source_id);
/* A guarded operation transfers its first abrupt exit to the lexical group.
 * Its caller releases the live body bindings before polling the drain. */
XRAY_API bool xrt_native_scope_guard(XrtTaskScope *, void (*operation)(void *), void *context);
XRAY_API XrtTaskHandle xrt_native_scope_submit(XrtTaskScope *, XrtNativeTaskWorker, XrtNativeTaskStart,
    const int64_t *, uint32_t count, uint32_t source_id);
XRAY_API XrtTaskHandle xrt_native_scope_submit_main(XrtTaskScope *, XrtNativeTaskWorker, XrtNativeTaskStart,
    const int64_t *, uint32_t count, uint32_t source_id);
/* Only verified closed scalar workers may execute on another worker. */
XRAY_API XrtTaskHandle xrt_native_scope_submit_scalar(XrtTaskScope *, XrtNativeTaskWorker,
    const int64_t *, uint32_t count, uint32_t source_id);
XRAY_API bool xrt_native_scope_status(XrtTaskScope *, XrtManagedStatus, uint32_t source_id);
XRAY_API bool xrt_native_scope_body_failed(const XrtTaskScope *);
/* The checked scope takes a submitted Unit task's local owner. */
XRAY_API void xrt_native_scope_watch_unit(XrtTaskScope *, XrtTaskHandle);
XRAY_API XrtTaskHandle xrt_native_scope_await_unit(XrtTaskScope *, XrtTaskResult *, uint32_t source_id);
XRAY_API bool xrt_native_scope_finish_i64(XrtTaskScope *, uint32_t slot, XrtTaskResult, int64_t *, uint32_t source_id);
XRAY_API bool xrt_native_scope_finish_unit(XrtTaskScope *, XrtTaskResult, uint32_t source_id);
/* A capture uses the group's own handle until the verified destination
 * has either published its owner or transferred the original failure. */
enum { XRT_SCOPE_CAPTURE_SLOTS = 2 };
XRAY_API void xrt_native_scope_watch_capture(XrtTaskScope *, uint32_t slot, XrtTaskHandle);
XRAY_API void xrt_native_scope_watch_result(XrtTaskScope *, uint32_t slot, XrtTaskHandle);
XRAY_API XrtTaskHandle xrt_native_scope_await_capture(XrtTaskScope *, uint32_t slot, XrtTaskResult *, uint32_t source_id);
XRAY_API XrtTaskHandle xrt_native_scope_await_result(XrtTaskScope *, uint32_t slot, XrtTaskResult *, uint32_t source_id);
/* Borrow the reserved storage to protect worker formals before the first
 * member can start. The group drops these owners unless a suspension takes it. */
XRAY_API void *xrt_native_scope_reserved(XrtTaskScope *, XrtTaskFrameDrop);
XRAY_API void *xrt_native_scope_take_frame(XrtTaskScope *);
XRAY_API void xrt_native_scope_sleep_failure(XrtTaskScope *, XrtSleepFailure);
/* The pending cause moves into the group before a drain can suspend. The
 * selected failure moves back into the execution for its outer Pipe defers. */
XRAY_API bool xrt_native_scope_accept_pipe_failure(XrtTaskScope *);
XRAY_API void xrt_native_scope_capture_drained(XrtTaskScope *, uint32_t source_id);
XRAY_API void xrt_native_scope_capture_open(XrtManagedStatus, uint32_t source_id);
XRAY_API XrtTaskHandle xrt_native_scope_join_handle(XrtTaskScope *, uint32_t source_id);
XRAY_API XrtTaskHandle xrt_native_scope_poll(XrtTaskScope *, void **frame, XrtTaskResult *, uint32_t source_id);
XRAY_API void xrt_native_scope_finish(XrtTaskScope *, XrtTaskResult, uint32_t source_id);
/* Finishes as xrt_native_scope_finish, but leaves a failure pending in the
 * execution's status, which it returns, for a join that lands it. */
XRAY_API uint8_t xrt_native_scope_finish_status(XrtTaskScope *, XrtTaskResult, uint32_t source_id);
/* Finishes a drained scope; a failure stays pending in the execution. */
XRAY_API void xrt_native_scope_finish_ready(XrtTaskScope *, uint32_t source_id);
XRAY_API void xrt_native_scope_drained_fail(XrtTaskScope *, uint32_t source_id);

/* Spawn returns one owned reference. Arguments are copied at submission.
 * Every additional language owner retains and releases its own reference.
 * name is the worker's static name for diagnostics, NULL with length 0 when
 * it has none; the task carries it from submission on. The source_id of an
 * unscoped spawn may carry XRT_TASK_SITE_BACKGROUND: the task is a
 * background task, which the end of the program cancels instead of waiting
 * for, and so is every task it starts. The source_id of an ordinary spawn,
 * scoped or not, may carry XRT_TASK_SITE_PINNED: the task runs every step on
 * one thread of its own, which ends with it. An unscoped pinned spawn that
 * is not background may also carry XRT_TASK_SITE_THREAD: the task is the
 * body of a Thread, which never suspends, starts with the spawner's ContextKey
 * bindings like any task and is read only through xrt_native_thread_join and xrt_native_thread_done. */
#define XRT_TASK_SITE_BACKGROUND 0x80000000u
#define XRT_TASK_SITE_PINNED 0x40000000u
#define XRT_TASK_SITE_THREAD 0x20000000u
#define XRT_TASK_SITE_MARKS (XRT_TASK_SITE_BACKGROUND | XRT_TASK_SITE_PINNED | XRT_TASK_SITE_THREAD)
/* Every source ID is below the marks, so a location table holds fewer. */
#define XRT_TASK_SITE_LIMIT 0x20000000u
/* Every xrt_native_task_spawn* entry raises a failed spawn. Its _status
 * form instead leaves the failure in the execution's status and returns 0,
 * for generated code that tests the status itself. */
XRAY_API XrtTaskHandle xrt_native_task_spawn(XrtNativeTaskWorker, const int64_t *, uint32_t count, uint32_t source_id,
    const char *name, uint32_t name_length);
XRAY_API XrtTaskHandle xrt_native_task_spawn_status(XrtNativeTaskWorker, const int64_t *, uint32_t count,
    uint32_t source_id, const char *name, uint32_t name_length);
/* Compiler-certified leaf: only copied scalar inputs and modular arithmetic.
 * It cannot suspend, fail, access runtime state or produce managed results. */
XRAY_API XrtTaskHandle xrt_native_task_spawn_scalar(XrtNativeTaskWorker, const int64_t *, uint32_t count, uint32_t source_id,
    const char *name, uint32_t name_length);
XRAY_API XrtTaskHandle xrt_native_task_spawn_scalar_status(XrtNativeTaskWorker, const int64_t *, uint32_t count,
    uint32_t source_id, const char *name, uint32_t name_length);
XRAY_API XrtTaskHandle xrt_native_task_spawn_step(XrtNativeTaskStart, const int64_t *, uint32_t count, uint32_t source_id,
    const char *name, uint32_t name_length);
XRAY_API XrtTaskHandle xrt_native_task_spawn_step_status(XrtNativeTaskStart, const int64_t *, uint32_t count,
    uint32_t source_id, const char *name, uint32_t name_length);
/* Take ownership at the call boundary, including failure to enqueue. The start
 * callback borrows its context for the first turn. A parked continuation must
 * own any captured values it needs after that callback returns. */
XRAY_API XrtTaskHandle xrt_native_task_spawn_owned(XrtNativeTaskOwnedStart, void *context,
    XrtTaskFrameDrop, uint32_t source_id, const char *name, uint32_t name_length);
XRAY_API XrtTaskHandle xrt_native_task_spawn_owned_status(XrtNativeTaskOwnedStart, void *context,
    XrtTaskFrameDrop, uint32_t source_id, const char *name, uint32_t name_length);
/* Main-domain submissions keep the same ownership as the ordinary forms. */
XRAY_API uint8_t xrt_native_task_is_main(void);
/* True inside a pinned task, whose steps all run on one thread. */
XRAY_API uint8_t xrt_native_task_is_pinned(void);
XRAY_API XrtTaskHandle xrt_native_task_spawn_main(XrtNativeTaskWorker, const int64_t *, uint32_t count, uint32_t source_id,
    const char *name, uint32_t name_length);
XRAY_API XrtTaskHandle xrt_native_task_spawn_main_status(XrtNativeTaskWorker, const int64_t *, uint32_t count,
    uint32_t source_id, const char *name, uint32_t name_length);
XRAY_API XrtTaskHandle xrt_native_task_spawn_main_step(XrtNativeTaskStart, const int64_t *, uint32_t count, uint32_t source_id,
    const char *name, uint32_t name_length);
XRAY_API XrtTaskHandle xrt_native_task_spawn_main_step_status(XrtNativeTaskStart, const int64_t *, uint32_t count,
    uint32_t source_id, const char *name, uint32_t name_length);
XRAY_API XrtTaskHandle xrt_native_task_spawn_main_owned(XrtNativeTaskOwnedStart, void *context,
    XrtTaskFrameDrop, uint32_t source_id, const char *name, uint32_t name_length);
XRAY_API XrtTaskHandle xrt_native_task_spawn_main_owned_status(XrtNativeTaskOwnedStart, void *context,
    XrtTaskFrameDrop, uint32_t source_id, const char *name, uint32_t name_length);
/* The callback borrows a snapshot containing one retained channel endpoint
 * and one copied scalar. A suspended worker saves its own live arguments. */
typedef struct XrtTaskEndpointI64Args {
    struct XrtManagedHeader *endpoint;
    int64_t scalar;
} XrtTaskEndpointI64Args;
XRAY_API XrtTaskHandle xrt_native_task_spawn_endpoint_i64(XrtNativeTaskOwnedStart,
    const XrtTaskEndpointI64Args *borrowed, uint32_t source_id);
typedef enum XrtTaskArgumentKind {
    XRT_TASK_ARGUMENT_I64, XRT_TASK_ARGUMENT_SENDER_I64, XRT_TASK_ARGUMENT_RECEIVER_I64,
    XRT_TASK_ARGUMENT_SENDER_STRING, XRT_TASK_ARGUMENT_RECEIVER_STRING, XRT_TASK_ARGUMENT_STRING,
    XRT_TASK_ARGUMENT_PRELUDE_CLASS, XRT_TASK_ARGUMENT_ATOMIC_I64, XRT_TASK_ARGUMENT_TASK,
    XRT_TASK_ARGUMENT_ATOMIC_BOOL, XRT_TASK_ARGUMENT_NET_LISTENER, XRT_TASK_ARGUMENT_NET_CONN,
    XRT_TASK_ARGUMENT_BOOL, XRT_TASK_ARGUMENT_FUNCTION, XRT_TASK_ARGUMENT_FORWARDED_FUNCTION
} XrtTaskArgumentKind;
typedef struct XrtTaskArgument {
    XrtTaskArgumentKind kind;
    union {
        int64_t scalar; struct XrtManagedHeader *endpoint; struct XrtManagedHeader *managed; XrtTaskHandle task;
        const XrtFunction *function; /* borrowed input only */
        size_t function_offset;     /* stored snapshot relative to this argument */
    } as;
} XrtTaskArgument;
static inline const XrtFunction *xrt_task_argument_function(const XrtTaskArgument *stored) {
    return (const XrtFunction *)((const unsigned char *)stored + stored->as.function_offset);
}
/* The worker borrows an ordered snapshot of count tagged arguments for its
 * first turn. Every managed argument occurrence retains one reference, and
 * every Task handle one owner, including repeated handles. A parked worker
 * saves any still-live values itself. */
XRAY_API void xrt_native_task_drop_managed_argument(void *);
XRAY_API XrtTaskHandle xrt_native_scope_submit_endpoint(XrtTaskScope *, XrtNativeTaskOwnedStart,
    struct XrtManagedHeader *, uint32_t source_id);
XRAY_API XrtTaskHandle xrt_native_scope_submit_arguments(XrtTaskScope *, XrtNativeTaskOwnedStart,
    const XrtTaskArgument *, uint32_t count, uint32_t source_id);
XRAY_API XrtTaskHandle xrt_native_task_spawn_arguments(XrtNativeTaskOwnedStart,
    const XrtTaskArgument *, uint32_t count, uint32_t source_id, const char *name, uint32_t name_length);
XRAY_API XrtTaskHandle xrt_native_task_spawn_arguments_status(XrtNativeTaskOwnedStart,
    const XrtTaskArgument *, uint32_t count, uint32_t source_id, const char *name, uint32_t name_length);
/* The admitted step may use its retained Atomic<i64> arguments and copied
 * scalars. It completes synchronously with a scalar result. */
XRAY_API XrtTaskHandle xrt_native_task_spawn_atomic_arguments(XrtNativeTaskOwnedStart,
    const XrtTaskArgument *, uint32_t count, uint32_t source_id, const char *name, uint32_t name_length);
XRAY_API XrtTaskHandle xrt_native_task_spawn_atomic_arguments_status(XrtNativeTaskOwnedStart,
    const XrtTaskArgument *, uint32_t count, uint32_t source_id, const char *name, uint32_t name_length);
XRAY_API XrtTaskHandle xrt_native_task_spawn_main_arguments(XrtNativeTaskOwnedStart,
    const XrtTaskArgument *, uint32_t count, uint32_t source_id, const char *name, uint32_t name_length);
XRAY_API XrtTaskHandle xrt_native_task_spawn_main_arguments_status(XrtNativeTaskOwnedStart,
    const XrtTaskArgument *, uint32_t count, uint32_t source_id, const char *name, uint32_t name_length);
XRAY_API XrtTaskHandle xrt_native_scope_submit_main_endpoint(XrtTaskScope *, XrtNativeTaskOwnedStart,
    struct XrtManagedHeader *, uint32_t source_id);
XRAY_API XrtTaskHandle xrt_native_scope_submit_main_arguments(XrtTaskScope *, XrtNativeTaskOwnedStart,
    const XrtTaskArgument *, uint32_t count, uint32_t source_id);
XRAY_API void xrt_native_task_cancel(XrtTaskHandle, uint32_t source_id);
/* The lookup result is borrowed until the next task-local edit; a stored result must retain it. */
XRAY_API XrtManagedHeader *xrt_native_task_local_lookup(XrtManagedHeader *key);
XRAY_API void xrt_native_task_local_push(XrtManagedHeader *key,XrtManagedHeader *box,uint32_t source);
XRAY_API void xrt_native_task_local_pop(uint32_t source);
/* Context.current() borrows the running task's chain; the Context made from
 * it retains it. A spread binds every key of a Context as one group that
 * xrt_native_task_local_pop removes. */
XRAY_API int64_t xrt_native_context_capture(void);
XRAY_API void xrt_native_context_spread(XrtManagedHeader *context,uint32_t source);
XRAY_API void xrt_native_task_retain(XrtTaskHandle, uint32_t source_id);
XRAY_API void xrt_native_task_release(XrtTaskHandle, uint32_t source_id);
XRAY_API void xrt_native_task_unwind_release(XrtTaskHandle, uint32_t source_id);
/* Direct-call completion transfers an owner. A result observed through an
 * await or a continuation's input is borrowed and must be copied. */
/* Take moves the result's reference to the caller. Copy returns a new
 * reference, or NULL after recording a failure on the execution. */
XRAY_API XrtManagedHeader *xrt_native_task_take_managed(XrtTaskResult, XrtTaskResultKind expected, uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_task_copy_managed(XrtTaskResult, XrtTaskResultKind expected, uint32_t source_id);
/* The byte Array an ordinary resumable call produced, or NULL for None; the
 * caller stores it in its Nullable home. A borrowed result is copied. A failed
 * result is recorded on the execution and leaves the home alone. */
XRAY_API XrtManagedHeader *xrt_native_task_receive_nullable_bytes(XrtTaskResult, bool borrowed,
    uint32_t source_id);
struct XrtNativeFileResult;
/* A capture or exec result lands in the caller's staged nullable slot, which
 * remains separate from its current result. */
XRAY_API void xrt_native_task_receive_nullable_capture(XrtTaskResult, bool borrowed,
    const struct XrtValueImage *, uint32_t type, const struct XrtNativeFileResult *,
    size_t temporary_owner_offset, uint32_t source_id);
XRAY_API void xrt_native_task_receive_exec_result(XrtTaskResult, bool borrowed,
    const struct XrtValueImage *, uint32_t type, const struct XrtNativeFileResult *,
    size_t temporary_owner_offset, uint32_t source_id);
XRAY_API bool xrt_native_scope_finish_capture(XrtTaskScope *, uint32_t slot, XrtTaskResult,
    const struct XrtValueImage *, uint32_t type, const struct XrtNativeFileResult *,
    size_t temporary_owner_offset, uint32_t source_id);
/* Probe has no scheduling side effects. A pending probe preserves output.
 * Only the outermost root may drive work with await. Both entries rethrow a
 * stored execution failure with its original payload and source location. */
XRAY_API void *xrt_native_task_frame_allocate(size_t size, uint32_t source_id);
/* Allocate a zeroed continuation in the current execution. An empty output
 * remains empty on failure so its caller can finish lexical cleanup. */
XRAY_API XrtManagedStatus xrt_native_task_frame_allocate_checked(size_t size, void **empty);

typedef struct XrtTaskFrameCapture {
    XrtTaskHandle held, borrowed;
} XrtTaskFrameCapture;
typedef struct XrtTaskFrameCaptures {
    const XrtManagedFrameCapture *managed;
    size_t managed_count;
    const XrtTaskFrameCapture *tasks;
    size_t task_count;
} XrtTaskFrameCaptures;
/* Managed and Task captures acquire together before detaching a frame.
 * Failure leaves the active frame and its original capture owners in place. */
XRAY_API XrtManagedStatus xrt_native_task_park_captures(XrtManagedRoot *, XrtManagedFrame *,
    XrtManagedFrame **, const XrtTaskFrameCaptures *);
XRAY_API void xrt_native_task_frame_free(void *frame);
/* Consume the callee's pending step. Allocate the caller frame only here.
 * The caller finishes populating its captures before returning the step.
 * Failure drops the supplied callee and all of its delayed frames. */
XRAY_API XrtTaskStep xrt_native_task_spill_caller(XrtTaskStep callee, size_t frame_size,
    XrtTaskResume resume, XrtTaskFrameDrop drop, void **saved, uint32_t source_id);
/* Reserve the continuation before a callee can register a wait. The first
 * step borrows its context for the duration of this call. Only a pending
 * step publishes the frame through empty; the caller finishes populating
 * it before returning to the scheduler. Immediate return or failure frees
 * both unused reservations without running the uninitialised frame's drop. */
XRAY_API XrtTaskStep xrt_native_task_start_caller(XrtTaskStep (*start)(void *), void *context,
    size_t frame_size, XrtTaskResume resume, XrtTaskFrameDrop drop, void **empty, uint32_t source_id);
/* Keep an unpublished continuation owned by the current failure landing
 * while saving its captures. Finish immediately before returning the step. */
XRAY_API void xrt_native_task_stage_step(const XrtTaskStep *);
XRAY_API void xrt_native_task_publish_step(const XrtTaskStep *);
/* Run a verified Unit callback under the registered immutable Atomic release.
 * A pending step carries that exact owner across turns. Abrupt exit runs the
 * release after dropping the child. Ready success leaves the lexical cleanup
 * to the caller. The initial callback only borrows its context during start. */
struct XrtNativeClassField;
XRAY_API XrtTaskStep xrt_native_guarded_unit_step(XrtTaskStep (*start)(void *), void *context,
    const struct XrtNativeClassField *release, uint32_t nested, uint32_t source_id);
/* Protect the same release while reserving the caller and attach only the
 * guarded child to the chain. Caller captures still use staged publication. */
XRAY_API XrtTaskStep xrt_native_guarded_unit_start_caller(XrtTaskStep (*start)(void *), void *context,
    size_t frame_size, XrtTaskResume resume, XrtTaskFrameDrop drop, void **empty,
    const struct XrtNativeClassField *release, uint32_t nested, uint32_t source_id);
XRAY_API XrtTaskStep xrt_native_guarded_i64_start_caller(XrtTaskStep (*start)(void *), void *context,
    size_t frame_size, XrtTaskResume resume, XrtTaskFrameDrop drop, void **empty,
    const struct XrtNativeClassField *release, uint32_t nested, uint32_t source_id, bool counted);
XRAY_API bool xrt_native_task_is_ready(XrtTaskHandle, uint32_t source_id);
/* Blocks the calling thread, without suspending its task, until the body of
 * a Thread returns; the caller's processor serves other tasks meanwhile. It
 * raises the body's panic, or returns its result, which the handle keeps
 * owning. It may be called again. done reports whether the body returned
 * and, unlike a join, leaves a panic unobserved. */
XRAY_API XrtTaskResult xrt_native_thread_join(XrtTaskHandle, uint32_t source_id);
XRAY_API bool xrt_native_thread_done(XrtTaskHandle, uint32_t source_id);
/* Writes the result of a finished task without reading its failure, which
 * the caller takes with xrt_native_task_result_status. */
XRAY_API bool xrt_native_task_try_ready(XrtTaskHandle, XrtTaskResult *output, uint32_t source_id);
/* A ready outcome borrows the producer's failure while the caller owns the
 * Task. A cancelled waiter has its own outcome even if the child is pending. */
XRAY_API bool xrt_native_task_await_probe(XrtTaskHandle, XrtTaskResult *output, uint32_t source_id);
XRAY_API void xrt_native_task_await_fail(XrtTaskHandle, XrtTaskResult, uint32_t source_id);
/* Reserve the activation's temporary owner storage before a spawn. Publish
 * it to an equal vacant continuation only after saving ordinary values. */
XRAY_API void xrt_native_task_local_owners_reserve(uint32_t count, uint32_t source_id);
XRAY_API XrtTaskLocalOwners xrt_native_task_local_owners_transit(void);
XRAY_API void xrt_native_task_local_owners_publish(XrtTaskLocalOwners vacant);
XRAY_API void xrt_native_task_local_owner_store(XrtTaskLocalOwners, uint32_t slot, XrtTaskHandle);
XRAY_API XrtTaskHandle xrt_native_task_local_owner_take(XrtTaskLocalOwners, uint32_t slot);
XRAY_API void xrt_native_task_local_owners_drop(XrtTaskLocalOwners);
XRAY_API void xrt_native_task_await_complete_owned(XrtTaskHandle, XrtTaskResult, uint32_t source_id);
XRAY_API void xrt_native_task_await_complete_capture(XrtTaskHandle, XrtTaskResult, uint32_t source_id);
/* Fail with an awaited failure through a borrowed handle, which stays with its owner. */
XRAY_API void xrt_native_task_await_fail_borrowed(XrtTaskResult, uint32_t source_id);
/* Consume a pending request at a language cancellation checkpoint. */
XRAY_API bool xrt_native_task_cancel_masked(void);
XRAY_API bool xrt_native_task_mask_cleanup(void);
XRAY_API void xrt_native_task_restore_cleanup_mask(bool previous);
XRAY_API XrtTaskStep xrt_native_task_end_cleanup_call(XrtTaskStep, bool previous_mask);
XRAY_API void xrt_native_task_checkpoint(uint32_t source_id);
/* Guarded explicit cancellation first latches the issuer, runs lexical
 * cleanups under the mask, then fails with the original uncaught cancellation. */
XRAY_API bool xrt_native_task_begin_cancel_unwind(uint32_t source_id);
XRAY_API void xrt_native_task_cancel_fail(uint32_t source_id);
XRAY_API bool xrt_native_task_take_cancel(uint32_t source_id, XrtTaskResult *out);
XRAY_API void xrt_native_task_check_result(XrtTaskResult, uint32_t source_id);
/* The status forms of the two above for a landed await: a failure, panic
 * or cancellation becomes the execution's failure and its status returns;
 * a value or a business error returns zero. */
XRAY_API uint8_t xrt_native_task_checkpoint_status(uint32_t source_id);
XRAY_API uint8_t xrt_native_task_result_status(XrtTaskResult, uint32_t source_id);
XRAY_API XrtTaskResult xrt_native_task_drive_step(XrtTaskStep, uint32_t source_id);
/* Runs all indices before releasing the caller's borrowed environment. */
XRAY_API void xrt_native_parallel_range(int64_t start, int64_t count, int64_t workers,
    void (*body)(uintptr_t, int64_t), uintptr_t environment, uint32_t source_id);
/* The same, recording a failure on the execution for the caller's landing. */
XRAY_API void xrt_native_parallel_range_status(int64_t start, int64_t count, int64_t workers,
    void (*body)(uintptr_t, int64_t), uintptr_t environment, uint32_t source_id);
/* Combines one private partial per lane in ascending lane order. */
XRAY_API int64_t xrt_native_parallel_reduce_i64(int64_t start, int64_t count, int64_t workers,
    int64_t initial, int64_t (*body)(uintptr_t, int64_t), uintptr_t body_environment,
    int64_t (*combine)(uintptr_t, int64_t, int64_t), uintptr_t combine_environment, uint32_t source_id);
XRAY_API uint8_t xrt_native_parallel_reduce_u8(int64_t start, int64_t count, int64_t workers,
    uint8_t initial, uint8_t (*body)(uintptr_t, int64_t), uintptr_t body_environment,
    uint8_t (*combine)(uintptr_t, uint8_t, uint8_t), uintptr_t combine_environment, uint32_t source_id);
XRAY_API uint64_t xrt_native_parallel_reduce_u64(int64_t start, int64_t count, int64_t workers,
    uint64_t initial, uint64_t (*body)(uintptr_t, int64_t), uintptr_t body_environment,
    uint64_t (*combine)(uintptr_t, uint64_t, uint64_t), uintptr_t combine_environment, uint32_t source_id);
XRAY_API double xrt_native_parallel_reduce_f64(int64_t start, int64_t count, int64_t workers,
    double initial, double (*body)(uintptr_t, int64_t), uintptr_t body_environment,
    double (*combine)(uintptr_t, double, double), uintptr_t combine_environment, uint32_t source_id);
/* Caps a Plan constructor's lane request to the execution's active quota. */
XRAY_API int64_t xrt_native_parallel_workers(int64_t requested, uint32_t source_id);
/* Called by a program root whose entry reaches no go(main) and no function
 * that must run on the main thread: once the root first waits, another
 * worker may continue it. Without the call the root stays on the entry
 * thread. */
XRAY_API void xrt_native_task_root_unpin(void);
XRAY_API XrtTaskResult xrt_native_task_await(XrtTaskHandle, uint32_t source_id);
XRAY_API XrtTaskHandle xrt_native_task_timeout_start(XrtTaskHandle, int64_t milliseconds, uint32_t source_id,
    void *fresh_frame, XrtTaskFrameDrop drop);
enum XrtTaskTimeoutOutcome {
    XRT_TASK_TIMEOUT_VALUE, XRT_TASK_TIMEOUT_ERROR, XRT_TASK_TIMEOUT_EXPIRED
};
/* The timeout finishes leave a failure of the observed task pending in the
 * execution's status for the caller. */
XRAY_API unsigned xrt_native_task_timeout_error_finish(XrtTaskHandle, XrtTaskResult, uint32_t variants,
    uint32_t *ordinal, uint32_t source_id);
XRAY_API uint8_t xrt_native_task_timeout_unit_finish(XrtTaskHandle, XrtTaskResult, uint32_t source_id);
XRAY_API uint8_t xrt_native_task_timeout_i64_finish(XrtTaskHandle, XrtTaskResult, int64_t *value, uint32_t source_id);

#ifdef __cplusplus
}
#endif
#endif
