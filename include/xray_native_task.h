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
#include "xray_native_value_image.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifdef __cplusplus
extern "C" {
#endif

/* A task handle names one task record of the execution's scheduler. It is a
 * counted reference like that of any managed value: its holder owns one
 * count, so the record stays valid until the holder releases it, on any
 * thread and even after the execution. NULL names no task. */
typedef XrtManagedHeader *XrtTaskHandle;
/* Whether a live managed value is a task. */
XRAY_API bool xrt_native_task_matches(const XrtManagedHeader *);
struct XrtManagedFrame;
struct XrtValueImage;
/* Borrow the compiled error value and return one independently owned Error.
 * Constructing a TaskResult.Error does not signal an error on the execution. */
XRAY_API XrtManagedHeader *xrt_native_error_snapshot(const struct XrtValueImage *image,
    const uint8_t *metadata, size_t metadata_size, const void *error, size_t error_size, uint32_t source);
/* Borrow an exact nominal payload only while its erased Error remains live. */
XRAY_API const void *xrt_native_error_payload(const XrtManagedHeader *, const uint8_t *metadata,
    size_t metadata_size, size_t required_size, uint32_t source);
/* The variant ordinal of the business error a TaskResult Error field holds,
 * below the error's variant count. */
XRAY_API uint32_t xrt_native_task_error_ordinal(const XrtManagedHeader *, uint32_t variants, uint32_t source_id);
/* A failure to copy the result stays pending in the execution. */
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
XRAY_API bool xrt_native_yield_begin(XrtSleepWait *empty, uint32_t source_id);
/* Delivers a cancellation that is due, the task's own or its host's, and
 * otherwise yields only once the running step has used up its turn. */
XRAY_API bool xrt_native_checkpoint_begin(XrtSleepWait *empty, uint32_t source_id);
XRAY_API bool xrt_native_sleep_finish(XrtSleepWait *, uint32_t source_id);
XRAY_API void xrt_native_sleep_drop(XrtSleepWait *);
XRAY_API void *xrt_native_sleep_spill(size_t frame_size, XrtSleepWait *, uint32_t source_id);

typedef enum XrtTaskResultKind {
    XRT_TASK_VALUE, XRT_TASK_ERROR, XRT_TASK_CANCELLED, XRT_TASK_STRING,
    /* An Array of any element. A task whose result is neither one word nor a
     * String or an Array delivers it as the only row of one. */
    XRT_TASK_ARRAY,
    /* Internal resumable call results. A null managed field is None. */
    XRT_TASK_NET_SOCKET, XRT_TASK_NULLABLE_ARRAY_U8,
    /* Any one counted reference, which a generator yields. */
    XRT_TASK_OWNER
} XrtTaskResultKind;
static inline bool xrt_task_managed_kind(XrtTaskResultKind kind) {
    return kind == XRT_TASK_STRING || kind == XRT_TASK_ARRAY ||
        kind == XRT_TASK_NET_SOCKET || kind == XRT_TASK_NULLABLE_ARRAY_U8 || kind == XRT_TASK_OWNER;
}
struct XrtExecutionFailure;
typedef struct XrtTaskResult {
    XrtTaskResultKind kind;
    uint32_t source_id;
    /* A completing worker transfers one managed result owner to its task. Observing
     * the result borrows that owner while the task handle remains live. */
    union { int64_t value; XrtManagedHeader *string; XrtManagedHeader *managed; };
    /* When present, borrowed for the lifetime of the observed task handle. */
    const struct XrtExecutionFailure *failure;
} XrtTaskResult;

/* The wait of one native operation that can suspend. Its C function takes the
 * wait first. It answers at once and leaves the wait empty, or it stores a
 * request and what the task parks for. The task then passes every wake on and
 * parks again while the wait still names something. Afterwards it calls the
 * function once more for the answer, with the same wait and no other argument.
 * A cancellation is such a wake too: the answer reports it as the pending
 * status. */
typedef struct XrtNativeWait XrtNativeWait;
typedef struct XrtNativeWaitOps {
    /* Returns what the task parks for next, or NULL when the answer is ready. */
    XrtTaskHandle (*resume)(XrtNativeWait *, XrtTaskResult wake);
    void (*drop)(void *request);
} XrtNativeWaitOps;
struct XrtNativeWait {
    void *request;
    XrtTaskHandle ready;
    const XrtNativeWaitOps *operations;
    /* How the task parks when the operation runs code that waits: what the
     * step of that code says of its own wait. */
    bool cancel_masked, completion_only;
    uint32_t source_id;
};
XRAY_API void xrt_native_wait_resume(XrtNativeWait *, XrtTaskResult wake);
XRAY_API void xrt_native_wait_drop(XrtNativeWait *);
XRAY_API void *xrt_native_wait_spill(size_t frame_size, XrtNativeWait *, uint32_t source_id);
/* Encode an unsigned return in the scalar step payload without narrowing an
 * out-of-range value. Conversion back to uint64_t recovers the same number. */
static inline int64_t xrt_task_scalar_from_u64(uint64_t value) {
    return value <= INT64_MAX ? (int64_t)value : -1 - (int64_t)(UINT64_MAX - value);
}
/* A step result and a channel message carry any scalar as one word. A real
 * travels as its bits. */
static inline int64_t xrt_task_f64_word(double value) {
    int64_t word;
    memcpy(&word, &value, sizeof(word));
    return word;
}
static inline double xrt_task_word_f64(int64_t word) {
    double value;
    memcpy(&value, &word, sizeof(value));
    return value;
}
static inline int64_t xrt_task_f32_word(float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return (int64_t)bits;
}
static inline float xrt_task_word_f32(int64_t word) {
    uint32_t bits = (uint32_t)word;
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}
typedef struct XrtTaskScope XrtTaskScope;
/* How the body left. Only a normal exit lets its members run to their end;
 * every other one cancels them first. */
typedef enum XrtScopeExit {
    XRT_SCOPE_NORMAL,
    XRT_SCOPE_TRANSFER,      /* return, break, continue or an error of the body */
    XRT_SCOPE_PARENT_CANCEL, /* a cancellation */
    XRT_SCOPE_MEMBER_CANCEL  /* a cancellation this scope sent to a member the body awaited */
} XrtScopeExit;
/* A lexical ordinary scope owns direct members independently of their language
 * handles. Register each immediately after spawn, before dispatching any work.
 * Leave after body cleanups and local drops. Its borrowed join handle remains
 * valid until drop, and may itself park the caller. Drop on all exit paths. */
XRAY_API XrtTaskHandle xrt_native_scope_leave(XrtTaskScope *, XrtScopeExit, XrtTaskResult body, uint32_t source_id);
XRAY_API void xrt_native_scope_drop(XrtTaskScope *);
/* A run that generated code never makes: a step that has arguments starts with
 * them or goes on from the frame it saved. */
#if defined(_MSC_VER) && !defined(__clang__)
#define XRT_STEP_UNREACHABLE() __assume(0)
#elif defined(__GNUC__) || defined(__clang__)
#define XRT_STEP_UNREACHABLE() __builtin_unreachable()
#else
#define XRT_STEP_UNREACHABLE() abort()
#endif
typedef struct XrtTaskStep XrtTaskStep;
typedef XrtTaskStep (*XrtTaskResume)(void *frame, XrtTaskResult dependency);
typedef void (*XrtTaskFrameDrop)(void *frame);
/* A continuation yields its own turn without acquiring a dependency. */
#define XRT_TASK_YIELD ((XrtTaskHandle)(uintptr_t)2)
/* A generator body stands at a yield. The result of the step is the element: a
 * word, an owner that the step gives away, or, of kind XRT_TASK_ERROR, the
 * Array with the error that ended the body. Only an Iterator receives it. */
#define XRT_TASK_PRODUCED ((XrtTaskHandle)(uintptr_t)3)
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
/* The step that a call of a stored callable left for its caller, which reads
 * it only when the call says that it is pending. GCC can lose that relation
 * once it has inlined the callee, and then takes the step for unset. */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
static inline XrtTaskStep xrt_task_pending_step(const XrtTaskStep *step) {
    return *step;
}
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
/* A generated caller frame begins with this header. Its resume callback
 * receives the callee's result, including cancellation. The frame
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

/* Reserve the caller's first suspend frame before accepting a child, and
 * record the cancellation mask of the code around the scope. Opening and
 * submitting end the program when they fail, so a submission always returns
 * a live handle, which the body owns like that of any other spawn. */
XRAY_API XrtTaskScope *xrt_native_scope_open_reserved(size_t frame_size, uint32_t source_id);
/* A member of an isolated scope that fails stops no other. The scope then
 * passes on the errors of all that failed. */
XRAY_API void xrt_native_scope_isolate(XrtTaskScope *);
/* The members of a scope can throw different enums. MEMBER is the place of the
 * enum without fields that the next submission can throw in the union of all.
 * It is zero unless set. */
XRAY_API void xrt_native_scope_member_error(XrtTaskScope *, uint32_t member);
XRAY_API XrtTaskHandle xrt_native_scope_submit(XrtTaskScope *, XrtNativeTaskWorker, XrtNativeTaskStart,
    const int64_t *, uint32_t count, uint32_t source_id, const char *name, uint32_t name_length);
XRAY_API XrtTaskHandle xrt_native_scope_submit_main(XrtTaskScope *, XrtNativeTaskWorker, XrtNativeTaskStart,
    const int64_t *, uint32_t count, uint32_t source_id, const char *name, uint32_t name_length);
/* Only verified closed scalar workers may execute on another worker. */
XRAY_API XrtTaskHandle xrt_native_scope_submit_scalar(XrtTaskScope *, XrtNativeTaskWorker,
    const int64_t *, uint32_t count, uint32_t source_id, const char *name, uint32_t name_length);
/* End the scope once on the path that leaves its body and return the join
 * to wait for. Poll returns 0 with the ready result instead, and otherwise
 * hands the reserved frame to an empty *frame.
 * exit is NORMAL at the end of the body, TRANSFER on an early exit, and
 * PARENT_CANCEL while xrt_unwind_begin holds the cancellation that left the
 * body. The wait after NORMAL is an ordinary one, which a cancellation may end;
 * PARENT_CANCEL then takes the scope over. Every other wait is masked, and
 * leaving by the same exit again only returns the join. */
XRAY_API XrtTaskHandle xrt_native_scope_join_handle(XrtTaskScope *, XrtScopeExit, uint32_t source_id);
XRAY_API XrtTaskHandle xrt_native_scope_poll(XrtTaskScope *, XrtScopeExit, void **frame, XrtTaskResult *,
    uint32_t source_id);
/* After a PARENT_CANCEL join: true drops the scope, and the cancellation set
 * aside goes on outwards through xrt_unwind_end. False means that a member had
 * failed before the cancellation reached the body, so its error already was the
 * reason the scope ends. The cancellation ends here and is dropped; one that
 * was requested of the task is delivered again at its next wait. The caller
 * goes on as after any other join: finish with the result, which is that
 * member's error, without xrt_unwind_end. */
XRAY_API bool xrt_native_scope_unwinds(XrtTaskScope *);
/* Drop the scope, restore the mask of the code around it and leave the
 * result's failure pending for the caller's landing. */
XRAY_API uint8_t xrt_native_scope_finish_status(XrtTaskScope *, XrtTaskResult, uint32_t source_id);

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
/* A failed spawn returns no handle and leaves the failure pending on the execution. */
XRAY_API XrtTaskHandle xrt_native_task_spawn_status(XrtNativeTaskWorker, const int64_t *, uint32_t count,
    uint32_t source_id, const char *name, uint32_t name_length);
/* Compiler-certified leaf: only copied scalar inputs and modular arithmetic.
 * It cannot suspend, fail, access runtime state or produce managed results. */
XRAY_API XrtTaskHandle xrt_native_task_spawn_scalar_status(XrtNativeTaskWorker, const int64_t *, uint32_t count,
    uint32_t source_id, const char *name, uint32_t name_length);
XRAY_API XrtTaskHandle xrt_native_task_spawn_step_status(XrtNativeTaskStart, const int64_t *, uint32_t count,
    uint32_t source_id, const char *name, uint32_t name_length);
/* True for the root and for every task of the main domain. */
XRAY_API uint8_t xrt_native_task_is_main(void);
/* True where the program has the main thread: in the root of a program that
 * asked for it and in every task started there. Such code may start more of
 * them; the root of any other program may not. */
XRAY_API uint8_t xrt_native_task_main_domain(void);
/* True once the running task was asked to cancel or its host withdrew, also
 * while a cleanup masks the delivery. */
XRAY_API uint8_t xrt_native_task_is_cancelled(void);
/* True inside a pinned task, whose steps all run on one thread. */
XRAY_API uint8_t xrt_native_task_is_pinned(void);
XRAY_API XrtTaskHandle xrt_native_task_spawn_main_status(XrtNativeTaskWorker, const int64_t *, uint32_t count,
    uint32_t source_id, const char *name, uint32_t name_length);
XRAY_API XrtTaskHandle xrt_native_task_spawn_main_step_status(XrtNativeTaskStart, const int64_t *, uint32_t count,
    uint32_t source_id, const char *name, uint32_t name_length);
typedef enum XrtTaskArgumentKind {
    XRT_TASK_ARGUMENT_I64, XRT_TASK_ARGUMENT_SENDER_I64, XRT_TASK_ARGUMENT_RECEIVER_I64,
    XRT_TASK_ARGUMENT_SENDER_STRING, XRT_TASK_ARGUMENT_RECEIVER_STRING, XRT_TASK_ARGUMENT_STRING,
    XRT_TASK_ARGUMENT_SHARED_CLASS, XRT_TASK_ARGUMENT_ATOMIC_I64,
    XRT_TASK_ARGUMENT_ATOMIC_BOOL, XRT_TASK_ARGUMENT_NET_LISTENER, XRT_TASK_ARGUMENT_NET_CONN,
    XRT_TASK_ARGUMENT_BOOL, XRT_TASK_ARGUMENT_FUNCTION,
    XRT_TASK_ARGUMENT_MANAGED /* any other value that one block owns */
} XrtTaskArgumentKind;
typedef struct XrtTaskArgument {
    XrtTaskArgumentKind kind;
    bool moved; /* on input: the task takes this owner, not one of its own */
    union {
        int64_t scalar; struct XrtManagedHeader *endpoint; struct XrtManagedHeader *managed;
        const XrtFunction *function; /* borrowed input only */
        size_t function_offset;     /* stored snapshot relative to this argument */
    } as;
} XrtTaskArgument;
static inline const XrtFunction *xrt_task_argument_function(const XrtTaskArgument *stored) {
    return (const XrtFunction *)((const unsigned char *)stored + stored->as.function_offset);
}
/* The function leaves the record, which has nothing left to release for it. */
static inline XrtFunction xrt_task_argument_function_take(XrtTaskArgument *stored) {
    XrtFunction *held = (XrtFunction *)((unsigned char *)stored + stored->as.function_offset);
    const XrtFunction function = *held;
    held->owner = NULL;
    return function;
}
/* The worker borrows an ordered snapshot of count tagged arguments for its
 * first turn. The snapshot owns one reference for every managed argument and
 * every Task handle, including repeated handles: one it retains, or the one a
 * moved argument brings. The worker takes the owner of a parameter it adopts
 * and leaves NULL. A parked worker saves any still-live values itself. */
XRAY_API XrtTaskHandle xrt_native_scope_submit_arguments(XrtTaskScope *, XrtNativeTaskOwnedStart,
    const XrtTaskArgument *, uint32_t count, uint32_t source_id, const char *name, uint32_t name_length);
XRAY_API XrtTaskHandle xrt_native_task_spawn_arguments_status(XrtNativeTaskOwnedStart,
    const XrtTaskArgument *, uint32_t count, uint32_t source_id, const char *name, uint32_t name_length);
/* The admitted step may use its retained Atomic<i64> arguments and copied
 * scalars. It completes synchronously with a scalar result. */
XRAY_API XrtTaskHandle xrt_native_task_spawn_atomic_arguments_status(XrtNativeTaskOwnedStart,
    const XrtTaskArgument *, uint32_t count, uint32_t source_id, const char *name, uint32_t name_length);
XRAY_API XrtTaskHandle xrt_native_task_spawn_main_arguments_status(XrtNativeTaskOwnedStart,
    const XrtTaskArgument *, uint32_t count, uint32_t source_id, const char *name, uint32_t name_length);
XRAY_API XrtTaskHandle xrt_native_scope_submit_main_arguments(XrtTaskScope *, XrtNativeTaskOwnedStart,
    const XrtTaskArgument *, uint32_t count, uint32_t source_id, const char *name, uint32_t name_length);
XRAY_API void xrt_native_task_cancel(XrtTaskHandle, uint32_t source_id);
/* The task that waits for the rows of TASKS, an Array of tasks. First ends
 * like the one that finishes first, and cancels the others. All ends with the
 * first failure, or with the results in order as an Array of type ROWS. */
XRAY_API XrtTaskHandle xrt_native_task_first(XrtManagedHeader *tasks, uint32_t source_id);
XRAY_API XrtTaskHandle xrt_native_task_all(XrtManagedHeader *tasks, const struct XrtValueImage *image,
    uint32_t rows, uint32_t source_id);
/* The lookup result is borrowed until the next task-local edit; a stored result must retain it. */
XRAY_API XrtManagedHeader *xrt_native_task_local_lookup(XrtManagedHeader *key);
XRAY_API void xrt_native_task_local_push(XrtManagedHeader *key,XrtManagedHeader *box,uint32_t source);
XRAY_API void xrt_native_task_local_pop(uint32_t source);
/* Context.current() borrows the running task's chain; the Context made from
 * it retains it. A spread binds every key of a Context as one group that
 * xrt_native_task_local_pop removes. */
XRAY_API int64_t xrt_native_context_capture(void);
XRAY_API void xrt_native_context_spread(XrtManagedHeader *context,uint32_t source);
XRAY_API void xrt_native_task_release(XrtTaskHandle, uint32_t source_id);
/* Releases the handle of a finished task that nothing but the caller's own
 * wait ever named. The value the task delivered goes at once, so the
 * reference the caller took of it is the only one left. */
XRAY_API void xrt_native_task_release_delivered(XrtTaskHandle, uint32_t source_id);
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
/* Allocate a zeroed continuation in the current execution. An empty output
 * remains empty on failure so its caller can finish lexical cleanup. */
XRAY_API XrtManagedStatus xrt_native_task_frame_allocate_checked(size_t size, void **empty);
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
/* Blocks the calling thread, without suspending its task, until the body of
 * a Thread returns; the caller's processor serves other tasks meanwhile. It
 * records the body's failure in the current status, or returns a separate
 * owner for a managed result. The handle keeps its original owner across
 * repeated joins. done reports completion without observing an error. */
XRAY_API XrtTaskResult xrt_native_thread_join(XrtTaskHandle, uint32_t source_id);
XRAY_API bool xrt_native_thread_done(XrtTaskHandle, uint32_t source_id);
/* Read ready only on success and output only if ready. The outcome
 * borrows the producer's failure while the caller owns the Task. A
 * cancellable wait can also deliver the waiter's own cancellation. */
XRAY_API XrtManagedStatus xrt_native_task_probe(XrtTaskHandle, bool cancellable,
    bool *ready, XrtTaskResult *output, uint32_t source_id);
/* Consume a pending request at a language cancellation checkpoint. */
XRAY_API bool xrt_native_task_cancel_masked(void);
XRAY_API bool xrt_native_task_mask_cleanup(void);
XRAY_API void xrt_native_task_restore_cleanup_mask(bool previous);
/* A function that parks inside its cleanup leaves the mask of its caller,
 * which is saved after it. Returns the mask that the function parks with. */
XRAY_API bool xrt_native_task_park_mask(bool caller);
XRAY_API bool xrt_native_task_take_cancel(uint32_t source_id, XrtTaskResult *out);
/* An error or cancellation becomes the execution's failure;
 * a value or a business error returns zero. */
XRAY_API uint8_t xrt_native_task_checkpoint_status(uint32_t source_id);
XRAY_API uint8_t xrt_native_task_result_status(XrtTaskResult, uint32_t source_id);
/* Copies the business error of RESULT, what a finished task or scope passes on,
 * into ERROR, whose declared type METADATA describes: an enum or a union of
 * enums. The copy borrows its owners from RESULT. False when RESULT is no
 * business error. */
XRAY_API bool xrt_native_task_error_receive(XrtTaskResult result, const struct XrtValueImage *image,
    const uint8_t *metadata, size_t metadata_size, void *error, size_t error_size, uint32_t source);
/* The same for what SCOPE passes on, whose type is TYPE of IMAGE. An isolated
 * scope passes on a TaskFailures<E>, and METADATA describes E. The copy borrows
 * its owners from the scope until that ends. */
XRAY_API bool xrt_native_scope_error_receive(XrtTaskScope *scope, XrtTaskResult result, const struct XrtValueImage *image,
    uint32_t type, const uint8_t *metadata, size_t metadata_size, void *error, size_t error_size, uint32_t source);
/* The same for the business error that the snapshot OWNER of a TaskResult holds. */
XRAY_API void xrt_native_task_error_read(const XrtManagedHeader *owner, const struct XrtValueImage *image,
    const uint8_t *metadata, size_t metadata_size, void *error, size_t error_size, uint32_t source);
/* What is left of RESULT once the waiting code has received its business error:
 * a completion. Any other result stays as it is. */
XRAY_API XrtTaskResult xrt_native_task_error_taken(XrtTaskResult result);
XRAY_API XrtTaskResult xrt_native_task_drive_step(XrtTaskStep, uint32_t source_id);
/* Runs a callback for the items [begin, end) of a batch on one lane. The item
 * at offset n is start + n. A batch with results stores one row per item at
 * output; a result with owners is built in home, or at its row when home has no
 * frame. */
typedef void (*XrtNativeBatchLane)(const XrtFunction *body, XrtInlineValueHome home, uint32_t lane,
    int64_t start, uint64_t begin, uint64_t end, unsigned char *output, uint32_t source_id);
/* Runs the items from done on and returns how many have run. Fewer than count
 * mean that the caller passes a checkpoint and calls again. The items form
 * blocks in their order: the first `longer` blocks hold size + 1 items, the
 * others size, and the last one may hold fewer. One lane runs a block. */
XRAY_API int64_t xrt_native_parallel_range(int64_t start, int64_t count, int64_t workers, int64_t size,
    int64_t longer, int64_t done, XrtFunction body, XrtNativeBatchLane, uint32_t source_id);
/* How many lanes a batch with this worker count may have. */
XRAY_API int64_t xrt_native_parallel_lanes(int64_t requested);
/* Called by a program root whose entry reaches no go(main) and no function
 * that must run on the main thread: once the root first waits, another
 * worker may continue it. Without the call the root stays on the entry
 * thread. */
XRAY_API void xrt_native_task_root_unpin(void);
/* Called by a program root that did: the root is the main domain, may start
 * tasks there and never leaves the entry thread. */
XRAY_API void xrt_native_task_root_main(void);
/* Only the outermost root drives an await. On failure the execution
 * carries the original payload and source, and the result is empty. */
XRAY_API XrtTaskResult xrt_native_task_await(XrtTaskHandle, uint32_t source_id);
XRAY_API XrtTaskHandle xrt_native_task_timeout_start(XrtTaskHandle, int64_t milliseconds, uint32_t source_id,
    void *fresh_frame, XrtTaskFrameDrop drop);
/* Releases a settled wait and tells whether its time ran out. Otherwise the
 * task is done and keeps its outcome. A wait that was cancelled leaves its
 * cancellation pending in the execution's status for the caller. */
XRAY_API uint8_t xrt_native_task_timeout_finish(XrtTaskHandle, XrtTaskResult, uint32_t source_id);

#ifdef __cplusplus
}
#endif
#endif
