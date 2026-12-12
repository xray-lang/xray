/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_execution.h - Synchronous termination with preowned failure storage
 *
 * KEY CONCEPT:
 *   The caller prepares its mutable execution, failure slot and location
 *   reference before guest effects. Ending execution allocates nothing.
 */
#ifndef XNATIVE_EXECUTION_H
#define XNATIVE_EXECUTION_H
#include "base/xchecks.h"
#include "xnative_locations.h"
#include "xnative_host_temp.h"
#include "xnative_host_links.h"
#include "os/os_native_output.h"
#include "xnative_value.h"
#include "xnative_managed.h"
#include "xray_native_map.h"
#include "xnative_test_session.h"

/* Native configuration observes the same process environment as guest I/O.
 * Release the independently owned setting through this paired interface. */
XR_FUNC char *xrt_environment_setting_read(const char *name);
XR_FUNC void xrt_environment_setting_release(char *setting);

typedef enum XrtOutputOperation { XRT_OUTPUT_FLUSH, XRT_OUTPUT_WRITE } XrtOutputOperation;
typedef struct XrtOutputFailure {
    XrtIoResult io;
    XrtOutputOperation operation;
    uint32_t source_id;
} XrtOutputFailure;

typedef struct XrtArithmeticPanic {
    uint32_t code, source_id;
    const char *static_message; /* Process-lifetime text, or the default for code. */
} XrtArithmeticPanic;

typedef enum XrtHostClockReason {
    XRT_CLOCK_READ_FAILED, XRT_CLOCK_OUT_OF_RANGE
} XrtHostClockReason;
typedef struct XrtHostClockFailure {
    uint32_t kind, source_id; // Kinds 1..3 read clocks; kind 4 queries a UTC offset.
    XrtHostClockReason reason;
} XrtHostClockFailure;

typedef enum XrtExecutionFailureKind {
    XRT_FAILURE_OUTPUT,
    XRT_FAILURE_TYPED_PANIC,
    XRT_FAILURE_HOST_CLOCK,
    XRT_FAILURE_VALUE,
    XRT_FAILURE_NULL_UNWRAP,
    XRT_FAILURE_MESSAGE_PANIC,
    XRT_FAILURE_TRY_ASSERT,
    XRT_FAILURE_UNCAUGHT_ERROR,
    XRT_FAILURE_TEMP,
    XRT_FAILURE_DEADLOCK,
    XRT_FAILURE_TEST_TIMEOUT,
    XRT_FAILURE_CLEANUP_DOUBLE
} XrtExecutionFailureKind;

typedef struct XrtTempFailure {
    XrtHostTempResult result;
    uint32_t source_id;
    XrtHostTempRetry *owner;
} XrtTempFailure;

typedef struct XrtErrorSnapshot XrtErrorSnapshot;
typedef XrtErrorSnapshot XrtTryAssertFailure;
struct XrtValuePlan;
struct XrtValueImage;
typedef struct XrtErrorClassPlans {
    const void *context;
    XrtManagedStatus (*read)(const void *, uint32_t, const struct XrtValuePlan **);
} XrtErrorClassPlans;
/* A nonzero source reports a try assertion. The class plan reader is
 * borrowed synchronously from the executing product. */
XR_FUNC XrtStatus xrt_fail_typed_error(XrtExec *, const struct XrtValueImage *,
    const uint8_t *metadata, size_t metadata_size, const void *error, size_t error_size,
    uint32_t source, const XrtErrorClassPlans *);
XR_FUNC XR_NORET void xrt_execution_typed_error(const struct XrtValueImage *,
    const uint8_t *metadata, size_t metadata_size, const void *error, size_t error_size,
    uint32_t source, const XrtErrorClassPlans *);
XR_FUNC void xrt_execution_replaced_error_enter(const struct XrtValueImage *,
    const uint8_t *metadata, size_t metadata_size, const void *error, size_t error_size, const XrtErrorClassPlans *);
XR_FUNC XrtStatus xrt_fail_replace_typed_error(XrtExec *, const struct XrtValueImage *,
    const uint8_t *metadata, size_t metadata_size, const void *error, size_t error_size, const XrtErrorClassPlans *);
typedef struct XrtValueFailure {
    XrXirValueStatus status;
    uint32_t source_id;
    uint32_t directory_close_source_id;
    struct XrtTask *cancel_scope;
    uint64_t directory_primary, directory_secondary;
} XrtValueFailure;
/* What a listed task was doing: waiting in one of the first six ways, queued
 * to run, running guest code, or inside a foreign call. A deadlock lists
 * waits only. */
typedef enum XrtTaskWait {
    XRT_WAIT_PARKED, XRT_WAIT_AWAIT, XRT_WAIT_EVENT,
    XRT_WAIT_SEND, XRT_WAIT_RECEIVE, XRT_WAIT_SELECT,
    XRT_WAIT_READY, XRT_WAIT_RUNNING, XRT_WAIT_CALLING
} XrtTaskWait;
#define XRT_TASK_ROWS 16u
#define XRT_TASK_ROW_NAME 48u
typedef struct XrtTaskRow {
    /* NULL for the top-level code, which has no task number either. */
    const XrtSourceLocation *start;
    /* Where it waits or calls, and where the channel it waits on was made;
     * NULL when unknown. */
    const XrtSourceLocation *at, *object;
    /* The foreign call's name, for XRT_WAIT_CALLING. */
    const char *operation;
    uint32_t id, awaiting;
    XrtTaskWait wait;
    bool top_level;
    uint8_t name_length;
    char name[XRT_TASK_ROW_NAME];
} XrtTaskRow;
/* Every task left waits and nothing can wake any of them: no task runs or
 * is queued, no timer is pending and no foreign call is in flight. The
 * entry thread takes it under the scheduler lock when it finds the
 * execution still. The top-level code comes first, then the lowest task
 * numbers. Locations borrow the execution's source map. */
typedef struct XrtDeadlockReport {
    /* The top-level code had ended and only tasks were left. */
    bool ended;
    uint32_t waiting, listed;
    XrtTaskRow tasks[XRT_TASK_ROWS];
} XrtDeadlockReport;
/* The tasks that keep a program running after its top-level code ended,
 * taken on an interrupt or once the program has waited after_ms for them.
 * cancelled: the end of the program already cancelled them, which leaves
 * the background tasks. Rows come lowest task number first. */
typedef struct XrtAliveReport {
    bool interrupted, cancelled;
    uint32_t after_ms, alive, listed;
    XrtTaskRow tasks[XRT_TASK_ROWS];
} XrtAliveReport;
typedef union XrtExecutionFailureDetail {
    XrtOutputFailure output;
    XrtArithmeticPanic panic;
    XrtHostClockFailure clock;
    XrtValueFailure value;
    struct { uint32_t code, source_id; XrtManagedHeader *message; } message;
    XrtTryAssertFailure *assertion;
    XrtErrorSnapshot *error;
    XrtDeadlockReport *deadlock;
    uint32_t test_timeout_source;
} XrtExecutionFailureDetail;

typedef struct XrtExecutionFailure {
    /* Present for XRT_FAILURE_TEMP: the leaf that could not roll back. */
    uint32_t temp_source;
    XrtExecutionFailureKind kind;
    XrtExecutionFailureDetail detail;
    /* A panic raised while propagating an Error owns its displaced value. */
    XrtErrorSnapshot *replaced;
    /* A double fault keeps the original kind with detail above. It takes the
     * cleanup cause inline, even when both failures are out of memory. */
    XrtExecutionFailureKind original_kind;
    struct {
        uint32_t temp_source;
        XrtExecutionFailureKind kind;
        XrtExecutionFailureDetail detail;
        XrtErrorSnapshot *replaced;
    } cleanup;
} XrtExecutionFailure;
/* The language status a failure record carries: panics are catchable,
 * cancellation unwinds, and physical, host and boundary failures are fatal. */
XR_FUNC XrtStatus xrt_failure_status(const XrtExecutionFailure *);
/* Move a failure into the context's record and set its status. The context
 * holds no pending failure. Cold, allocates nothing and never jumps. A panic
 * in a context outside every recovery boundary does not return: it is
 * reported where it happens and the process ends. */
XR_FUNC XrtStatus xrt_fail_publish(XrtExec *, XrtExecutionFailure owned);
XR_FUNC XrtStatus xrt_fail_value(XrtExec *, XrtValueFailure);
static inline XrtStatus xrt_fail_status(XrtExec *exec, XrXirValueStatus status, uint32_t source_id) {
    return xrt_fail_value(exec, (XrtValueFailure){.status=status,.source_id=source_id});
}
/* Transitional: a caller that cannot yet return the status leaves to the
 * landing pad of the context, which already holds the record. Value roots
 * also serve hosts with no execution; recording a failure there stops the
 * process, so an absent context has nothing to leave with. */
XR_FUNC XR_NORET void xrt_exec_raise(XrtExec *);
static inline void xrt_exec_bridge(XrtExec *exec) {
    if (XR_UNLIKELY(exec && exec->status != XRT_STATUS_OK)) xrt_exec_raise(exec);
}
XR_FUNC XR_NORET void xrt_value_failure_publish(XrtValueFailure);
/* A message failure owns one fixed String and a typed error owns its
 * snapshot independently of execution retirement. Clear the owner before
 * drop callbacks. A receiver must drop or transfer it before reusing failure. */
XR_FUNC void xrt_execution_failure_drop(XrtExecutionFailure *);
XR_FUNC bool xrt_execution_failure_copy(const XrtExecutionFailure *, XrtExecutionFailure *empty);
/* Move the context's pending failure into empty and clear its status, for a
 * receiver that replaces or handles it. */
XR_FUNC void xrt_exec_take(XrtExec *, XrtExecutionFailure *empty);
/* Move an owned failure, such as a child task's, into the context's record. */
XR_FUNC XrtStatus xrt_fail_rethrow_take(XrtExec *, XrtExecutionFailure *owned);
XR_FUNC XR_NORET void xrt_execution_rethrow_take(XrtExecutionFailure *owned);
/* A completed batch transfers any worker failure to the submitting
 * execution. Only a successful batch can publish its result. */
XR_FUNC bool xrt_execution_batch_end(XrtManagedStatus status, XrtExecutionFailure *failure, uint32_t source);
XR_FUNC XR_NORET void xrt_execution_cleanup_rethrow_take(XrtExecutionFailure *original, XrtExecutionFailure *cleanup);
XR_FUNC void xrt_execution_pipe_cleanup_failure(XrXirValueStatus, uint32_t source_id);
XR_FUNC bool xrt_execution_take_pipe_failure(XrtExecutionFailure *);
static inline bool xrt_execution_failure_is_fatal(const XrtExecutionFailure *failure) {
    return failure->kind == XRT_FAILURE_CLEANUP_DOUBLE || failure->kind == XRT_FAILURE_TEMP;
}
/* Task-local landing pad. It shares the current execution's values and source
 * map; its recovery target expires when this synchronous step returns. */
/* The root of the current run names a caller-owned value it may write
 * into. Once every task has finished, the runner replaces each immortal
 * object of this execution reachable from it with an ordinary copy. */
XR_FUNC void xrt_execution_guard_input(struct XrtManagedHeader **owned);
struct XrtValuePlan;
/* A successful exact JSON landing fills the retained plan and its bytes. */
XR_FUNC void xrt_execution_guard_json_result(struct XrtValuePlan **plan, void *value);
XR_FUNC bool xrt_execution_task_guard(XrtSynchronousRoot, void *context, XrtExecutionFailure *failure);
/* Runs code whose failures an interpreter lands itself. A failure returns
 * false with the current execution still holding it and every other part of
 * its state, recovery count and unwinds included, as the code left it. */
XR_FUNC bool xrt_execution_recover(XrtSynchronousRoot, void *context);
/* Borrow the caller's current frame chain across one guarded synchronous call.
 * A failed call retires only its child frames. The value root and caller
 * frames stay owned by the caller until the boundary has been finished. */
typedef struct XrtExecutionFrameBoundary {
    XrtValueRoot *values;
    XrtManagedRoot *root;
    XrtManagedFrame *frame;
} XrtExecutionFrameBoundary;
XR_FUNC XrtExecutionFrameBoundary xrt_execution_frame_boundary(XrtValueRoot *);
XR_FUNC void xrt_execution_finish_frames(XrtExecutionFrameBoundary, bool completed);
/* Bind the worker's managed values for one dispatch turn. On return or panic
 * the previous binding is restored and the worker keeps its values for resume. */
XR_FUNC bool xrt_execution_task_step(XrtValueRoot *, XrtSynchronousRoot, void *, XrtExecutionFailure *);
/* Absorb a failure that reached xrt_execution_loop and return true, or return
 * false to send it on to the enclosing execution. */
typedef bool (*XrtExecutionCaught)(void *context, XrtExecutionFailure *failure);
/* Runs on the panicking thread after a panic outside every recovery boundary
 * has been reported, just before the process ends. The current context and
 * the contexts later bound inside it on this thread keep it. */
typedef void (*XrtFatalObserver)(void *context, const XrtExecutionFailure *failure);
XR_FUNC void xrt_execution_observe_fatal(XrtFatalObserver observer, void *context);
/* One landing pad for a loop of steps, so no step pays for its own. A failure
 * lands in failure and goes to caught, which runs under the same pad. When it
 * is absorbed, body runs again and resumes from the progress it keeps in
 * context; otherwise it returns with the failure pending on the enclosing
 * execution. The cancel mask is
 * restored on every landing and when body returns. */
XR_FUNC void xrt_execution_loop(XrtSynchronousRoot body, XrtExecutionCaught caught, void *context,
    XrtExecutionFailure *failure);
XR_FUNC bool xrt_temp_failure_take(XrtTempFailure *received, XrtTempFailure *empty);
/* Report a typed panic with optional process-lifetime text, without allocation. */
XR_FUNC XrtStatus xrt_fail_static(XrtExec *, uint32_t code, const char *message, uint32_t source_id);
XR_FUNC XR_NORET void xrt_static_panic(uint32_t code, const char *message, uint32_t source_id);
/* Consume an independently owned fixed String, publish it to preowned failure
 * storage, then leave the active execution. Duplicate-key code 434 and
 * assertion code 445 are admitted. Transfer allocates and looks up no owner. */
XR_FUNC XrtStatus xrt_fail_message_take(XrtExec *, XrtManagedHeader **owned, uint32_t code, uint32_t source_id);
XR_FUNC XR_NORET void xrt_message_panic_take(XrtManagedHeader **owned, uint32_t code, uint32_t source_id);

typedef enum XrtExecutionStatus {
    XRT_EXECUTION_COMPLETED,
    XRT_EXECUTION_FAILURE,
    XRT_EXECUTION_INVALID
} XrtExecutionStatus;

// All inputs are borrowed through this active synchronous C call only. The
// caller holds a location reference and owns failure/context, including the
// sole mutable VM stack. INVALID invokes no guest. COMPLETED and INVALID
// preserve every byte of failure. COMPLETED means the root ran and retired normally;
// it does not reinterpret VM statuses.
// FAILURE writes tagged captured facts only. The previous binding/target is
// restored on either return. No target crosses yield, thread handoff or FFI.
// The local wrapper cannot borrow metadata owners that could outlive the call.
XR_FUNC XrtExecutionStatus xrt_run_embedded(const XrtLocationOwner *locations,
    XrtExecutionFailure *failure, XrtSynchronousRoot root, void *context);
/* An outer owner is either empty or contains constructor-produced cold billing
 * setup only. An active ancestor's owner cannot be reused by a nested execution.
 * Both successful and failed execution drain the supplied outer owner. If a
 * close fails, the first execution failure is preserved. Any remaining
 * handle stays in the owner for close-only retry via xrt_value_root_drain. */
XR_FUNC XrtExecutionStatus xrt_run_embedded_owned(const XrtLocationOwner *locations,
    XrtExecutionFailure *failure, XrtSynchronousRoot root, void *context, XrtValueRoot *strings);
/* A process entry can exit on blocking thread exhaustion. The optional
 * temporary receiver and ordinary failure outcomes use the embedded boundary. */
XR_FUNC XrtExecutionStatus xrt_run_process_owned(const XrtLocationOwner *, XrtExecutionFailure *,
    XrtSynchronousRoot, void *context, XrtValueRoot *, XrtTempFailure *receiver);
/* The host owns a stable descriptor and live context for the synchronous
 * call. The callback observes the request through that context. Neither the
 * Root nor a pending close retains the descriptor or the context. */
typedef struct XrtHostExecutionControl {
    bool (*current)(void *context);
    void *context;
} XrtHostExecutionControl;
XR_FUNC XrtExecutionStatus xrt_run_embedded_owned_controlled(const XrtLocationOwner *, XrtExecutionFailure *,
    XrtSynchronousRoot, void *context, XrtValueRoot *, const XrtHostExecutionControl *);
/* A leaf borrows only the current execution's control, when one was supplied. */
XR_FUNC const XrtHostExecutionControl *xrt_execution_host_control(void);
/* The scheduler owns host resources shared by its tasks. A private
 * activation may rebind values without changing that execution owner. */
XR_FUNC XrtValueRoot *xrt_execution_resource_root(uint32_t source_id);
/* The closer is borrowed through the one drain at execution exit. */
XR_FUNC XrtExecutionStatus xrt_run_embedded_owned_with_metadata_close(const XrtLocationOwner *, XrtExecutionFailure *,
    XrtSynchronousRoot, void *context, XrtValueRoot *, XrtMetadataCloser);

typedef XrtExecutionStatus (*XrtTestSessionStep)(void *, XrtModuleLayout *, XrtModuleState *, bool);
/* The backend keeps its immutable code and borrowed image alive through owner
 * retirement. Each step owns a fresh execution scope. An initialization
 * failure makes every subsequent run invalid without reentering the guest. */
XR_FUNC XrtManagedStatus xrt_test_session_create(const XrtModuleLayoutSpec *, XrtManagedLease,
    bool track_live_values, XrtTestSession **);
/* The State's billing owner anchors an enabled domain through every action. */
XR_FUNC const XrtBillingOwner *xrt_test_session_monitoring_billing(const XrtTestSession *);
XR_FUNC XrtExecutionStatus xrt_test_session_run(XrtTestSession *, XrtTestSessionStep, void *);
XR_FUNC bool xrt_test_session_active(const XrtTestSession *);
/* Failed close keeps the owner live for a close-only retry. */
XR_FUNC XrOsIoStatus xrt_test_session_free(XrtTestSession **);
/* A generated file descriptor is immutable and lives through retirement.
 * Failure storage is empty on entry; a failure can be retained independently. */
XR_FUNC XrtManagedStatus xrt_test_session_create_native(const XrtNativeTestFile *, XrtTestSession **);
XR_FUNC XrtManagedStatus xrt_test_session_create_native_with_metadata_close(const XrtNativeTestFile *,
    XrtMetadataCloser, XrtTestSession **);
XR_FUNC XrtLocationOwner *xrt_test_session_locations(const XrtTestSession *);
XR_FUNC XrtExecutionStatus xrt_test_session_run_native(XrtTestSession *, uint32_t action,
    XrtExecutionFailure *);
typedef enum XrtNativeTestActionStage {
    XRT_NATIVE_TEST_REJECTED, XRT_NATIVE_TEST_INITIALIZATION, XRT_NATIVE_TEST_PREPARE, XRT_NATIVE_TEST_INVOKE
} XrtNativeTestActionStage;
XR_FUNC XrtExecutionStatus xrt_test_session_run_native_detailed(XrtTestSession *, uint32_t action,
    XrtExecutionFailure *, XrtNativeTestActionStage *);
/* Borrow control only for this action's execution, after module initialization. */
XR_FUNC XrtExecutionStatus xrt_test_session_run_native_controlled(XrtTestSession *, uint32_t action,
    const XrtHostExecutionControl *, XrtExecutionFailure *);
/* The host probe observes the active Root after the action ends and before
 * its sole drain. It returns normally and is never called for a close retry. */
typedef struct XrtTestRetirementHook {
    XrtSynchronousRoot retiring;
    void *context;
} XrtTestRetirementHook;
typedef struct XrtTestActionBudget {
    uint32_t milliseconds, source_id;
} XrtTestActionBudget;
/* A nonzero budget applies to the action between entry and ordinary return.
 * This private entry has no deadline wakeup for a suspended continuation. */
XR_FUNC XrtExecutionStatus xrt_run_embedded_test_action(const XrtLocationOwner *, XrtExecutionFailure *,
    XrtSynchronousRoot, void *context, XrtValueRoot *, XrtMetadataCloser,
    const XrtTestRetirementHook *, const XrtHostExecutionControl *, XrtTestActionBudget);
XR_FUNC XrtExecutionStatus xrt_test_session_run_native_with_retirement_hook(XrtTestSession *, uint32_t,
    const XrtTestRetirementHook *, XrtExecutionFailure *);
/* The initialized receiver is separate from ordinary failure storage. It must
 * be empty and may not be shared with an active ancestor. A temporary effect
 * can never attach an owner to the ordinary failure, which is reusable after
 * observing the error. No installed startup entry enables this effect. */
XR_FUNC XrtExecutionStatus xrt_run_embedded_receiving_temp(const XrtLocationOwner *,
    XrtExecutionFailure *, XrtSynchronousRoot, void *context, XrtValueRoot *, XrtTempFailure *receiver);
/* The receiving binding is required before any host effect. If rollback stays
 * pending, the actual owner moves into the context's failure record. A
 * path names the File-like class that receives a path result. */
XR_FUNC XrtHostTempResult xrt_execution_temp_result(XrtExec *,
    const XrtManagedHeader *root, bool directory, const XrtBoundClass *path, bool (*current)(void *), void *context,
    bool task_masked, uint32_t source_id, XrtManagedHeader **empty);
/* The same receiving binding carries both kinds of textual leaf. */
XR_FUNC XrtHostTempResult xrt_execution_receiving_admission(uint32_t source_id);
/* Both backends publish a nullable text or Path only on OK status. */
XR_FUNC XrtStatus xrt_execution_link_result(XrtExec *, const XrtManagedHeader *path, bool follow,
    uint32_t source_id, XrtManagedHeader **empty);
XR_FUNC XrtStatus xrt_execution_temp_path(XrtExec *, const XrtManagedHeader *root, bool directory,
    const XrtBoundClass *path, bool task_masked, uint32_t source_id, XrtManagedHeader **empty);
XR_FUNC XrtStatus xrt_fail_temp_take(XrtExec *, XrtTempFailure *owned);

// I/O helpers have already restored their OS state before this transfer.
XR_FUNC XrtStatus xrt_fail_output(XrtExec *, XrtIoResult failure, XrtOutputOperation operation, uint32_t source_id);
/* A parallel host may serialize stdout records on this thread. The context
 * must remain live until the binding is cleared. The guard is always released
 * before publishing a write failure into the execution boundary. */
typedef void (*XrtStdoutGuard)(void *context, bool acquire);
typedef struct XrtStdoutBinding { XrtStdoutGuard guard; void *context; } XrtStdoutBinding;
XR_FUNC void xrt_stdout_set_guard(XrtStdoutGuard, void *context);
XR_FUNC XrtStdoutBinding xrt_stdout_get_guard(void);

struct XrtScheduler;
/* Only the immutable execution view and execution-lifetime owners cross the
 * lease. The receiver installs its own C landing pad and value binding. */
typedef struct XrtExecutionLoan {
    struct XrtScheduler *tasks;
    XrtValueRoot *values;
    XrtSourceMap map;
    const XrtHostExecutionControl *host_control;
    XrtTempFailure *temp;
    XrtStdoutBinding stdout_guard;
} XrtExecutionLoan;
XR_FUNC XrtExecutionLoan xrt_execution_loan_capture(void);
XR_FUNC bool xrt_execution_root_driver(const struct XrtScheduler *);
/* frames and metadata are the runner's own chain and query slot; see
 * XrtValueBinding. */
XR_FUNC bool xrt_execution_loan_run(const XrtExecutionLoan *, struct XrtManagedRoot **frames,
    struct XrOsFileMetadataOwner *metadata, XrtSynchronousRoot, XrtExecutionCaught, void *context,
    XrtExecutionFailure *failure);
/* A verified atomic step has private value and recovery state. It borrows
 * only the execution's billing owner and source locations. */
XR_FUNC bool xrt_execution_atomic_step(XrtValueRoot *, XrtBillingOwner *, const XrtSourceMap *,
    XrtSynchronousRoot, void *context, XrtExecutionFailure *failure);
XR_FUNC XR_NORET void xrt_output_exit(const XrtSourceMap *map, XrtIoResult failure,
    XrtOutputOperation operation, uint32_t source_id);
/* The monotonic clock a timer needs could not be read. */
XR_FUNC XrtStatus xrt_fail_timer_clock(XrtExec *, uint32_t source_id);
XR_FUNC void xrt_execution_cleanup_failure_report(const XrtLocationOwner *, const XrtExecutionFailure *);
XR_FUNC XR_NORET void xrt_execution_timer_clock_failure(uint32_t source_id);
XR_FUNC XR_NORET void xrt_clock_exit(const XrtSourceMap *map, XrtHostClockFailure failure);
XR_FUNC void xrt_value_failure_report(XrXirValueStatus, const XrtSourceLocation *);
XR_FUNC void xrt_value_failure_report_with_directory_close(XrXirValueStatus, const XrtSourceLocation *primary,
    const XrtSourceLocation *close);
XR_FUNC void xrt_null_unwrap_report(const XrtSourceLocation *);
/* Both hosted backends render the same exact message bytes, with the source
 * presented separately for assertions rather than embedded in the message. */
XR_FUNC bool xrt_message_panic_report(uint32_t code, const char *, size_t, const XrtSourceLocation *);
XR_FUNC bool xrt_test_timeout_report(const XrtSourceLocation *);
XR_FUNC const XrtSourceLocation *xrt_try_assert_location(const XrtTryAssertFailure *);
typedef struct XrtTryAssertValue {
    const uint8_t *metadata;
    size_t metadata_size;
    uint32_t variant, field_count;
} XrtTryAssertValue;
/* Both the field data and the borrowed name/key bytes remain valid until the
 * failure is dropped, even after the original execution and code retire. */
XR_FUNC bool xrt_try_assert_value(const XrtTryAssertFailure *,XrtTryAssertValue *);
/* A scalar field's type and bits; a String field reports false. */
XR_FUNC bool xrt_try_assert_field(const XrtTryAssertFailure *,uint32_t field,uint32_t *scalar,uint64_t *bits);
struct XrValueFormatSink;
XR_FUNC bool xrt_output_failure_format(const XrtSourceMap *, XrtOutputFailure, const struct XrValueFormatSink *);
XR_FUNC bool xrt_clock_failure_format(const XrtSourceMap *, XrtHostClockFailure, const struct XrValueFormatSink *);
XR_FUNC bool xrt_temp_failure_format(const XrtSourceLocation *, const struct XrValueFormatSink *);
XR_FUNC bool xrt_execution_cleanup_failure_format(const XrtLocationOwner *, const XrtExecutionFailure *,
    const struct XrValueFormatSink *);
XR_FUNC bool xrt_test_timeout_format(const XrtSourceLocation *, const struct XrValueFormatSink *);
XR_FUNC void xrt_diagnostic_write_escaped(const char *bytes, size_t length);
/* Format the owned cause synchronously without changing its lifetime or output stream. */
struct XrtBackingTypes;
XR_FUNC XrtManagedStatus xrt_try_assert_message_create(const struct XrtBackingTypes *,
    const XrtTryAssertFailure *, XrtManagedHeader **empty);
XR_FUNC bool xrt_try_assert_format(const XrtTryAssertFailure *, const struct XrValueFormatSink *);
XR_FUNC bool xrt_uncaught_error_format(const XrtErrorSnapshot *, const struct XrValueFormatSink *);
XR_FUNC bool xrt_typed_panic_format(const XrtArithmeticPanic *, const struct XrValueFormatSink *);
XR_FUNC bool xrt_message_panic_format(uint32_t code, const char *, size_t, const XrtSourceLocation *,
    const struct XrValueFormatSink *);
XR_FUNC bool xrt_value_failure_format(XrXirValueStatus, const XrtSourceLocation *primary,
    const XrtSourceLocation *close, const struct XrValueFormatSink *);
XR_FUNC bool xrt_null_unwrap_format(const XrtSourceLocation *, const struct XrValueFormatSink *);
XR_FUNC bool xrt_replaced_error_format(const XrtErrorSnapshot *, const struct XrValueFormatSink *);
typedef struct XrtReplacedError XrtReplacedError;
/* Drops the errors in flight above kept, which a failed step left behind. */
XR_FUNC void xrt_replaced_errors_drop(XrtExec *, XrtReplacedError *kept);
XR_FUNC void xrt_unwinds_drop(XrtExec *, struct XrtUnwind *kept);
/* A task suspended in cleanup code owns both chains until its next step. */
XR_FUNC void xrt_cleanup_park(const void *task, XrtExec *);
XR_FUNC void xrt_cleanup_unpark(const void *task, XrtExec *);
static inline void xrt_cleanup_move(XrtExec *to, XrtExec *from) {
    XR_CHECK(!to->replaced && !to->unwinding && to != from, "one execution owns each cleanup chain");
    to->replaced = from->replaced;
    to->unwinding = from->unwinding;
    from->replaced = NULL;
    from->unwinding = NULL;
}
XR_FUNC bool xrt_try_assert_report(const XrtTryAssertFailure *);
XR_FUNC bool xrt_uncaught_error_report(const XrtErrorSnapshot *);
/* The current execution's location for a source id, NULL for none. */
XR_FUNC const XrtSourceLocation *xrt_execution_location(uint32_t source_id);
/* Ends the current execution with the report, which the failure owns. A
 * deadlock is fatal: no panic handler takes it. */
XR_FUNC XrtStatus xrt_fail_deadlock_take(XrtExec *, XrtDeadlockReport **owned);
XR_FUNC bool xrt_deadlock_format(const XrtDeadlockReport *, const struct XrValueFormatSink *);
XR_FUNC bool xrt_deadlock_report(const XrtDeadlockReport *);
XR_FUNC bool xrt_alive_format(const XrtAliveReport *, const struct XrValueFormatSink *);
XR_FUNC bool xrt_alive_report(const XrtAliveReport *);
#endif // XNATIVE_EXECUTION_H
