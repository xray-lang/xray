/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_execution.c - Scoped image binding and synchronous output recovery
 *
 * KEY CONCEPT:
 *   Bindings stay immutable while active. Mutable recovery data belongs to
 *   the caller, so no changed automatic owner is lost to a jump.
 */
#include "xnative_execution.h"
#include "xnative_string_backing.h"
#include "xir/xxir_panic.h"
#include "xnative_task_record.h"
#include "xnative_host_io.h"
#include "xnative_managed_root.h"
#include "xnative_module_state.h"
#include "xnative_stack.h"
#include "xnative_status.h"
#include "xnative_values.h"
#include "xray_native_values.h"
#include "shared/xr_sync_core.h"
#include "xray_native_string_value.h"
#include "xray_native_pod.h"
#include "base/xchecks.h"
#include "base/xconstants.h"
#include "base/xmalloc.h"
#include "os/os_proc.h"
#include "os/os_thread.h"
#include "os/os_time.h"
#include "shared/xerror_codes.h"
#include "shared/xr_error_core.h"
#include "shared/xr_time_offset.h"
#include "shared/xr_value_format_core.h"
#include "shared/xr_float_to_decimal.h"
#include "shared/xr_range_core.h"
#include "shared/xr_text_kernel.h"
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <setjmp.h>
#include <stdlib.h>

/* Every task step enters a recovery target. POSIX setjmp may save the signal
 * mask, which costs two system calls per step on macOS. Recovery never jumps
 * out of a signal handler, so the mask-free forms keep the same semantics. */
#if XR_OS_POSIX
#define XRT_SETJMP(target) _setjmp(target)
#define XRT_LONGJMP(target) _longjmp(target, 1)
#else
#define XRT_SETJMP(target) setjmp(target)
#define XRT_LONGJMP(target) longjmp(target, 1)
#endif

typedef struct XrtRootResultGuard {
    XrtManagedHeader **owner;
    XrtValuePlan **json_plan;
    void *json_value;
    /* A caller-owned value the root may have written into; it outlives the run. */
    XrtManagedHeader **input;
} XrtRootResultGuard;

typedef struct XrtTestActionDeadline {
    uint64_t started_ns, duration_ns;
    uint32_t source_id;
    XrtExecutionFailure pending; /* Empty until a timeout or clock failure wins. */
} XrtTestActionDeadline;

typedef struct XrtExecutionBinding {
    /* First, so the context a caller holds is the binding itself. */
    XrtExec exec;
    XrtModuleState *worker_state;
    XrtSourceMap map;
    struct XrtExecutionBinding *previous;
    jmp_buf *target;
    XrtExecutionFailure *failure;
    /* A pending cause borrows the failure slot only after filling it. A host's
     * untouched output otherwise need not contain any initialized fields. */
    volatile bool *pipe_pending;
    XrtValueRoot *strings;
    const XrtHostExecutionControl *host_control;
    XrtTempFailure *temp;
    XrtScheduler *tasks;
    XrtRootResultGuard *result_guard;
    XrtTestActionDeadline *test_deadline;
    /* See xrt_execution_observe_fatal. */
    XrtFatalObserver fatal_observer;
    void *fatal_context;
    bool root_driver;
} XrtExecutionBinding;

static XR_THREAD_LOCAL XrtExecutionBinding *current_execution;
/* Temporary local owners belong to the execution on the current thread
 * until the generated continuation is ready to publish. */
static XR_THREAD_LOCAL struct {
    const XrtExecutionBinding *binding;
    XrtTaskLocalOwners owners;
    XrtTaskHandle inline_slots[XRT_TASK_LOCAL_OWNER_INLINE];
} task_transit;
XR_DATADEF XR_THREAD_LOCAL XrtScheduler *xrt_bound_tasks;

static bool local_task_owners_empty(XrtTaskLocalOwners owners) {
    for (uint32_t slot = 0; slot < owners.count; ++slot)
        if (owners.slots[slot]) return false;
    return true;
}

static void local_task_transit_reset(void) {
    XrtTaskHandle *slots = task_transit.owners.slots;
    task_transit.owners = (XrtTaskLocalOwners){0};
    task_transit.binding = NULL;
    if (slots == task_transit.inline_slots)
        memset(task_transit.inline_slots, 0, sizeof(task_transit.inline_slots));
    else xrt_native_task_frame_free(slots);
}

XRAY_API XrtManagedStatus xrt_native_task_local_owners_reserve(uint32_t count) {
    XR_CHECK(current_execution && current_execution->tasks &&
        count && count <= XRT_TASK_LOCAL_OWNER_MAX &&
        (!task_transit.binding || (task_transit.binding == current_execution && task_transit.owners.count == count)),
        "an execution activation protects its own temporary Task owners");
    if (!task_transit.binding) {
        XrtTaskHandle *slots = task_transit.inline_slots;
        if (count > sizeof(task_transit.inline_slots) / sizeof(*slots)) {
            void *storage = NULL;
            XrtManagedStatus status = xrt_native_task_frame_allocate_checked((size_t)count * sizeof(*slots), &storage);
            if (status != XRT_MANAGED_OK) return status;
            slots = storage;
        }
        task_transit.owners = (XrtTaskLocalOwners){slots, count};
        task_transit.binding = current_execution;
    }
    return XRT_MANAGED_OK;
}

XRAY_API XrtTaskLocalOwners xrt_native_task_local_owners_transit(void) {
    XR_CHECK(task_transit.binding && task_transit.binding == current_execution,
        "a tracked spawn or await uses its activation's reserved owner storage");
    return task_transit.owners;
}

XRAY_API void xrt_native_task_local_owners_publish(XrtTaskLocalOwners vacant) {
    XR_CHECK(vacant.slots && vacant.slots != task_transit.owners.slots &&
        vacant.count == task_transit.owners.count && local_task_owners_empty(vacant) &&
        task_transit.binding && task_transit.binding == current_execution &&
        !local_task_owners_empty(task_transit.owners),
        "the continuation receives all temporary Task owners from its activation");
    memcpy(vacant.slots, task_transit.owners.slots, (size_t)vacant.count * sizeof(*vacant.slots));
    local_task_transit_reset();
}

static bool local_task_owners_access(XrtTaskLocalOwners owners, uint32_t slot) {
    return owners.slots && slot < owners.count && owners.count <= XRT_TASK_LOCAL_OWNER_MAX &&
        (owners.slots != task_transit.owners.slots ||
            (task_transit.binding == current_execution && owners.count == task_transit.owners.count));
}

XRAY_API void xrt_native_task_local_owner_store(XrtTaskLocalOwners owners, uint32_t slot, XrtTaskHandle task) {
    XR_CHECK(local_task_owners_access(owners, slot) && task && !owners.slots[slot],
        "a Task owner fills its vacant slot once");
    owners.slots[slot] = task;
}

XRAY_API XrtTaskHandle xrt_native_task_local_owner_take(XrtTaskLocalOwners owners, uint32_t slot) {
    XR_CHECK(local_task_owners_access(owners, slot) && owners.slots[slot],
        "an activation takes its live Task owner once");
    XrtTaskHandle task = owners.slots[slot];
    owners.slots[slot] = NULL;
    if (owners.slots == task_transit.owners.slots && local_task_owners_empty(owners)) local_task_transit_reset();
    return task;
}

XRAY_API void xrt_standalone_guard_result(XrtManagedHeader **empty) {
    const XrtExecutionBinding *binding = current_execution;
    XR_CHECK(binding && binding->root_driver && binding->tasks && !xrt_task_current(binding->tasks) &&
        binding->result_guard && !binding->result_guard->owner && !binding->result_guard->json_plan &&
        empty && !*empty,
        "a root may guard one empty result slot in the runner's caller");
    binding->result_guard->owner = empty;
}

XR_FUNCDEF void xrt_execution_guard_json_result(XrtValuePlan **plan, void *value) {
    const XrtExecutionBinding *binding = current_execution;
    XR_CHECK(binding && binding->root_driver && binding->tasks && !xrt_task_current(binding->tasks) &&
        binding->result_guard && !binding->result_guard->owner && !binding->result_guard->json_plan &&
        plan && !*plan && value, "a root may guard one empty result in the runner's caller");
    binding->result_guard->json_plan = plan;
    binding->result_guard->json_value = value;
}

XR_FUNCDEF void xrt_execution_guard_input(XrtManagedHeader **owned) {
    const XrtExecutionBinding *binding = current_execution;
    XR_CHECK(binding && binding->root_driver && binding->tasks && !xrt_task_current(binding->tasks) &&
        binding->result_guard && !binding->result_guard->input && owned && *owned,
        "a root may guard one caller-owned input");
    binding->result_guard->input = owned;
}

XRAY_API XrtModuleState *xrt_native_worker_state(void) {
    if (!current_execution) return NULL;
    return xrt_native_task_is_main() ? xrt_native_values_root_state(current_execution->strings) :
        current_execution->worker_state;
}

XR_FUNC bool xrt_execution_root_driver(const XrtScheduler *tasks) {
    return current_execution && current_execution->tasks == tasks && current_execution->root_driver;
}

/* The scheduler of the bound execution is mirrored for direct reads. */
static void bind_execution(XrtExecutionBinding *binding) {
    current_execution = binding;
    xrt_bound_tasks = binding ? binding->tasks : NULL;
}

/* A landing restores the scheduler hold its activation had; the failure may
 * have left from inside a scheduler operation. */
static uint32_t landing_depth(const XrtScheduler *tasks) {
    return tasks ? xrt_sched_lock_depth(tasks) : 0;
}

static void landing_restore(XrtScheduler *tasks, uint32_t depth) {
    if (!tasks) return;
    xrt_sched_lock_unwind(tasks, depth);
    if (task_transit.binding && task_transit.binding == current_execution) {
        xrt_sched_local_owners_drop(tasks, task_transit.owners);
        local_task_transit_reset();
    }
}

/* The landing's receiver now owns the failure record. Cleanup that still runs
 * under this binding, such as retiring task frames, starts with no pending
 * failure, so an entry it calls leaves only for a failure of its own. */
static void landing_receive(XrtExecutionBinding *binding) {
    binding->exec.status = XRT_STATUS_OK;
}

XR_FUNC XrtExecutionLoan xrt_execution_loan_capture(void) {
    const XrtExecutionBinding *binding = current_execution;
    if (!binding || !binding->tasks) return (XrtExecutionLoan){0};
    return (XrtExecutionLoan){.tasks=binding->tasks,.values=binding->tasks->values,
        .map=binding->map,.host_control=binding->host_control,.temp=binding->temp,
        .stdout_guard=xrt_stdout_get_guard()};
}

XR_FUNC bool xrt_execution_loan_run(const XrtExecutionLoan *loan, struct XrtManagedRoot **frames,
    struct XrOsFileMetadataOwner *metadata, XrtSynchronousRoot run, XrtExecutionCaught caught, void *context,
    XrtExecutionFailure *failure) {
    XR_CHECK(loan && loan->tasks && run && caught && failure && !current_execution,
        "a substitute binds the execution only while it has the lease");
    jmp_buf target;
    volatile bool pipe_pending = false;
    XrtExecutionBinding binding = {.worker_state=xrt_native_values_worker_state(loan->values),
        .map=loan->map,.target=&target,.failure=failure,.pipe_pending=&pipe_pending,.strings=loan->values,
        .host_control=loan->host_control,.temp=loan->temp,.tasks=loan->tasks};
    const XrtStdoutBinding previous_stdout = xrt_stdout_get_guard();
    const XrtValueBinding previous_values = xrt_value_root_bind((XrtValueBinding){.root=loan->values,
        .sources=loan->map.count,.frames=frames,.metadata=metadata});
    xrt_stdout_set_guard(loan->stdout_guard.guard,loan->stdout_guard.context);
    bind_execution(&binding);
    const uint32_t depth = landing_depth(loan->tasks);
    bool completed = false;
    if (XRT_SETJMP(target) == 0) {
        run(context);
        completed = binding.exec.status == XRT_STATUS_OK;
    }
    if (!completed) {
        landing_receive(&binding);
        landing_restore(loan->tasks,depth);
        xrt_sched_set_cancel_mask(loan->tasks,false);
        completed = caught(context,failure);
    }
    bind_execution(NULL);
    xrt_stdout_set_guard(previous_stdout.guard,previous_stdout.context);
    (void)xrt_value_root_bind(previous_values);
    return completed;
}

XR_FUNC bool xrt_execution_atomic_step(XrtValueRoot *values, XrtBillingOwner *billing, const XrtSourceMap *map,
    XrtSynchronousRoot run, void *context, XrtExecutionFailure *failure) {
    XR_CHECK(values && map && run && failure && !failure->kind,
        "an atomic step starts with an empty private activation");
    XrtManagedStatus prepared = xrt_native_values_prepare_shared_billing(values,billing);
    if (prepared != XRT_MANAGED_OK) {
        *failure = (XrtExecutionFailure){.kind=XRT_FAILURE_VALUE,.detail.value={.status=xrt_managed_value_status(prepared)}};
        return false;
    }
    jmp_buf target;
    volatile bool pipe_pending = false;
    XrtExecutionBinding binding = {.map=*map,.target=&target,.failure=failure,.strings=values,
        .pipe_pending=&pipe_pending,.previous=current_execution};
    if (binding.previous) binding.exec.recovery = binding.previous->exec.recovery;
    XrtValueBinding previous = xrt_value_root_bind((XrtValueBinding){.root=values,.sources=map->count});
    XrtScheduler *tasks = binding.previous ? binding.previous->tasks : NULL;
    const uint32_t depth = landing_depth(tasks);
    bind_execution(&binding);
    bool complete = false;
    if (XRT_SETJMP(target) == 0) {
        run(context);
        complete = binding.exec.status == XRT_STATUS_OK;
    }
    if (!complete) {
        landing_receive(&binding);
        landing_restore(tasks,depth);
    }
    XR_CHECK(xrt_value_root_drain(values) == XR_OS_IO_OK,
        "an atomic step cannot leave a host handle in its private value context");
    bind_execution(binding.previous);
    (void)xrt_value_root_bind(previous);
    return complete;
}

XR_FUNC bool xrt_execution_task_step(XrtValueRoot *values, XrtSynchronousRoot run,
    void *context, XrtExecutionFailure *failure) {
    if (!current_execution) {
        XR_CHECK(!values, "a VM task runs inside its execution");
        run(context);
        return true;
    }
    jmp_buf target;
    volatile bool pipe_pending = false;
    XrtExecutionBinding step = *current_execution;
    step.exec = (XrtExec){.recovery=current_execution->exec.recovery};
    xrt_cleanup_move(&step.exec, &current_execution->exec);
    step.previous = current_execution;
    step.failure = failure;
    step.pipe_pending = &pipe_pending;
    step.target = &target;
    XrtValueBinding previous_values = {0};
    if (values) {
        step.strings = values;
        previous_values = xrt_value_root_bind((XrtValueBinding){.root=values,.sources=step.map.count});
    }
    bool *mask = xrt_sched_cancel_mask_slot(step.tasks);
    bool previous_mask = mask && *mask;
    const uint32_t depth = landing_depth(step.tasks);
    bind_execution(&step);
    bool completed = false;
    if (XRT_SETJMP(target) == 0) {
        run(context);
        completed = step.exec.status == XRT_STATUS_OK;
    }
    if (!completed) {
        landing_receive(&step);
        landing_restore(step.tasks,depth);
    }
    /* A resumed frame that leaves the try body it was suspended in sets the
     * task's count, which outlives this run. */
    else step.previous->exec.recovery = step.exec.recovery;
    xrt_cleanup_move(&step.previous->exec, &step.exec);
    bind_execution(step.previous);
    if (mask) *mask = previous_mask;
    if (values) (void)xrt_value_root_bind(previous_values);
    return completed;
}

XR_FUNC bool xrt_execution_task_guard(XrtSynchronousRoot run, void *context, XrtExecutionFailure *failure) {
    return xrt_execution_task_step(NULL, run, context, failure);
}

/* The binding stays bound: only its target changes for the run, and a
 * landing gives up the scheduler locks and transits the failed operation
 * held, as every landing does, and keeps the failure pending. */
XR_FUNC bool xrt_execution_recover(XrtSynchronousRoot run, void *context) {
    XrtExecutionBinding *const binding = current_execution;
    XR_CHECK(binding && binding->target && run, "an interpreter lands failures inside an execution");
    jmp_buf target;
    jmp_buf *const previous = binding->target;
    const uint32_t depth = landing_depth(binding->tasks);
    binding->target = &target;
    if (XRT_SETJMP(target) == 0) {
        run(context);
        if (binding->exec.status == XRT_STATUS_OK) {
            binding->target = previous;
            return true;
        }
    }
    XR_CHECK(current_execution == binding && binding->exec.status != XRT_STATUS_OK,
        "a landing receives a failure of the execution it guards");
    landing_restore(binding->tasks, depth);
    binding->target = previous;
    return false;
}

XR_FUNC XrtExecutionFrameBoundary xrt_execution_frame_boundary(XrtValueRoot *values) {
    XrtManagedRoot *root = xrt_native_values_existing_root(values);
    return (XrtExecutionFrameBoundary){values, root, xrt_managed_frame_boundary(root)};
}

XR_FUNC void xrt_execution_finish_frames(XrtExecutionFrameBoundary caller, bool completed) {
    XrtManagedRoot *root = xrt_native_values_existing_root(caller.values);
    XR_CHECK(!caller.root || caller.root == root, "a synchronous call leaves the caller's frame root bound");
    if (completed)
        XR_CHECK(xrt_managed_frame_boundary(root) == caller.frame, "a synchronous call returns with no child frames");
    else
        XR_CHECK(xrt_managed_frame_unwind(root, caller.frame) == XRT_MANAGED_OK,
            "the caller's frames outlive a synchronous call");
}

/* The binding and its target outlive every step of body. Each landing comes
 * from code nested inside body, so this frame is still active; body keeps its
 * progress in context and nothing here changes after the target is set. */
XR_FUNC void xrt_execution_loop(XrtSynchronousRoot body, XrtExecutionCaught caught, void *context,
    XrtExecutionFailure *failure) {
    if (!current_execution) {
        body(context);
        return;
    }
    jmp_buf target;
    volatile bool pipe_pending = false;
    XrtExecutionBinding loop = *current_execution;
    /* The driver does not borrow the caller's cleanup chains. A root
     * continuation moves them to the runner only while it resumes. */
    loop.exec = (XrtExec){.recovery=current_execution->exec.recovery};
    loop.previous = current_execution;
    loop.failure = failure;
    loop.pipe_pending = &pipe_pending;
    loop.target = &target;
    /* The loop runs other tasks' steps, which the observer does not watch. */
    loop.fatal_observer = NULL;
    loop.fatal_context = NULL;
    XrtScheduler *tasks = loop.tasks;
    /* The failure handler can still be unwinding a different task. Restore
     * the mask of the activation that entered this loop. */
    bool *mask = xrt_sched_cancel_mask_slot(tasks);
    bool previous_mask = mask && *mask;
    const uint32_t depth = landing_depth(tasks);
    /* A failed task step leaves its recovery count and the errors it had
     * in flight behind. */
    const uint32_t recovery = loop.exec.recovery;
    bind_execution(&loop);
    bool landed = XRT_SETJMP(target) != 0;
    for (;;) {
        if (landed) {
            landing_receive(&loop);
            loop.exec.recovery = recovery;
            xrt_replaced_errors_drop(&loop.exec, NULL);
            xrt_unwinds_drop(&loop.exec, NULL);
            landing_restore(tasks,depth);
            if (mask) *mask = previous_mask;
            /* A failure no task takes stays pending on the enclosing
             * execution, which the caller returns with. */
            if (!caught(context, failure)) {
                bind_execution(loop.previous);
                (void)xrt_fail_rethrow_take(xrt_exec_current(), failure);
                return;
            }
        }
        body(context);
        if (loop.exec.status == XRT_STATUS_OK) break;
        landed = true;
    }
    bind_execution(loop.previous);
    if (mask) *mask = previous_mask;
}

XRAY_API XrtExec *xrt_exec_current(void) {
    return current_execution ? &current_execution->exec : NULL;
}

/* Never bound and without a failure record, so publishing into it fails its
 * check. Generated code reads its status, and a business error sets and
 * clears it, so each thread has its own. */
static XR_THREAD_LOCAL XrtExecutionBinding unbound_execution;
XRAY_API XrtExec *xrt_exec_boundary(void) {
    return current_execution ? &current_execution->exec : &unbound_execution.exec;
}

XRAY_API void xrt_exec_check_outside(void) {
    if (!current_execution || !current_execution->exec.recovery) return;
    fprintf(stderr, "[Fatal] fast code entered inside %u recovery boundaries\n",
        (unsigned)current_execution->exec.recovery);
    abort();
}

/* The context a caller holds is the first member of its binding. */
static XrtExecutionBinding *exec_binding(XrtExec *exec) {
    return (XrtExecutionBinding *)exec;
}

XR_FUNCDEF XrtStatus xrt_failure_status(const XrtExecutionFailure *failure) {
    switch (failure->kind) {
    case XRT_FAILURE_TYPED_PANIC:
    case XRT_FAILURE_NULL_UNWRAP:
    case XRT_FAILURE_MESSAGE_PANIC:
    case XRT_FAILURE_TRY_ASSERT:
        return XRT_STATUS_PANIC;
    case XRT_FAILURE_VALUE:
        switch (failure->detail.value.status) {
        case XR_XIR_VALUE_CANCELLED:
            return XRT_STATUS_CANCEL;
        /* A missing host binding or a rejected cross-task payload cannot
         * be recovered by guest code. */
        case XR_XIR_VALUE_NOT_SENDABLE:
        case XR_XIR_VALUE_UNSUPPORTED:
        case XR_XIR_VALUE_OOM:
        case XR_XIR_VALUE_LIMIT:
        case XR_XIR_VALUE_REFCOUNT_LIMIT:
        case XR_XIR_VALUE_MEMORY_LIMIT:
        case XR_XIR_VALUE_OVERFLOW:
        case XR_XIR_VALUE_IO:
            return XRT_STATUS_FATAL;
        default:
            return XRT_STATUS_PANIC;
        }
    default:
        /* Output, clock, temporary-path rollback, deadlock and an error that
         * reached the startup boundary end the execution. */
        return XRT_STATUS_FATAL;
    }
}

static XR_NORET void panic_fatal(XrtExecutionBinding *, const XrtExec *);
static XR_NORET void unwind_fault(XrtExecutionBinding *, const XrtExec *);
static XR_NORET void failure_fatal(XrtExecutionBinding *);
/* Embedded in a live chain head. Parking never allocates and adds no
 * pointers to ordinary task records. Both chains move as one unit. */
typedef struct XrtParkedCleanup {
    const void *task;
    struct XrtParkedCleanup *next;
    XrtReplacedError *replaced;
    struct XrtUnwind *unwinding;
} XrtParkedCleanup;
/* A failure a landing set aside while the cleanup code it runs is active. */
typedef struct XrtUnwind {
    struct XrtUnwind *previous;
    XrtExecutionFailure failure;
    XrtStatus status;
    uint32_t recovery;
    XrtParkedCleanup parked;
} XrtUnwind;
/* A panic in cleanup code that runs because the task's cancellation is
 * unwinding is a double fault wherever it happens. */
static bool cancellation_unwinding(const XrtExecutionBinding *binding) {
    const XrtTask *t = binding->tasks ? xrt_task_current(binding->tasks) : NULL;
    return t && t->unwinding_cancel;
}
/* A failure in cleanup code joins the failure it was cleaning up after. */
static void execution_cleanup_pair(XrtExecutionFailure *original, XrtExecutionFailure *cleanup) {
    XR_CHECK(original->kind != XRT_FAILURE_CLEANUP_DOUBLE && cleanup->kind != XRT_FAILURE_CLEANUP_DOUBLE &&
        original != cleanup,
        "a double fault takes two owned leaf failures");
    original->original_kind = original->kind;
    original->kind = XRT_FAILURE_CLEANUP_DOUBLE;
    original->cleanup.kind = cleanup->kind;
    original->cleanup.detail = cleanup->detail;
    original->cleanup.replaced = cleanup->replaced;
    original->cleanup.temp_source = cleanup->temp_source;
    *cleanup = (XrtExecutionFailure){0};
}

XR_FUNCDEF XrtStatus xrt_fail_publish(XrtExec *exec, XrtExecutionFailure owned) {
    XrtExecutionBinding *binding = exec_binding(exec);
    XR_CHECK(binding && binding->failure && exec->status == XRT_STATUS_OK,
        "a context holds one pending failure until its receiver takes it");
    /* A Pipe failure waiting for its cleanup edge already borrows the record;
     * a failure that arrives meanwhile makes the pair a double fault. */
    if (binding->pipe_pending && *binding->pipe_pending) {
        *binding->pipe_pending = false;
        if (owned.kind == XRT_FAILURE_CLEANUP_DOUBLE) {
            xrt_execution_failure_drop(binding->failure);
            *binding->failure = owned;
        } else execution_cleanup_pair(binding->failure, &owned);
    } else *binding->failure = owned;
    exec->status = xrt_failure_status(binding->failure);
    /* Only a recovery boundary entered inside the cleanup code takes it. */
    if (XR_UNLIKELY(exec->unwinding != NULL) && exec->recovery <= exec->unwinding->recovery)
        unwind_fault(binding, exec);
    if (XR_UNLIKELY(exec->status == XRT_STATUS_PANIC) && (!exec->recovery ||
            (cancellation_unwinding(binding) && binding->tasks->owns_process)))
        panic_fatal(binding, exec);
    /* No handler takes a physical failure and no cleanup code runs for it,
     * so in a program that owns its process it ends the process where it
     * happens, inside a boundary or not. */
    if (XR_UNLIKELY(exec->status == XRT_STATUS_FATAL) && binding->tasks && binding->tasks->owns_process)
        failure_fatal(binding);
    return exec->status;
}

XRAY_API bool xrt_unwind_begin(XrtExec *exec) {
    XrtExecutionBinding *binding = exec_binding(exec);
    XR_CHECK(binding && binding->failure && exec->status != XRT_STATUS_OK && exec->status != XRT_STATUS_ERROR,
        "a failure landing sets aside the failure it received");
    if (exec->status == XRT_STATUS_FATAL) return false;
    XrtUnwind *entry = xr_malloc(sizeof(*entry));
    XR_CHECK(entry, "a failure landing records the failure it sets aside");
    *entry = (XrtUnwind){.previous=exec->unwinding, .failure=*binding->failure, .status=exec->status,
        .recovery=exec->recovery};
    *binding->failure = (XrtExecutionFailure){0};
    exec->status = XRT_STATUS_OK;
    exec->unwinding = entry;
    return true;
}
XRAY_API void xrt_unwind_end(XrtExec *exec) {
    XrtExecutionBinding *binding = exec_binding(exec);
    XrtUnwind *entry = exec->unwinding;
    XR_CHECK(binding && binding->failure && entry && exec->status == XRT_STATUS_OK &&
        exec->recovery == entry->recovery, "a failure landing ends the unwind it began");
    exec->unwinding = entry->previous;
    *binding->failure = entry->failure;
    exec->status = entry->status;
    xr_free(entry);
}
XR_FUNC void xrt_unwinds_drop(XrtExec *exec, struct XrtUnwind *kept) {
    while (exec->unwinding && exec->unwinding != kept) {
        XrtUnwind *entry = exec->unwinding;
        exec->unwinding = entry->previous;
        xrt_execution_failure_drop(&entry->failure);
        xr_free(entry);
    }
}
XRAY_API XrtManagedHeader *xrt_panic_take(XrtExec *exec) {
    XrtExecutionBinding *binding = exec_binding(exec);
    XR_CHECK(binding && binding->tasks && exec->status == XRT_STATUS_PANIC,
        "a panic handler takes the pending panic");
    XrtExecutionFailure failure = {0};
    xrt_exec_take(exec, &failure);
    XrtManagedHeader *info = NULL;
    XrtManagedStatus status = xrt_task_failure_snapshot(binding->tasks, xrt_task_failure_result(&failure), &info);
    xrt_execution_failure_drop(&failure);
    XR_CHECK(status == XRT_MANAGED_OK, "a caught panic's PanicInfo is allocated");
    return info;
}
XRAY_API void xrt_panic_discard(XrtExec *exec) {
    XR_CHECK(exec && exec->status == XRT_STATUS_PANIC, "a panic handler takes the pending panic");
    XrtExecutionFailure failure = {0};
    xrt_exec_take(exec, &failure);
    xrt_execution_failure_drop(&failure);
}

XR_FUNC void xrt_execution_observe_fatal(XrtFatalObserver observer, void *context) {
    XR_CHECK(current_execution && observer, "a fatal observer joins an active context");
    current_execution->fatal_observer = observer;
    current_execution->fatal_context = context;
}

XR_FUNCDEF XrtStatus xrt_fail_value(XrtExec *exec, XrtValueFailure failure) {
    XrtExecutionBinding *binding = exec_binding(exec);
    XR_CHECK(binding && failure.status != XR_XIR_VALUE_OK && failure.source_id <= binding->map.count &&
        failure.directory_close_source_id <= binding->map.count,
        "value failure retains the actual root status and source ids");
    return xrt_fail_publish(exec, (XrtExecutionFailure){.kind=XRT_FAILURE_VALUE,.detail.value=failure});
}

XR_FUNCDEF void xrt_exec_take(XrtExec *exec, XrtExecutionFailure *empty) {
    XrtExecutionBinding *binding = exec_binding(exec);
    XR_CHECK(binding && binding->failure && exec->status != XRT_STATUS_OK && empty && !empty->kind,
        "a receiver takes the one pending failure into an empty record");
    *empty = *binding->failure;
    *binding->failure = (XrtExecutionFailure){0};
    exec->status = XRT_STATUS_OK;
}

XR_FUNCDEF XR_NORET void xrt_exec_raise(XrtExec *exec) {
    XrtExecutionBinding *binding = exec_binding(exec);
    XR_CHECK(binding && binding == current_execution && exec->status != XRT_STATUS_OK && binding->target,
        "only the active context with a recorded failure leaves to its landing pad");
    XRT_LONGJMP(*binding->target);
}

XR_FUNC XrtStatus xrt_fail_rethrow_take(XrtExec *exec, XrtExecutionFailure *owned) {
    XrtExecutionBinding *binding = exec_binding(exec);
    XR_CHECK(binding && owned && owned != binding->failure,
        "Rethrow transfers an owned failure into the active execution");
    XrtExecutionFailure failure = *owned;
    *owned = (XrtExecutionFailure){0};
    return xrt_fail_publish(exec, failure);
}
XR_FUNC XR_NORET void xrt_execution_rethrow_take(XrtExecutionFailure *owned) {
    XrtExec *exec = xrt_exec_current();
    (void)xrt_fail_rethrow_take(exec, owned);
    xrt_exec_raise(exec);
}
XR_FUNCDEF bool xrt_execution_batch_end(XrtManagedStatus status, XrtExecutionFailure *failure, uint32_t source) {
    if (failure->kind) {
        (void)xrt_fail_rethrow_take(xrt_exec_current(), failure);
        return false;
    }
    if (status == XRT_MANAGED_OK) return true;
    (void)xrt_fail_managed(xrt_exec_current(), status, source);
    return false;
}

XR_FUNC XrtStatus xrt_fail_cleanup_take(XrtExecutionFailure *original,
    XrtExecutionFailure *cleanup) {
    execution_cleanup_pair(original, cleanup);
    return xrt_fail_rethrow_take(xrt_exec_current(), original);
}

/* A checked Pipe call keeps a non-fatal failure pending in the owner's record
 * while the generated cleanup edge runs; the edge finishes it below. */
XRAY_API bool xrt_native_pipe_call_checked(XrtSynchronousRoot wrapper, void *context, uint32_t source) {
    const XrtExecutionBinding *owner = current_execution;
    XR_CHECK(owner && owner->target && wrapper && source <= owner->map.count && !*owner->pipe_pending,
        "a checked Pipe wrapper belongs to one synchronous caller");
    const XrtExecutionFrameBoundary caller = xrt_execution_frame_boundary(xrt_value_root_current(source));
    XrtExecutionFailure failure = {0};
    bool completed = xrt_execution_task_guard(wrapper, context, &failure);
    xrt_execution_finish_frames(caller, completed);
    if (!completed) {
        if (xrt_execution_failure_is_fatal(&failure)) {
            (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
            return false;
        }
        *owner->failure = failure;
        *owner->pipe_pending = true;
    }
    return completed;
}

XR_FUNC bool xrt_execution_take_pipe_failure(XrtExecutionFailure *empty) {
    const XrtExecutionBinding *binding = current_execution;
    if (!binding || !binding->target || !*binding->pipe_pending) return false;
    XR_CHECK(empty && !empty->kind, "moving a Pipe failure needs an empty destination");
    *empty = *binding->failure;
    *binding->failure = (XrtExecutionFailure){0};
    *binding->pipe_pending = false;
    return true;
}

XRAY_API XrtStatus xrt_fail_pipe_call(uint64_t witness) {
    XrtExecutionFailure failure = {0};
    XR_CHECK(witness == 1 && xrt_execution_take_pipe_failure(&failure),
        "only the verified cleanup edge can finish its Pipe failure");
    return xrt_fail_rethrow_take(xrt_exec_current(), &failure);
}

XR_FUNC XrtStatus xrt_execution_pipe_cleanup_failure(XrXirValueStatus status, uint32_t source) {
    const XrtExecutionBinding *binding = current_execution;
    XR_CHECK(binding && binding->target && status != XR_XIR_VALUE_OK && source <= binding->map.count,
        "a Pipe close failure belongs to its active cleanup and source");
    if (*binding->pipe_pending) return xrt_fail_status(xrt_exec_current(), status, source);
    *binding->failure = (XrtExecutionFailure){.kind=XRT_FAILURE_VALUE,
        .detail.value={.status=status,.source_id=source}};
    *binding->pipe_pending = true;
    return XRT_STATUS_OK;
}

XRAY_API XrtStatus xrt_native_exec_pipe_cleanup_finish(void) {
    const XrtExecutionBinding *binding = current_execution;
    XR_CHECK(binding && binding->target, "Pipe cleanup finishes in its active execution");
    return *binding->pipe_pending ? xrt_fail_pipe_call(1) : XRT_STATUS_OK;
}

XR_FUNC const XrtHostExecutionControl *xrt_execution_host_control(void) {
    return current_execution ? current_execution->host_control : NULL;
}

XR_FUNC XrtValueRoot *xrt_execution_resource_root(uint32_t source_id) {
    XrtValueRoot *local = xrt_value_root_current(source_id);
    const XrtExecutionBinding *binding = current_execution;
    if (!binding || !binding->tasks) return local;
    XR_CHECK(binding->tasks->values, "an active scheduler has an execution resource owner");
    return binding->tasks->values;
}

/* A scalar keeps its bits. Strings and formatted class fields are copied
 * into the snapshot while the initiating frame still owns the error. */
typedef struct XrtErrorField {
    uint64_t bits;
    XrPodScalar type; /* XR_POD_SCALAR_COUNT marks a String. */
    const char *text;
    size_t size;
    bool rendered;
} XrtErrorField;

struct XrtErrorSnapshot {
    atomic_size_t references;
    XrtBillingOwner *billing;
    size_t allocation;
    XrtSourceLocation location;
    const char *name, *variant;
    uint32_t name_size, variant_size, selected, fields;
    const uint8_t *metadata;
    size_t metadata_size;
    XrtErrorField *values;
    /* Diagnostics own their text. Only a replaced business error must
     * additionally preserve the actual active enum for a later throw. */
    const uint8_t *nominal;
    size_t nominal_size, payload_size;
    bool sendable;
    void *payload;
    XrtValuePlan *plan;
};
_Static_assert(_Alignof(XrtErrorSnapshot)>=_Alignof(XrtErrorField),"error field alignment");

typedef struct XrtErrorCursor {
    const uint8_t *next;
    size_t remaining;
} XrtErrorCursor;

static bool error_u32(XrtErrorCursor *cursor,uint32_t *output) {
    if (cursor->remaining<4) return false;
    *output=xr_error_metadata_u32(cursor->next);
    cursor->next+=4;
    cursor->remaining-=4;
    return true;
}

static bool error_name(XrtErrorCursor *cursor,const char **text,uint32_t *length) {
    if (!error_u32(cursor,length) || !*length || *length>cursor->remaining) return false;
    *text=(const char *)cursor->next;
    cursor->next+=*length;
    cursor->remaining-=*length;
    return true;
}

static uint64_t error_scalar_bits(const uint8_t *bytes,uint32_t size) {
    if (size==1) return bytes[0];
    if (size==2) { uint16_t value; memcpy(&value,bytes,sizeof(value)); return value; }
    if (size==4) { uint32_t value; memcpy(&value,bytes,sizeof(value)); return value; }
    uint64_t value; memcpy(&value,bytes,sizeof(value)); return value;
}

/* Error payload fields are scalars or Strings; any other image kind fails closed. */
static XrPodScalar error_image_scalar(XrtValueKind kind) {
    switch (kind) {
    case XRT_VALUE_BOOL: return XR_POD_BOOL;
    case XRT_VALUE_RUNE: return XR_POD_RUNE;
    case XRT_VALUE_I8: return XR_POD_I8;
    case XRT_VALUE_I16: return XR_POD_I16;
    case XRT_VALUE_I32: return XR_POD_I32;
    case XRT_VALUE_I64: return XR_POD_I64;
    case XRT_VALUE_U8: return XR_POD_U8;
    case XRT_VALUE_U16: return XR_POD_U16;
    case XRT_VALUE_U32: return XR_POD_U32;
    case XRT_VALUE_U64: return XR_POD_U64;
    case XRT_VALUE_F32: return XR_POD_F32;
    case XRT_VALUE_F64: return XR_POD_F64;
    default: return XR_POD_SCALAR_COUNT;
    }
}

/* One field record: its image type, payload offset and name. */
static bool error_field(XrtErrorCursor *cursor,const XrtValueImage *image,size_t size,
    uint32_t *id,uint32_t *offset) {
    uint32_t length=0;
    const char *name=NULL;
    if (!error_u32(cursor,id) || !*id || *id>image->type_count || !error_u32(cursor,offset) ||
        !error_name(cursor,&name,&length)) return false;
    const XrtValueImageType *type=&image->types[*id-1];
    size_t width=sizeof(XrtStringBacking *),alignment=_Alignof(XrtStringBacking *);
    XrPodScalar scalar=error_image_scalar(type->kind);
    if (scalar!=XR_POD_SCALAR_COUNT) {
        XrPodLayout layout={0};
        if (!xr_pod_scalar_layout(scalar,&layout) || !layout.size) return false;
        width=layout.size;
        alignment=layout.alignment;
    } else if (type->kind==XRT_VALUE_SUM && !type->field_count && !type->sum_tag && type->variant_count) {
        width=type->size;
        alignment=type->alignment;
        if (!alignment || (alignment & (alignment-1))) return false;
    } else if (type->kind!=XRT_VALUE_STRING && type->kind!=XRT_VALUE_CLASS) return false;
    return width==type->size && *offset<=size && width<=size-*offset && *offset%alignment==0;
}

static const XrtStringBacking *error_string(const uint8_t *value,uint32_t offset) {
    const XrtStringBacking *string=NULL;
    memcpy(&string,value+offset,sizeof(string));
    return string;
}

static int error_scalar_view(XrtErrorField, XrValueFormatView *);

static bool error_scalar_field(const XrtValueImageType *type, const uint8_t *at, XrtErrorField *out) {
    XrPodScalar scalar=error_image_scalar(type->kind);
    if (type->kind==XRT_VALUE_STRING) {
        const XrtStringBacking *string=error_string(at,0);
        if (!string) return false;
        *out=(XrtErrorField){.type=scalar,.text=string->bytes,.size=string->length};
        return true;
    }
    XrPodLayout layout={0};
    if (scalar==XR_POD_SCALAR_COUNT || !xr_pod_scalar_layout(scalar,&layout) || layout.size!=type->size)
        return false;
    uint64_t bits=error_scalar_bits(at,(uint32_t)layout.size);
    if (scalar==XR_POD_BOOL && bits>1) return false;
    *out=(XrtErrorField){.bits=bits,.type=scalar};
    return true;
}

typedef struct XrtErrorText {
    char *bytes;
    size_t count,capacity;
} XrtErrorText;

static int error_text_write(void *context,const void *bytes,size_t length) {
    XrtErrorText *text=context;
    if (length>text->capacity-text->count) return 0;
    if (text->bytes && length) memcpy(text->bytes+text->count,bytes,length);
    text->count+=length;
    return 1;
}

static int error_view_read(const void *context,XrValueFormatNode node,XrValueFormatView *out) {
    (void)node;
    const XrValueFormatView *view=context;
    *out=*view;
    if (view->bytes==view->scalar_bytes) out->bytes=out->scalar_bytes;
    return 1;
}

/* The admitted class reporter has one field level. A nominal enum field
 * keeps its name and active tag; scalar and String fields use their existing
 * error formatting. The layout and field names come from the actual image. */
static bool error_enum_names(XrtErrorCursor *cursor,const XrtValueImageType *row,
    const uint8_t *value,XrValueFormatView *view) {
    uint32_t count=0,length=0;
    if (row->field_count || row->sum_tag || !error_name(cursor,&view->name,&length) ||
        !error_u32(cursor,&count) || !count || count!=row->variant_count ||
        row->sum_tag_size!=(count==1 ? 0u : count<=256 ? 1u : count<=65536 ? 2u : 4u) ||
        row->sum_tag_size>row->size) return false;
    view->kind=XR_VALUE_FORMAT_ENUM;
    view->name_size=length;
    uint32_t selected=value && row->sum_tag_size ? (uint32_t)error_scalar_bits(value,(uint32_t)row->sum_tag_size) : 0;
    if (selected>=count) return false;
    for (uint32_t v=0;v<count;++v) {
        const char *variant;
        if (!error_name(cursor,&variant,&length)) return false;
        if (v==selected) { view->member=variant; view->member_size=length; }
    }
    return true;
}

static bool error_class(XrtErrorCursor *cursor,const XrtValueImage *image,uint32_t id,
    const XrtErrorClassPlans *plans,const uint8_t *value,XrValueFormatSink sink) {
    const XrtValueImageType *row=&image->types[id-1];
    const char *name;
    uint32_t length,count;
    if (row->class_storage || !row->element || row->element>=id ||
        !error_name(cursor,&name,&length) || !error_u32(cursor,&count)) return false;
    const XrtValueImageType *body=&image->types[row->element-1];
    if (body->kind!=XRT_VALUE_RECORD || count!=body->field_count || body->first_field>image->slot_count ||
        count>image->slot_count-body->first_field || (count && !image->slots)) return false;
    const XrtValuePlan *plan=NULL;
    const XrtManagedHeader *object=NULL;
    if (value) {
        memcpy(&object,value,sizeof(object));
        if (!object || !plans || !plans->read || plans->read(plans->context,id,&plan)!=XRT_MANAGED_OK ||
            !xr_value_format_write(sink,name,length) || !xr_value_format_text(sink,"(")) return false;
    }
    for (uint32_t f=0;f<count;++f) {
        const XrtValueImageSlot *slot=&image->slots[body->first_field+f];
        if (!slot->type || slot->type>=row->element || !slot->name_length || !image->names ||
            slot->name_offset>image->name_bytes || slot->name_length>image->name_bytes-slot->name_offset)
            return false;
        const XrtValueImageType *field=&image->types[slot->type-1];
        const XrtValuePlan *selected=NULL;
        const void *bytes=NULL;
        XrValueFormatView view={0};
        if (field->kind==XRT_VALUE_STRING) {
            const XrtManagedHeader *backing=NULL;
            if (value && xrt_class_string_field_borrow(object,plan,f,&backing)!=XRT_MANAGED_OK) return false;
            if (backing) {
                const XrtStringBacking *string=(const XrtStringBacking *)backing;
                view=(XrValueFormatView){.kind=XR_VALUE_FORMAT_BYTES,.size=string->length,
                    .bytes=(const unsigned char *)string->bytes,.quote='"'};
            }
        } else {
            if (value && xrt_class_field_borrow(object,plan,f,&selected,&bytes)!=XRT_MANAGED_OK) return false;
            if (field->kind==XRT_VALUE_SUM) {
                if (!error_enum_names(cursor,field,bytes,&view)) return false;
            } else if (error_image_scalar(field->kind)==XR_POD_SCALAR_COUNT) {
                return false;
            } else if (value) {
                XrtErrorField scalar;
                if (!error_scalar_field(field,bytes,&scalar) || !error_scalar_view(scalar,&view)) return false;
            }
        }
        if (value && ((f && !xr_value_format_text(sink,", ")) ||
            !xr_value_format_write(sink,image->names+slot->name_offset,slot->name_length) ||
            !xr_value_format_text(sink,": ") ||
            !xr_value_format_value((XrValueFormatReader){&view,error_view_read,NULL},
                (XrValueFormatNode){0},sink,1))) return false;
    }
    return !value || xr_value_format_text(sink,")");
}

/* The record a report formats: one enum's selected variant and the bytes of
 * exactly that enum, which for a union is the member inside its payload. */
typedef struct XrtErrorEnum {
    const char *name, *variant;
    uint32_t name_size, variant_size, selected, fields;
    XrtErrorCursor active;
    const uint8_t *value;
    size_t value_size;
    const uint8_t *nominal;
    size_t nominal_size;
    bool sendable;
    uint32_t type;
} XrtErrorEnum;

static bool error_structured_field(XrtErrorCursor *cursor,const XrtValueImage *image,uint32_t id,
    const XrtErrorClassPlans *plans,const uint8_t *value,XrValueFormatSink sink) {
    const XrtValueImageType *type=&image->types[id-1];
    if (type->kind==XRT_VALUE_CLASS) return error_class(cursor,image,id,plans,value,sink);
    XrValueFormatView view={0};
    return type->kind==XRT_VALUE_SUM && error_enum_names(cursor,type,value,&view) &&
        (!value || xr_value_format_value((XrValueFormatReader){&view,error_view_read,NULL},
            (XrValueFormatNode){0},sink,1));
}

static bool error_header(XrtErrorCursor *cursor,uint32_t *kind) {
    uint32_t version=0,form=0;
    return error_u32(cursor,&version) && version==XR_ERROR_METADATA_VERSION &&
        error_u32(cursor,&form) && form==XR_ERROR_METADATA_IMAGE_IDS && error_u32(cursor,kind);
}

/* Metadata may describe names, never the memory representation. Bind its
 * type, variants, and slots to the exact physical value-image row first. */
static const XrtValueImageType *error_sum(XrtErrorCursor *cursor,const XrtValueImage *image,uint32_t exact) {
    uint32_t key=0,size=0,id=0,tag=0,count=0;
    if (!error_u32(cursor,&key) || !key || !error_u32(cursor,&size) ||
        !error_u32(cursor,&id) || !id || id>image->type_count || (exact && id!=exact) ||
        !error_u32(cursor,&tag) || !error_u32(cursor,&count) || !count ||
        tag!=(count==1 ? 0u : count<=256 ? 1u : count<=65536 ? 2u : 4u) || tag>size) return NULL;
    const XrtValueImageType *row=&image->types[id-1];
    if (row->kind!=XRT_VALUE_SUM || row->size!=size || row->sum_tag || row->sum_tag_size!=tag ||
        row->variant_count!=count || !image->variants || row->first_variant>image->variant_count ||
        count>image->variant_count-row->first_variant || row->first_field>image->slot_count ||
        row->field_count>image->slot_count-row->first_field || (row->field_count && !image->slots)) return NULL;
    return row;
}

static const XrtValueImageVariant *error_variant(const XrtValueImage *image,const XrtValueImageType *row,uint32_t index) {
    const XrtValueImageVariant *variant=&image->variants[row->first_variant+index];
    return variant->first_field<=row->field_count && variant->field_count<=row->field_count-variant->first_field ?
        variant : NULL;
}

static bool error_enum(XrtErrorCursor *cursor,const XrtValueImage *image,const uint8_t *value,size_t value_size,
    uint32_t exact,XrtErrorEnum *out) {
    out->nominal = cursor->next;
    const XrtValueImageType *row=error_sum(cursor,image,exact);
    uint32_t arguments=0,module_size=0;
    const char *module=NULL;
    if (!row || (value && row->size!=value_size) || !error_u32(cursor,&arguments) ||
        !error_name(cursor,&module,&module_size) || !error_name(cursor,&out->name,&out->name_size) ||
        arguments>cursor->remaining/8) return false;
    cursor->next+=(size_t)arguments*8;
    cursor->remaining-=(size_t)arguments*8;
    uint32_t selected=!value ? UINT32_MAX : row->sum_tag_size ?
        (uint32_t)error_scalar_bits(value,(uint32_t)row->sum_tag_size) : 0;
    if (value && selected>=row->variant_count) return false;
    for (uint32_t v=0;v<row->variant_count;++v) {
        const XrtValueImageVariant *variant=error_variant(image,row,v);
        const char *label=NULL;
        uint32_t label_size=0,count=0;
        if (!variant || !error_name(cursor,&label,&label_size) || !error_u32(cursor,&count) ||
            count!=variant->field_count) return false;
        if (v==selected) { out->active=*cursor; out->fields=count; out->variant=label; out->variant_size=label_size; }
        for (uint32_t f=0;f<count;++f) {
            const XrtValueImageSlot *slot=&image->slots[row->first_field+variant->first_field+f];
            uint32_t id,offset;
            if (!error_field(cursor,image,row->size,&id,&offset) || slot->type!=id || slot->offset!=offset ||
                ((image->types[id-1].kind==XRT_VALUE_CLASS || image->types[id-1].kind==XRT_VALUE_SUM) &&
                    !error_structured_field(cursor,image,id,NULL,NULL,(XrValueFormatSink){0}))) return false;
        }
    }
    uint32_t sendable;
    if (!error_u32(cursor, &sendable) || sendable > 1) return false;
    out->sendable = sendable != 0;
    out->selected=selected;
    out->value=value;
    out->value_size=row->size;
    out->type = (uint32_t)(row - image->types) + 1;
    out->nominal_size = (size_t)(cursor->next - out->nominal);
    return true;
}

/* An error union selects its nominal member in its exact physical row.
 * Validate inactive members too, before projecting the active payload. */
static bool error_record(XrtErrorCursor *cursor,const XrtValueImage *image,const uint8_t *value,size_t value_size,
    XrtErrorEnum *out) {
    uint32_t kind=0;
    if (!error_header(cursor,&kind)) return false;
    if (kind==XR_ERROR_METADATA_ENUM) return error_enum(cursor,image,value,value_size,0,out);
    if (kind!=XR_ERROR_METADATA_UNION) return false;
    const XrtValueImageType *row=error_sum(cursor,image,0);
    if (!row || row->size!=value_size || row->variant_count<2 || row->variant_count>cursor->remaining/8)
        return false;
    uint32_t selected=(uint32_t)error_scalar_bits(value,(uint32_t)row->sum_tag_size);
    if (selected>=row->variant_count) return false;
    XrtErrorCursor members=*cursor;
    cursor->next+=(size_t)row->variant_count*8;
    cursor->remaining-=(size_t)row->variant_count*8;
    for (uint32_t n=0;n<row->variant_count;++n) {
        const XrtValueImageVariant *variant=error_variant(image,row,n);
        if (!variant || variant->field_count!=1) return false;
        const XrtValueImageSlot *slot=&image->slots[row->first_field+variant->first_field];
        uint32_t id=0,at=0,inner=0;
        if (!error_u32(&members,&id) || !id || id>image->type_count || !error_u32(&members,&at) ||
            slot->type!=id || slot->offset!=at || at>value_size || image->types[id-1].size>value_size-at ||
            !error_header(cursor,&inner) || inner!=XR_ERROR_METADATA_ENUM) return false;
        XrtErrorEnum skipped={0};
        if (!error_enum(cursor,image,n==selected ? value+at : NULL,image->types[id-1].size,id,
                n==selected ? out : &skipped)) return false;
    }
    return true;
}

static XrtManagedStatus error_snapshot_create(XrtValueRoot *root,const XrtSourceLocation *location,
    const XrtValueImage *image,const uint8_t *metadata,size_t metadata_size,const uint8_t *value,size_t value_size,
    const XrtErrorClassPlans *plans, bool preserve, XrtErrorSnapshot **output) {
    XrtErrorCursor cursor={metadata,metadata_size};
    XrtErrorEnum chosen={0};
    XRT_PROVEN(image && image->types && metadata && value, "an error snapshot reads compiled metadata and a value");
    bool parsed=error_record(&cursor,image,value,value_size,&chosen);
    XRT_PROVEN(parsed && !cursor.remaining, "compiled error metadata describes exactly one error value");
    (void)parsed;
    const char *name=chosen.name,*variant=chosen.variant;
    uint32_t name_size=chosen.name_size,variant_size=chosen.variant_size,selected=chosen.selected;
    uint32_t active_fields=chosen.fields;
    XrtErrorCursor active=chosen.active;
    value=chosen.value;
    value_size=chosen.value_size;
    size_t text_size=0;
    XrtErrorCursor scan=active;
    for (uint32_t f=0;f<active_fields;++f) {
        uint32_t id,offset;
        bool known=error_field(&scan,image,value_size,&id,&offset);
        XRT_PROVEN(known, "compiled error metadata describes each active field");
        (void)known;
        const XrtValueImageType *field=&image->types[id-1];
        size_t length=0;
        if (field->kind==XRT_VALUE_CLASS || field->kind==XRT_VALUE_SUM) {
            XrtErrorText measure={.capacity=SIZE_MAX};
            bool measured=error_structured_field(&scan,image,id,plans,value+offset,(XrValueFormatSink){&measure,error_text_write});
            XRT_PROVEN(measured, "compiled error metadata describes each class or enum field");
            (void)measured;
            length=measure.count;
        } else if (field->kind==XRT_VALUE_STRING) {
            const XrtStringBacking *string=error_string(value,offset);
            XRT_PROVEN(string, "a String error field holds a String");
            length=string->length;
        }
        if (length>SIZE_MAX-text_size) return XRT_MANAGED_OVERFLOW;
        text_size+=length;
    }
    if (active_fields && sizeof(XrtErrorField)>(SIZE_MAX-sizeof(XrtErrorSnapshot))/active_fields)
        return XRT_MANAGED_OVERFLOW;
    size_t allocation=sizeof(XrtErrorSnapshot)+(size_t)active_fields*sizeof(XrtErrorField);
    if (preserve) {
        if (image->types[chosen.type - 1].alignment > _Alignof(XrtErrorField)) return XRT_MANAGED_ARGUMENT;
        if (value_size > SIZE_MAX - allocation) return XRT_MANAGED_OVERFLOW;
        allocation += value_size;
    }
    size_t path_size=location ? location->path_length : 0;
    if (metadata_size>SIZE_MAX-allocation || path_size>SIZE_MAX-allocation-metadata_size ||
        text_size>SIZE_MAX-allocation-metadata_size-path_size)
        return XRT_MANAGED_OVERFLOW;
    allocation+=metadata_size+path_size+text_size;
    XrtBillingOwner *billing=NULL;
    XrtManagedStatus status=xrt_native_values_prepare(root,&billing);
    if (status!=XRT_MANAGED_OK) return status;
    if (!xrt_billing_owner_retain(billing)) return XRT_MANAGED_REFCOUNT;
    void *storage=NULL;
    status=xrt_managed_metadata_allocate(billing,allocation,&storage);
    if (status!=XRT_MANAGED_OK) { xrt_billing_owner_drop(billing); return status; }
    XrtErrorSnapshot *failure=storage;
    XrtErrorField *values=(XrtErrorField *)(failure+1);
    uint8_t *payload=(uint8_t *)(values+active_fields);
    uint8_t *copy=payload + (preserve ? value_size : 0);
    *failure=(XrtErrorSnapshot){.billing=billing,.allocation=allocation,
        .name=(const char *)copy+(name-(const char *)metadata),.name_size=name_size,
        .variant=(const char *)copy+(variant-(const char *)metadata),.variant_size=variant_size,
        .selected=selected,.fields=active_fields,.metadata=copy,.metadata_size=metadata_size,.values=values};
    atomic_init(&failure->references,1);
    memcpy(copy,metadata,metadata_size);
    if (preserve) {
        failure->nominal = copy + (chosen.nominal - metadata);
        failure->nominal_size = chosen.nominal_size;
        failure->payload = payload;
        failure->payload_size = value_size;
        failure->sendable = chosen.sendable;
        if (image->types[chosen.type - 1].dynamic_owners) {
            const XrtValuePlan *plan = NULL;
            status = plans->sum(plans->context, chosen.type, &plan);
            if (status == XRT_MANAGED_OK && !xrt_value_plan_retain((XrtValuePlan *)plan))
                status = XRT_MANAGED_REFCOUNT;
            if (status == XRT_MANAGED_OK) {
                memset(payload, 0, value_size);
                status = xrt_value_copy_empty(plan, value, payload);
                if (status == XRT_MANAGED_OK) failure->plan = (XrtValuePlan *)plan;
                else xrt_value_plan_drop((XrtValuePlan *)plan);
            }
            if (status != XRT_MANAGED_OK) {
                xrt_managed_metadata_free(billing, failure, allocation);
                xrt_billing_owner_drop(billing);
                return status;
            }
        } else memcpy(payload, value, value_size);
    }
    if (location) {
        char *path=(char *)(copy+metadata_size);
        if (path_size) memcpy(path,location->path,path_size);
        failure->location=*location;
        failure->location.path=path;
    }
    XrtErrorText text={.bytes=(char *)copy+metadata_size+path_size,.capacity=text_size};
    for (uint32_t f=0;f<active_fields;++f) {
        uint32_t id,offset;
        size_t begin=text.count;
        bool good=error_field(&active,image,value_size,&id,&offset);
        if (good && (image->types[id-1].kind==XRT_VALUE_CLASS || image->types[id-1].kind==XRT_VALUE_SUM)) {
            good=error_structured_field(&active,image,id,plans,value+offset,(XrValueFormatSink){&text,error_text_write});
            values[f]=(XrtErrorField){.text=text.bytes+begin,.size=text.count-begin,.rendered=true};
        } else if (good) {
            good=error_scalar_field(&image->types[id-1],value+offset,&values[f]);
            if (good && values[f].type==XR_POD_SCALAR_COUNT) {
                good=error_text_write(&text,values[f].text,values[f].size);
                values[f].text=text.bytes+begin;
            }
        }
        XRT_PROVEN(good, "a scalar error field holds a value of its declared type");
    }
    *output=failure;
    return XRT_MANAGED_OK;
}

static XrtManagedStatus native_error_class_plan(const void *context,uint32_t type,const XrtValuePlan **empty) {
    return xrt_native_values_bound_class_plan(xrt_value_root_active(),context,type,empty);
}

/* Records a try assertion at its source point, or an error that reached the
 * startup boundary when source_id is zero. */
XR_FUNC XrtStatus xrt_fail_typed_error(XrtExec *exec,const XrtValueImage *image,const uint8_t *metadata,
    size_t metadata_size,const void *error,size_t error_size,uint32_t source_id,const XrtErrorClassPlans *plans) {
    XrtExecutionBinding *binding=exec_binding(exec);
    XR_CHECK(binding && source_id<=binding->map.count,
        "A typed failure uses its active execution root and actual source location");
    const XrtSourceLocation *location=source_id ? &binding->map.locations[source_id-1] : NULL;
    XrtErrorClassPlans native={image,native_error_class_plan,xrt_native_error_sum_plan};
    XrtErrorSnapshot *failure=NULL;
    XrtManagedStatus status=error_snapshot_create(binding->strings,location,image,metadata,metadata_size,
        error,error_size,plans ? plans : &native,false,&failure);
    if (status!=XRT_MANAGED_OK) return xrt_fail_managed(exec,status,source_id);
    return xrt_fail_publish(exec,source_id ?
        (XrtExecutionFailure){.kind=XRT_FAILURE_TRY_ASSERT,.detail.assertion=failure} :
        (XrtExecutionFailure){.kind=XRT_FAILURE_UNCAUGHT_ERROR,.detail.error=failure});
}

XRAY_API XrtStatus xrt_fail_try_assert(XrtExec *exec,const XrtValueImage *image,const uint8_t *metadata,
    size_t metadata_size,const void *error,size_t error_size,uint32_t source_id) {
    XR_CHECK(source_id,"A try assertion has a source location");
    return xrt_fail_typed_error(exec,image,metadata,metadata_size,error,error_size,source_id,NULL);
}
XRAY_API XrtStatus xrt_fail_uncaught_error(XrtExec *exec,const XrtValueImage *image,const uint8_t *metadata,
    size_t metadata_size,const void *error,size_t error_size) {
    return xrt_fail_typed_error(exec,image,metadata,metadata_size,error,error_size,0,NULL);
}

/* Exits a process the program owns; otherwise records the failure. */
XRAY_API XrtStatus xrt_fail_process_exit(XrtExec *exec, int64_t code) {
    const XrtExecutionBinding *binding = current_execution;
    if (!binding || !binding->tasks || !binding->tasks->owns_process)
        return xrt_fail_value(exec, (XrtValueFailure){.status=XR_XIR_VALUE_UNSUPPORTED});
    _Static_assert(INT_MAX == INT32_MAX && INT_MIN == INT32_MIN, "C process status is signed 32-bit");
    uint32_t low = (uint32_t)(uint64_t)code;
    int64_t status = low <= INT32_MAX ? (int64_t)low : (int64_t)low - INT64_C(4294967296);
    exit((int)status);
}
static XR_NORET void native_failure_exit(const XrtSourceMap *map, XrtExecutionFailure *failure);
static bool error_snapshot_retain(XrtErrorSnapshot *error) {
    if (!error) return true;
    size_t refs = atomic_load_explicit(&error->references, memory_order_relaxed);
    do {
        if (!refs || refs == SIZE_MAX) return false;
    } while (!atomic_compare_exchange_weak_explicit(&error->references, &refs, refs + 1,
        memory_order_relaxed, memory_order_relaxed));
    return true;
}
static void error_snapshot_drop(XrtErrorSnapshot *);

XR_FUNC bool xrt_execution_failure_copy(const XrtExecutionFailure *source, XrtExecutionFailure *empty) {
    if (!source || !empty || empty == source) return false;
    if (source->kind == XRT_FAILURE_CLEANUP_DOUBLE) {
        const XrtExecutionFailure first = {.kind=source->original_kind, .detail=source->detail,
            .temp_source=source->temp_source, .replaced=source->replaced};
        const XrtExecutionFailure second = {.kind=source->cleanup.kind, .detail=source->cleanup.detail,
            .temp_source=source->cleanup.temp_source, .replaced=source->cleanup.replaced};
        XrtExecutionFailure copied = {0};
        if (!xrt_execution_failure_copy(&first, empty)) return false;
        if (!xrt_execution_failure_copy(&second, &copied)) {
            xrt_execution_failure_drop(empty);
            return false;
        }
        empty->original_kind = empty->kind;
        empty->kind = XRT_FAILURE_CLEANUP_DOUBLE;
        empty->cleanup.kind = copied.kind;
        empty->cleanup.detail = copied.detail;
        empty->cleanup.replaced = copied.replaced;
        empty->cleanup.temp_source = copied.temp_source;
        return true;
    }
    XrtErrorSnapshot *error = source->kind == XRT_FAILURE_TRY_ASSERT ? source->detail.assertion :
        source->kind == XRT_FAILURE_UNCAUGHT_ERROR ? source->detail.error : NULL;
    if (!error_snapshot_retain(error)) return false;
    if (source->kind == XRT_FAILURE_MESSAGE_PANIC && !xrt_managed_retain(source->detail.message.message))
        return false;
    XrtDeadlockReport *deadlock = NULL;
    if (source->kind == XRT_FAILURE_DEADLOCK) {
        deadlock = xr_malloc(sizeof(*deadlock));
        if (!deadlock) return false;
        *deadlock = *source->detail.deadlock;
    }
    if (!error_snapshot_retain(source->replaced)) {
        if (source->kind == XRT_FAILURE_MESSAGE_PANIC) xrt_managed_drop(source->detail.message.message);
        error_snapshot_drop(error);
        xr_free(deadlock);
        return false;
    }
    *empty = *source;
    if (deadlock) empty->detail.deadlock = deadlock;
    return true;
}

static void error_snapshot_drop(XrtErrorSnapshot *error) {
    if (error && atomic_fetch_sub_explicit(&error->references,1,memory_order_acq_rel) == 1) {
        XrtBillingOwner *billing=error->billing;
        if (error->plan) {
            xrt_value_drop(error->plan, error->payload);
            xrt_value_plan_drop(error->plan);
        }
        xrt_managed_metadata_free(billing,error,error->allocation);
        xrt_billing_owner_drop(billing);
    }
}

XR_FUNC bool xrt_execution_failure_sendable(const XrtExecutionFailure *failure) {
    return !failure->replaced || failure->replaced->sendable;
}

/* Keep publication atomic even when both the panic message and a
 * displaced error have owners. A local worker also needs the type proof. */
XR_FUNC XrtManagedStatus xrt_execution_failure_publish(const XrtExecutionFailure *failure,
    XrtBillingOwner *billing, bool parallel) {
    const XrtErrorSnapshot *error = failure->replaced;
    if (!xrt_execution_failure_sendable(failure)) return XRT_MANAGED_TRANSFER;
    if (!parallel) return XRT_MANAGED_OK;
    XrtManagedPublication graph = {.billing=billing};
    if (failure->kind == XRT_FAILURE_MESSAGE_PANIC)
        (void)xrt_managed_publication_add(&graph, failure->detail.message.message);
    if (graph.status == XRT_MANAGED_OK && error && error->plan)
        (void)xrt_value_prepare_publication(error->plan, error->payload, &graph);
    return xrt_managed_publication_commit(&graph);
}

static XrtManagedStatus error_snapshot_thaw(XrtErrorSnapshot *error) {
    return error && error->plan ? xrt_value_thaw(error->plan, error->payload) : XRT_MANAGED_OK;
}

/* At the final root boundary runtime literals must be copied before the
 * execution's backing storage retires. A nested Error? snapshot carries
 * its owning payload as detail.error, not as the panic's replacement. */
static XrtManagedStatus failure_part_thaw(XrtExecutionFailureKind kind, XrtExecutionFailureDetail *detail,
    XrtErrorSnapshot *replaced) {
    XrtManagedStatus status = error_snapshot_thaw(replaced);
    if (status != XRT_MANAGED_OK) return status;
    if (kind == XRT_FAILURE_UNCAUGHT_ERROR) return error_snapshot_thaw(detail->error);
    if (kind == XRT_FAILURE_MESSAGE_PANIC) return xrt_managed_thaw(&detail->message.message);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_execution_failure_thaw(XrtExecutionFailure *failure) {
    bool both = failure->kind == XRT_FAILURE_CLEANUP_DOUBLE;
    XrtManagedStatus status = failure_part_thaw(both ? failure->original_kind : failure->kind,
        &failure->detail, failure->replaced);
    if (status != XRT_MANAGED_OK || !both) return status;
    return failure_part_thaw(failure->cleanup.kind, &failure->cleanup.detail, failure->cleanup.replaced);
}

/* A business error whose propagation is running cleanup code. A panic in
 * that code replaces it, and a report of the panic names it. */
struct XrtReplacedError {
    struct XrtReplacedError *previous;
    XrtErrorSnapshot *error;
    XrtParkedCleanup parked;
};
/* Zero is the unlocked state on every platform. Only a task suspended
 * while propagating a business error, panic or cancellation parks here. */
static xr_lock_t parked_lock;
static XrtParkedCleanup *parked_chains;
XR_FUNC void xrt_cleanup_park(const void *task, XrtExec *exec) {
    XR_CHECK(task && (exec->replaced || exec->unwinding), "a suspended task parks its errors in flight");
    XrtParkedCleanup *chain = exec->unwinding ? &exec->unwinding->parked : &exec->replaced->parked;
    *chain = (XrtParkedCleanup){.task=task, .replaced=exec->replaced, .unwinding=exec->unwinding};
    exec->replaced = NULL;
    exec->unwinding = NULL;
    xr_lock_acquire(&parked_lock);
    chain->next = parked_chains;
    parked_chains = chain;
    xr_lock_release(&parked_lock);
}
XR_FUNC void xrt_cleanup_unpark(const void *task, XrtExec *exec) {
    XR_CHECK(task && !exec->replaced && !exec->unwinding, "a runner takes one parked cleanup at a time");
    xr_lock_acquire(&parked_lock);
    XrtParkedCleanup **link = &parked_chains;
    while (*link && (*link)->task != task) link = &(*link)->next;
    XrtParkedCleanup *chain = *link;
    if (chain) *link = chain->next;
    xr_lock_release(&parked_lock);
    XR_CHECK(chain, "a resumed task finds the errors it parked");
    exec->replaced = chain->replaced;
    exec->unwinding = chain->unwinding;
    *chain = (XrtParkedCleanup){0};
}
XR_FUNC XrtStatus xrt_fail_replace_typed_error(XrtExec *exec, const XrtValueImage *image,
    const uint8_t *metadata, size_t metadata_size, const void *error, size_t error_size,
    const XrtErrorClassPlans *plans) {
    XrtExecutionBinding *binding = exec_binding(exec);
    XR_CHECK(binding && binding->failure && exec->status >= XRT_STATUS_PANIC,
        "a cleanup replaces its business error only on a failure edge");
    if (exec->status != XRT_STATUS_PANIC) return exec->status;
    XrtErrorClassPlans native = {image, native_error_class_plan, xrt_native_error_sum_plan};
    XrtErrorSnapshot *snapshot = NULL;
    XrtManagedStatus status = error_snapshot_create(binding->strings, NULL, image, metadata, metadata_size,
        error, error_size, plans ? plans : &native, true, &snapshot);
    if (status != XRT_MANAGED_OK) {
        XrtExecutionFailure displaced = {0};
        xrt_exec_take(exec, &displaced);
        xrt_execution_failure_drop(&displaced);
        return xrt_fail_managed(exec, status, 0);
    }
    error_snapshot_drop(binding->failure->replaced);
    binding->failure->replaced = snapshot;
    return exec->status;
}
XRAY_API XrtStatus xrt_fail_replace_error(XrtExec *exec, const XrtValueImage *image,
    const uint8_t *metadata, size_t metadata_size, const void *error, size_t error_size) {
    return xrt_fail_replace_typed_error(exec, image, metadata, metadata_size, error, error_size, NULL);
}

XRAY_API const void *xrt_native_error_payload(const XrtManagedHeader *owner, const uint8_t *metadata,
    size_t metadata_size, size_t required_size, uint32_t source) {
    const XrtTaskResult *result = xrt_task_failure_snapshot_borrow(owner);
    const XrtErrorSnapshot *saved = result && result->kind == XRT_TASK_ERROR && result->failure &&
        result->failure->kind == XRT_FAILURE_UNCAUGHT_ERROR ? result->failure->detail.error : NULL;
    /* The sealed enum description includes the module, type arguments,
     * variant and field names, and resolved offsets. A union carries its
     * selected enum's description, independent of the outer union. */
    if (saved && saved->payload && metadata && metadata_size >= XR_ERROR_METADATA_HEADER_BYTES &&
        saved->nominal_size == metadata_size - XR_ERROR_METADATA_HEADER_BYTES &&
        !memcmp(saved->nominal, metadata + XR_ERROR_METADATA_HEADER_BYTES, saved->nominal_size) &&
        (!required_size || required_size == saved->payload_size)) return saved->payload;
    if (required_size) (void)xrt_fail_status(xrt_exec_current(), XR_XIR_VALUE_UNSUPPORTED, source);
    return NULL;
}

XRAY_API XrtManagedHeader *xrt_native_panic_info_replaced_error(const XrtManagedHeader *owner, uint32_t source) {
    const XrtTaskResult *result = xrt_task_failure_snapshot_borrow(owner);
    XR_CHECK(result && result->kind == XRT_TASK_PANIC, "replacedError reads a PanicInfo");
    if (!result->failure || !result->failure->replaced) return NULL;
    XrtExec *exec = xrt_exec_current();
    XrtExecutionBinding *binding = exec_binding(exec);
    XrtErrorSnapshot *saved = result->failure->replaced;
    XrtExecutionFailure failure = {.kind=XRT_FAILURE_UNCAUGHT_ERROR, .detail.error=saved};
    XrtTaskResult error = {.kind=XRT_TASK_ERROR, .value=saved->selected, .failure=&failure};
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = xrt_task_failure_snapshot(binding->tasks, error, &made);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
    return made;
}

XR_FUNC void xrt_execution_replaced_error_enter(const XrtValueImage *image, const uint8_t *metadata,
    size_t metadata_size, const void *error, size_t error_size, const XrtErrorClassPlans *plans) {
    XrtExec *exec = xrt_exec_current();
    XrtExecutionBinding *binding = exec_binding(exec);
    XrtReplacedError *entry = xr_malloc(sizeof(*entry));
    XrtErrorClassPlans native = {image, native_error_class_plan, xrt_native_error_sum_plan};
    XrtErrorSnapshot *snapshot = NULL;
    XrtManagedStatus status = entry ? error_snapshot_create(binding->strings, NULL, image, metadata, metadata_size,
        error, error_size, plans ? plans : &native, true, &snapshot) : XRT_MANAGED_OOM;
    if (status != XRT_MANAGED_OK) {
        xr_free(entry);
        (void)xrt_fail_managed(exec, status, 0);
        return;
    }
    *entry = (XrtReplacedError){.previous=exec->replaced, .error=snapshot};
    exec->replaced = entry;
}
XRAY_API void xrt_replaced_error_enter(const XrtValueImage *image, const uint8_t *metadata, size_t metadata_size,
    const void *error, size_t error_size) {
    xrt_execution_replaced_error_enter(image, metadata, metadata_size, error, error_size, NULL);
}
XRAY_API void xrt_replaced_error_leave(void) {
    XrtExec *exec = xrt_exec_current();
    XrtReplacedError *entry = exec->replaced;
    XRT_PROVEN(entry, "a cleanup leaves only an error it entered");
    exec->replaced = entry->previous;
    error_snapshot_drop(entry->error);
    xr_free(entry);
}
XR_FUNC void xrt_replaced_errors_drop(XrtExec *exec, XrtReplacedError *kept) {
    while (exec->replaced && exec->replaced != kept) {
        XrtReplacedError *entry = exec->replaced;
        exec->replaced = entry->previous;
        error_snapshot_drop(entry->error);
        xr_free(entry);
    }
}

XR_FUNC void xrt_execution_failure_drop(XrtExecutionFailure *failure) {
    if (!failure) return;
    const bool double_fault = failure->kind == XRT_FAILURE_CLEANUP_DOUBLE;
    XrtExecutionFailure cleanup = double_fault ? (XrtExecutionFailure){.kind=failure->cleanup.kind,
        .detail=failure->cleanup.detail, .temp_source=failure->cleanup.temp_source,
        .replaced=failure->cleanup.replaced} : (XrtExecutionFailure){0};
    const XrtExecutionFailureKind original = double_fault ? failure->original_kind : failure->kind;
    XrtManagedHeader *message = original == XRT_FAILURE_MESSAGE_PANIC ? failure->detail.message.message : NULL;
    XrtErrorSnapshot *error = NULL;
    if (original == XRT_FAILURE_TRY_ASSERT) error = failure->detail.assertion;
    if (original == XRT_FAILURE_UNCAUGHT_ERROR) error = failure->detail.error;
    XrtDeadlockReport *deadlock = original == XRT_FAILURE_DEADLOCK ? failure->detail.deadlock : NULL;
    error_snapshot_drop(failure->replaced);
    *failure = (XrtExecutionFailure){0};
    if (double_fault) xrt_execution_failure_drop(&cleanup);
    xr_free(deadlock);
    xrt_managed_drop(message);
    error_snapshot_drop(error);
}
XR_FUNC bool xrt_temp_failure_take(XrtTempFailure *received, XrtTempFailure *empty) {
    if (!received || !received->owner || !empty || empty->owner) return false;
    *empty = *received;
    received->owner = NULL;
    return true;
}
/* The receiver belongs to the root's thread: with a scheduler, other
 * runners only test whether a rollback failure has claimed it. */
static bool temp_receiver_taken(const XrtExecutionBinding *binding) {
    return binding->tasks ? atomic_load_explicit(&binding->tasks->temp_claimed, memory_order_acquire) :
        binding->temp->owner != NULL;
}
XR_FUNC XrtHostTempResult xrt_execution_receiving_admission(uint32_t source_id) {
    const XrtExecutionBinding *binding = current_execution;
    if (!binding || !binding->temp) return (XrtHostTempResult){.host=XR_OS_IO_UNSUPPORTED};
    XRT_PROVEN(source_id <= binding->map.count, "a receiving operation names a source of its execution");
    /* A rollback failure on another runner has already claimed the receiver:
     * the execution is ending and nothing more is received. */
    if (temp_receiver_taken(binding)) return (XrtHostTempResult){.managed=XRT_MANAGED_CLOSED};
    return (XrtHostTempResult){0};
}
XR_FUNC XrtStatus xrt_execution_link_result(XrtExec *exec, const XrtManagedHeader *path, bool follow,
    uint32_t source_id, XrtManagedHeader **empty) {
    XrtHostTempResult admitted = xrt_execution_receiving_admission(source_id);
    if (admitted.managed != XRT_MANAGED_OK)
        return xrt_fail_managed(exec, admitted.managed, source_id);
    /* An absent receiving binding has no place to publish a present answer,
     * so the query must not run at all. The caller reports the missing
     * binding rather than the host's empty optional. */
    if (admitted.host != XR_OS_IO_OK) return xrt_fail_status(exec, XR_XIR_VALUE_UNSUPPORTED, source_id);
    XrtHostLinkResult result = xrt_host_link_text_publish(path, follow, source_id, empty);
    if (exec->status != XRT_STATUS_OK) return exec->status;
    if (result.managed != XRT_MANAGED_OK) return xrt_fail_managed(exec, result.managed, source_id);
    if (result.host == XR_OS_IO_UNSUPPORTED) return xrt_fail_status(exec, XR_XIR_VALUE_UNSUPPORTED, source_id);
    if (xrt_host_link_fault(result.host, follow))
        return xrt_fail_status(exec, xrt_host_io_failure(result.host), source_id);
    return XRT_STATUS_OK;
}

XR_FUNC XrtStatus xrt_fail_temp_take(XrtExec *exec, XrtTempFailure *owned) {
    XrtExecutionBinding *binding = exec_binding(exec);
    XR_CHECK(binding && binding->temp &&
        owned && owned->owner && !owned->result.present && owned->result.rollback != XR_OS_IO_OK &&
        owned->source_id <= binding->map.count,
        "the synchronous temporary-path leaf transfers to its admitted receiving binding");
    XrtScheduler *tasks = binding->tasks;
    if (tasks && atomic_exchange_explicit(&tasks->temp_claimed, true, memory_order_acq_rel)) {
        /* Another task's rollback failure already ends the execution; this
         * one's retry follows it to the receiver, and this task fails. */
        xrt_sched_lock(tasks);
        xrt_host_temp_chain(&tasks->temp_orphans, owned->owner);
        xrt_sched_unlock(tasks);
        owned->owner = NULL;
        return xrt_fail_value(exec, (XrtValueFailure){.status=xrt_host_io_failure(owned->result.rollback),
            .source_id=owned->source_id});
    }
    XR_CHECK(!binding->temp->owner, "the receiver takes one rollback failure");
    *binding->temp = *owned;
    owned->owner = NULL;
    return xrt_fail_publish(exec, (XrtExecutionFailure){.kind=XRT_FAILURE_TEMP, .temp_source=owned->source_id});
}
XR_FUNC const XrtSourceLocation *xrt_execution_location(uint32_t source_id) {
    const XrtExecutionBinding *binding = current_execution;
    return binding && source_id && source_id <= binding->map.count ? &binding->map.locations[source_id - 1] : NULL;
}
XR_FUNC XrtStatus xrt_fail_deadlock_take(XrtExec *exec, XrtDeadlockReport **owned) {
    XR_CHECK(exec && owned && *owned, "a deadlock report ends the active execution");
    XrtDeadlockReport *report = *owned; *owned = NULL;
    return xrt_fail_publish(exec, (XrtExecutionFailure){.kind=XRT_FAILURE_DEADLOCK, .detail.deadlock=report});
}
XR_FUNC XrtStatus xrt_fail_message_take(XrtExec *exec, XrtManagedHeader **owned, uint32_t code,
    uint32_t source_id) {
    XrtExecutionBinding *binding = exec_binding(exec);
    XR_CHECK(binding && (code == 434 || code == 445) && source_id <= binding->map.count && owned && *owned,
        "message panic consumes a genuine String owner at its active source point");
    XrtManagedHeader *message = *owned; *owned = NULL;
    return xrt_fail_publish(exec, (XrtExecutionFailure){.kind=XRT_FAILURE_MESSAGE_PANIC,
        .detail.message={.code=code,.source_id=source_id,.message=message}});
}
XRAY_API XrtStatus xrt_assert_check(XrtExec *exec, uint8_t condition, const XrtStringBacking *message,
    uint32_t source_id) {
    XR_CHECK(condition <= 1 && message, "assertion operands are an evaluated Bool and genuine String borrow");
    if (condition) return XRT_STATUS_OK;
    XrtManagedHeader *owned = (XrtManagedHeader *)&message->managed;
    if (!xrt_managed_retain(owned)) return xrt_fail_managed(exec, XRT_MANAGED_REFCOUNT, source_id);
    return xrt_fail_message_take(exec, &owned, 445, source_id);
}
XRAY_API XrtStatus xrt_fail_bounds(XrtExec *exec, uint32_t source_id) {
    return xrt_fail_value(exec, (XrtValueFailure){.status=XR_XIR_VALUE_BOUNDS,.source_id=source_id});
}

typedef struct XrtExecutionHooks {
    XrtMetadataCloser close_metadata;
    const XrtHostExecutionControl *control;
    XrtTempFailure *temp;
    const XrtTestRetirementHook *retirement;
    XrtRootResultGuard *result_guard;
    XrtTestActionBudget test_budget;
    bool owns_process;
    /* A process-owning root whose host outlives the run still starts inside
     * a recovery boundary. */
    bool host_boundary;
} XrtExecutionHooks;

static XrtTestActionDeadline *current_test_deadline(void) {
    const XrtExecutionBinding *binding = current_execution;
    return binding && binding->test_deadline && binding->root_driver && !xrt_task_current(binding->tasks)
        ? binding->test_deadline : NULL;
}

static void test_deadline_observe(XrtTestActionDeadline *deadline, uint32_t source_id, uint64_t now) {
    if (!now || now > INT64_MAX || now < deadline->started_ns) {
        deadline->pending = (XrtExecutionFailure){.kind=XRT_FAILURE_HOST_CLOCK,
            .detail.clock={3, source_id, now > INT64_MAX ? XRT_CLOCK_OUT_OF_RANGE : XRT_CLOCK_READ_FAILED}};
    } else if (now - deadline->started_ns >= deadline->duration_ns) {
        deadline->pending = (XrtExecutionFailure){.kind=XRT_FAILURE_TEST_TIMEOUT,
            .detail.test_timeout_source=source_id};
    }
}

XR_FUNC bool xrt_test_action_deadline_begin_unwind(uint32_t source_id) {
    XrtTestActionDeadline *deadline = current_test_deadline();
    if (!deadline || !deadline->started_ns || deadline->pending.kind ||
        xrt_sched_cancel_masked(current_execution->tasks)) return false;
    XR_CHECK(source_id <= current_execution->map.count, "a deadline check uses an active source location");
    test_deadline_observe(deadline, source_id ? source_id : deadline->source_id, xr_time_monotonic_ns());
    return deadline->pending.kind != 0;
}

XR_FUNC XrtStatus xrt_test_action_deadline_fail(XrtExec *exec) {
    XrtTestActionDeadline *deadline = current_test_deadline();
    XR_CHECK(deadline && deadline->started_ns &&
        (deadline->pending.kind == XRT_FAILURE_TEST_TIMEOUT || deadline->pending.kind == XRT_FAILURE_HOST_CLOCK),
        "a test deadline publishes a latched cause after unwinding");
    return xrt_fail_rethrow_take(exec, &deadline->pending);
}

static XrtStatus test_deadline_start(XrtExec *exec, XrtTestActionDeadline *deadline) {
    uint64_t now = xr_time_monotonic_ns();
    if (!now || now > INT64_MAX) {
        /* No guest instruction has run and there is no lexical cleanup yet. */
        test_deadline_observe(deadline, deadline->source_id, now);
        return xrt_fail_rethrow_take(exec, &deadline->pending);
    }
    deadline->started_ns = now;
    return XRT_STATUS_OK;
}

/* A failure already recorded by the action keeps precedence; a latched
 * deadline is then discarded with the action's own failure. */
static XrtStatus test_deadline_finish(XrtExec *exec, XrtTestActionDeadline *deadline) {
    if (!deadline->pending.kind)
        test_deadline_observe(deadline, deadline->source_id, xr_time_monotonic_ns());
    deadline->started_ns = 0;
    if (!deadline->pending.kind) return XRT_STATUS_OK;
    if (exec->status != XRT_STATUS_OK) {
        xrt_execution_failure_drop(&deadline->pending);
        return exec->status;
    }
    return xrt_fail_rethrow_take(exec, &deadline->pending);
}

static void drop_guarded_result(const XrtExecutionHooks *hooks) {
    const XrtRootResultGuard *guard = hooks->result_guard;
    if (!guard) return;
    if (guard->owner) {
        XrtManagedHeader *owned = *guard->owner;
        *guard->owner = NULL;
        xrt_managed_drop(owned);
    } else if (guard->json_plan && *guard->json_plan) {
        XrtValuePlan *plan = *guard->json_plan;
        *guard->json_plan = NULL;
        xrt_value_drop(plan, guard->json_value);
        xrt_value_plan_drop(plan);
    }
}
/* Mutable managed-value state belongs to the caller of this setjmp function. */
static XrtExecutionStatus run_bound_tasks(const XrtSourceMap *map, XrtExecutionFailure *failure,
    XrtSynchronousRoot root, void *context, XrtValueRoot *strings, XrtExecutionHooks hooks, XrtScheduler *tasks,
    XrtTestActionDeadline *deadline) {
    jmp_buf target;
    /* A program's root is outside every recovery boundary; an embedding
     * host's root is one, so the host survives the execution's panics. */
    volatile bool pipe_pending = false;
    XrtExecutionBinding binding = {.exec={.recovery=hooks.owns_process && !hooks.host_boundary ? 0u : 1u},
        .worker_state=xrt_native_values_worker_state(strings), .map = *map, .previous = current_execution,
        .target = &target, .failure = failure, .pipe_pending=&pipe_pending, .strings = strings,
        .host_control = hooks.control, .temp = hooks.temp, .tasks = tasks,
        .result_guard = hooks.result_guard, .test_deadline = deadline, .root_driver = true};
    bind_execution(&binding);
    const XrtValueBinding previous_strings = xrt_value_root_bind((XrtValueBinding){.root=strings,.sources=map->count});
    XrtExecutionStatus result = XRT_EXECUTION_COMPLETED;
    if (XRT_SETJMP(target) == 0) {
        XrtManagedStatus started = XRT_MANAGED_OK;
        if (strings->track_live_values && !strings->managed) {
            XrtBillingOwner *billing = NULL;
            started = xrt_native_values_prepare(strings, &billing);
        }
        if (started == XRT_MANAGED_OK) started = xrt_sched_init(tasks);
        if (started == XRT_MANAGED_OK && deadline) (void)test_deadline_start(&binding.exec, deadline);
        if (started != XRT_MANAGED_OK) (void)xrt_fail_managed(&binding.exec, started, 0);
        else if (binding.exec.status == XRT_STATUS_OK) root(context);
        /* A root that failed returns with the failure pending. */
        if (started == XRT_MANAGED_OK && binding.exec.status == XRT_STATUS_OK) {
            xrt_sched_require_host_uninstalled(tasks);
            if (deadline) (void)test_deadline_finish(&binding.exec, deadline);
            XrtManagedStatus settled = binding.exec.status == XRT_STATUS_OK ?
                xrt_sched_settle(tasks) : XRT_MANAGED_OK;
            if (settled != XRT_MANAGED_OK && binding.exec.status == XRT_STATUS_OK)
                (void)xrt_fail_managed(&binding.exec, settled, 0);
            if (binding.exec.status == XRT_STATUS_OK && xrt_sched_live(tasks)) {
                if (xrt_sched_report_shutdown(&binding.exec, tasks) == XRT_STATUS_OK)
                    (void)xrt_sched_require_finished(&binding.exec, tasks);
            }
        }
        if (binding.exec.status != XRT_STATUS_OK) {
            if (deadline) deadline->started_ns = 0;
            landing_receive(&binding);
            landing_restore(tasks,0);
            result = XRT_EXECUTION_FAILURE;
        }
    } else {
        if (deadline) deadline->started_ns = 0;
        landing_receive(&binding);
        landing_restore(tasks,0);
        result = XRT_EXECUTION_FAILURE;
    }
    xrt_sched_dispose(tasks);
    /* Every runner has left: later rollback failures follow the first. */
    if (tasks->temp_orphans) {
        XR_CHECK(hooks.temp && hooks.temp->owner, "later rollback failures follow the first");
        xrt_host_temp_chain(&hooks.temp->owner, tasks->temp_orphans);
        tasks->temp_orphans = NULL;
    }
    /* The guarded result and a panic message outlive this execution, which
     * releases its immortal objects when its root and state retire. Every
     * other task has finished, so ordinary copies replace them in place. A
     * result that cannot be made independent is dropped while they live. */
    XrtManagedStatus thawed = XRT_MANAGED_OK;
    if (hooks.result_guard && hooks.result_guard->owner) {
        thawed = xrt_managed_thaw(hooks.result_guard->owner);
        if (thawed != XRT_MANAGED_OK) drop_guarded_result(&hooks);
    } else if (hooks.result_guard && hooks.result_guard->json_plan && *hooks.result_guard->json_plan) {
        if (result == XRT_EXECUTION_COMPLETED)
            thawed = xrt_value_thaw_json_result(*hooks.result_guard->json_plan, hooks.result_guard->json_value);
        if (result != XRT_EXECUTION_COMPLETED || thawed != XRT_MANAGED_OK) drop_guarded_result(&hooks);
    }
    if (thawed == XRT_MANAGED_OK && result == XRT_EXECUTION_FAILURE)
        thawed = xrt_execution_failure_thaw(failure);
    if (thawed != XRT_MANAGED_OK) {
        xrt_execution_failure_drop(failure);
        *failure = (XrtExecutionFailure){.kind=XRT_FAILURE_VALUE,
            .detail.value={.status=xrt_managed_value_status(thawed)}};
        result = XRT_EXECUTION_FAILURE;
    }
    /* The caller keeps its input whatever the outcome. When it cannot be
     * thawed, this execution's literals stay allocated so it stays valid. */
    if (hooks.result_guard && hooks.result_guard->input &&
        xrt_managed_thaw(hooks.result_guard->input) != XRT_MANAGED_OK)
        xrt_native_values_pin_literals(strings);
    if (hooks.retirement && hooks.retirement->retiring)
        hooks.retirement->retiring(hooks.retirement->context);
    XrOsIoStatus retired = xrt_value_root_drain_with(strings, hooks.close_metadata);
    bind_execution(binding.previous);
    (void)xrt_value_root_bind(previous_strings);
    if (result == XRT_EXECUTION_COMPLETED && retired != XR_OS_IO_OK) {
        *failure = (XrtExecutionFailure){.kind=XRT_FAILURE_VALUE,
            .detail.value={.status=xrt_host_io_failure(retired)}};
        result = XRT_EXECUTION_FAILURE;
    }
    if (result == XRT_EXECUTION_FAILURE) drop_guarded_result(&hooks);
    return result;
}

/* Bootstrap settings are read before there is an execution billing owner. */
static unsigned char environment_setting_context;

static XrOsIoStatus environment_setting_alloc(void *context, size_t bytes, void **output) {
    (void)context;
    void *memory = xr_malloc(bytes);
    if (!memory) return XR_OS_IO_OUT_OF_MEMORY;
    *output = memory;
    return XR_OS_IO_OK;
}

static void environment_setting_free(void *context, void *memory) {
    (void)context;
    xr_free(memory);
}

XR_FUNC char *xrt_environment_setting_read(const char *name) {
    const XrOsIoPolicy policy = {&environment_setting_context, environment_setting_alloc, environment_setting_free};
    char *setting = NULL;
    return xr_os_io_environment_get(&policy, name, &setting) == XR_OS_IO_OK ? setting : NULL;
}

XR_FUNC void xrt_environment_setting_release(char *setting) {
    xr_free(setting);
}

/* A decimal setting from the environment; zero when absent or malformed. */
static unsigned parse_environment_unsigned(const char *digits) {
    if (!digits) return 0;
    unsigned value = 0;
    for (; *digits; ++digits) {
        if (*digits < '0' || *digits > '9') return 0;
        unsigned digit = (unsigned)(*digits - '0');
        if (value > (UINT_MAX - digit) / 10) return 0;
        value = value * 10 + digit;
    }
    return value;
}

static unsigned environment_unsigned(const char *name) {
    char *setting = xrt_environment_setting_read(name);
    const unsigned value = parse_environment_unsigned(setting);
    xrt_environment_setting_release(setting);
    return value;
}

/* XRAY_WORKERS names the processor count. Without it, or with a value that
 * is not a positive decimal, the count follows the CPUs this process may use. */
/* The worker count the run names, used as given, or else the CPU limit's.
 * A count that follows the limit has room for every available CPU, and the
 * scheduler reads the limit again while the execution runs. */
static void configure_workers(XrtScheduler *tasks) {
    char *workers = xrt_environment_setting_read("XRAY_WORKERS");
    char *end = NULL;
    const long requested = workers && *workers ? strtol(workers, &end, 10) : 0;
    const bool valid = requested >= 1 && end && !*end;
    xrt_environment_setting_release(workers);
    if (valid) {
        tasks->requested_workers = (uint8_t)(requested > XR_MAX_WORKERS ? XR_MAX_WORKERS : requested);
        return;
    }
    XrOsCpuLimit cpus = xr_os_cpu_limit();
    tasks->requested_workers = xrt_sched_default_workers(cpus.available, cpus.limit);
    tasks->worker_capacity = xrt_sched_default_workers(cpus.available, cpus.available);
    tasks->cpu_limit = xr_os_cpu_limit;
}

static XrtExecutionStatus run_bound(const XrtSourceMap *map, XrtExecutionFailure *failure,
    XrtSynchronousRoot root, void *context, XrtValueRoot *strings, XrtExecutionHooks hooks) {
    XrtScheduler tasks = {.values=strings,.sources=map,
        .scheduler_seed=environment_unsigned("XRAY_SCHEDULER_SEED"),
        .alive_report_ms=environment_unsigned("XRAY_ALIVE_REPORT_MS"),
        .blocking_limits={.initial=environment_unsigned("XRAY_BLOCKING_THREADS"),
            .maximum=environment_unsigned("XRAY_BLOCKING_THREADS_MAX")},
        .owns_process=hooks.owns_process};
    configure_workers(&tasks);
    xrt_stack_execution(map, hooks.owns_process);
    /* Registration mutates state outside the setjmp-owning activation. */
    XrtRootResultGuard result_guard = {0};
    hooks.result_guard = &result_guard;
    XrtTestActionDeadline deadline = {.duration_ns=(uint64_t)hooks.test_budget.milliseconds * UINT64_C(1000000),
        .source_id=hooks.test_budget.source_id};
    return run_bound_tasks(map,failure,root,context,strings,hooks,&tasks,
        deadline.duration_ns ? &deadline : NULL);
}

static bool source_map_valid(const XrtSourceMap *map) {
    if (!map || (map->count == 0) != (map->locations == NULL) ||
        map->count > UINT32_MAX || map->count > SIZE_MAX / sizeof(*map->locations))
        return false;
    for (size_t i = 0; i < map->count; ++i) {
        const XrtSourceLocation *location = &map->locations[i];
        if (!location->path || !location->path_length || location->path_length == SIZE_MAX ||
            !location->line || !location->column)
            return false;
        if (!location->end_line && !location->end_column) continue;
        if (!location->end_line || !location->end_column || location->end_line < location->line ||
            (location->end_line == location->line && location->end_column < location->column))
            return false;
    }
    return true;
}

static bool execution_tracks_live_values(uint32_t flags) {
    XR_CHECK(!(flags & ~(uint32_t)(XRT_EXECUTION_TRACK_LIVE_VALUES | XRT_EXECUTION_HOST_BOUNDARY)),
        "unknown execution flags");
    return (flags & XRT_EXECUTION_TRACK_LIVE_VALUES) != 0;
}

XRAY_API void xrt_run_standalone_receiving_temp(const XrtSourceMap *map, XrtSynchronousRoot root,
    void *context, uint32_t flags) {
    XR_CHECK(root && source_map_valid(map), "A receiving standalone root requires a valid prepared map");
    xrt_io_standalone_begin();
    XrtValueRoot strings = {.track_live_values=execution_tracks_live_values(flags)};
    XrtExecutionFailure failure = {0};
    XrtTempFailure receiver = {0};
    const XrtExecutionHooks hooks = {.close_metadata=xr_os_io_file_metadata_close, .temp=&receiver,
        .owns_process=true, .host_boundary=(flags & XRT_EXECUTION_HOST_BOUNDARY) != 0};
    if (run_bound(map, &failure, root, context, &strings, hooks) == XRT_EXECUTION_FAILURE)
        native_failure_exit(map, &failure);
    /* A completed run owns no rollback obligation. */
    XR_CHECK(!receiver.owner, "a completed standalone run holds no temporary rollback");
}
XRAY_API void xrt_run_standalone(const XrtSourceMap *map, XrtSynchronousRoot root, void *context,
    uint32_t flags) {
    XR_CHECK(root && source_map_valid(map), "A standalone root requires a valid prepared source map");
    xrt_io_standalone_begin();
    XrtValueRoot strings = {.track_live_values=execution_tracks_live_values(flags)};
    XrtExecutionFailure failure = {0};
    /* A failed drain leaves the handle owned until standalone process exit. */
    const XrtExecutionHooks hooks = {.close_metadata=xr_os_io_file_metadata_close,
        .owns_process=true, .host_boundary=(flags & XRT_EXECUTION_HOST_BOUNDARY) != 0};
    if (run_bound(map, &failure, root, context, &strings, hooks) == XRT_EXECUTION_FAILURE)
        native_failure_exit(map, &failure);
}

typedef struct XrtStateInvocation {
    XrtSynchronousStateRoot root;
    void *context;
    XrtModuleState *state;
} XrtStateInvocation;

static void state_root_invoke(void *context) {
    const XrtStateInvocation *invocation = context;
    invocation->root(invocation->context, invocation->state);
}

XRAY_API void xrt_run_standalone_state(const XrtSourceMap *map, XrtSynchronousStateRoot root,
    void *context, const XrtModuleLayoutSpec *spec, uint32_t flags) {
    XR_CHECK(root && spec && source_map_valid(map), "A state root requires a prepared map and layout");
    xrt_io_standalone_begin();
    XrtValueRoot values = {.track_live_values=execution_tracks_live_values(flags)};
    XrtBillingOwner *billing = NULL;
    XrtModuleLayout *layout = NULL;
    XrtModuleState *state = NULL;
    XrtModuleStatus status = xrt_native_values_prepare(&values, &billing);
    if (status == XRT_MANAGED_OK)
        status = xrt_module_layout_new(billing, spec, (XrtManagedLease){0}, &layout);
    if (status == XRT_MANAGED_OK) status = xrt_module_state_new(layout, billing, &state);
    xrt_module_layout_drop(&layout);
    XrtExecutionFailure failure = {0};
    if (status != XRT_MANAGED_OK) {
        xrt_module_state_drop(&state);
        (void)xrt_value_root_drain(&values);
        failure.kind = XRT_FAILURE_VALUE;
        failure.detail.value.status = xrt_managed_value_status(status);
        native_failure_exit(map, &failure);
    }
    xrt_native_values_use_state(&values, state, spec->values);
    XrtStateInvocation invocation = {root, context, state};
    const XrtExecutionHooks hooks = {.close_metadata=xr_os_io_file_metadata_close,
        .owns_process=true, .host_boundary=(flags & XRT_EXECUTION_HOST_BOUNDARY) != 0};
    XrtExecutionStatus result = run_bound(map, &failure, state_root_invoke, &invocation, &values, hooks);
    xrt_module_state_drop(&state);
    if (result == XRT_EXECUTION_FAILURE) native_failure_exit(map, &failure);
}

XRAY_API void xrt_run_standalone_state_receiving_temp(const XrtSourceMap *map, XrtSynchronousStateRoot root,
    void *context, const XrtModuleLayoutSpec *spec, uint32_t flags) {
    XR_CHECK(root && spec && source_map_valid(map), "A receiving state root requires a prepared map and layout");
    xrt_io_standalone_begin();
    XrtValueRoot values = {.track_live_values=execution_tracks_live_values(flags)};
    XrtBillingOwner *billing = NULL;
    XrtModuleLayout *layout = NULL;
    XrtModuleState *state = NULL;
    XrtModuleStatus status = xrt_native_values_prepare(&values, &billing);
    if (status == XRT_MANAGED_OK)
        status = xrt_module_layout_new(billing, spec, (XrtManagedLease){0}, &layout);
    if (status == XRT_MANAGED_OK) status = xrt_module_state_new(layout, billing, &state);
    xrt_module_layout_drop(&layout);
    XrtExecutionFailure failure = {0};
    if (status != XRT_MANAGED_OK) {
        xrt_module_state_drop(&state);
        (void)xrt_value_root_drain(&values);
        failure.kind = XRT_FAILURE_VALUE;
        failure.detail.value.status = xrt_managed_value_status(status);
        native_failure_exit(map, &failure);
    }
    xrt_native_values_use_state(&values, state, spec->values);
    XrtStateInvocation invocation = {root, context, state};
    XrtTempFailure receiver = {0};
    const XrtExecutionHooks hooks = {.close_metadata=xr_os_io_file_metadata_close, .temp=&receiver,
        .owns_process=true, .host_boundary=(flags & XRT_EXECUTION_HOST_BOUNDARY) != 0};
    XrtExecutionStatus result = run_bound(map, &failure, state_root_invoke, &invocation, &values, hooks);
    xrt_module_state_drop(&state);
    if (result == XRT_EXECUTION_FAILURE) native_failure_exit(map, &failure);
    XR_CHECK(!receiver.owner, "a completed standalone run holds no temporary rollback");
}

XR_FUNC XrtExecutionStatus xrt_run_embedded(const XrtLocationOwner *locations,
    XrtExecutionFailure *failure, XrtSynchronousRoot root, void *context) {
    XrtValueRoot strings = {.implicit=true};
    XrtExecutionStatus status = xrt_run_embedded_owned(locations, failure, root, context, &strings);
    XR_CHECK(xrt_value_root_empty(&strings), "a local execution cannot retain a host handle past its lifetime");
    return status;
}
XR_FUNC XrtExecutionStatus xrt_run_embedded_owned(const XrtLocationOwner *locations,
    XrtExecutionFailure *failure, XrtSynchronousRoot root, void *context, XrtValueRoot *strings) {
    return xrt_run_embedded_owned_controlled(locations, failure, root, context, strings, NULL);
}
static XrtExecutionStatus run_embedded_owned(const XrtLocationOwner *locations,
    XrtExecutionFailure *failure, XrtSynchronousRoot root, void *context, XrtValueRoot *strings,
    XrtExecutionHooks hooks) {
    if (!locations || !failure || !root || !strings || !hooks.close_metadata ||
        (hooks.control && !hooks.control->current) || (hooks.temp && hooks.temp->owner) ||
        !xrt_native_values_prepared(strings))
        return XRT_EXECUTION_INVALID;
    for (const XrtExecutionBinding *active = current_execution; active; active = active->previous)
        if (active->strings == strings || (hooks.temp && active->temp == hooks.temp))
            return XRT_EXECUTION_INVALID;
    XrtSourceMap map = {xrt_locations_get(locations, 1), xrt_locations_count(locations), NULL, 0};
    return run_bound(&map, failure, root, context, strings, hooks);
}

XR_FUNC XrtExecutionStatus xrt_run_process_owned(const XrtLocationOwner *locations,
    XrtExecutionFailure *failure, XrtSynchronousRoot root, void *context, XrtValueRoot *strings,
    XrtTempFailure *receiver) {
    const XrtExecutionHooks hooks = {.close_metadata=xr_os_io_file_metadata_close, .temp=receiver,
        .owns_process=true};
    return run_embedded_owned(locations, failure, root, context, strings, hooks);
}

XR_FUNC XrtExecutionStatus xrt_run_embedded_owned_controlled(const XrtLocationOwner *locations,
    XrtExecutionFailure *failure, XrtSynchronousRoot root, void *context, XrtValueRoot *strings,
    const XrtHostExecutionControl *control) {
    const XrtExecutionHooks hooks = {.close_metadata=xr_os_io_file_metadata_close, .control=control};
    return run_embedded_owned(locations, failure, root, context, strings, hooks);
}
XR_FUNC XrtExecutionStatus xrt_run_embedded_owned_with_metadata_close(const XrtLocationOwner *locations,
    XrtExecutionFailure *failure, XrtSynchronousRoot root, void *context, XrtValueRoot *strings,
    XrtMetadataCloser close_metadata) {
    const XrtExecutionHooks hooks = {.close_metadata=close_metadata};
    return run_embedded_owned(locations, failure, root, context, strings, hooks);
}

XR_FUNC XrtExecutionStatus xrt_run_embedded_test_action(const XrtLocationOwner *locations,
    XrtExecutionFailure *failure, XrtSynchronousRoot root, void *context, XrtValueRoot *strings,
    XrtMetadataCloser close_metadata, const XrtTestRetirementHook *retirement,
    const XrtHostExecutionControl *control, XrtTestActionBudget budget) {
    if (budget.milliseconds > INT32_MAX || (budget.source_id &&
        (!budget.milliseconds || !locations || budget.source_id > xrt_locations_count(locations))))
        return XRT_EXECUTION_INVALID;
    const XrtExecutionHooks hooks = {.close_metadata=close_metadata, .control=control, .retirement=retirement,
        .test_budget=budget};
    return run_embedded_owned(locations, failure, root, context, strings, hooks);
}

struct XrtTestSession {
    XrtModuleLayout *layout;
    XrtModuleState *state;
    const XrtBillingOwner *monitoring_billing; /* Borrowed from State. */
    XrtValueRoot native_root;
    const XrtNativeTestFile *native_file;
    XrtLocationOwner *locations;
    XrtMetadataCloser close_metadata;
    bool active, initialized, initialization_failed;
};

XR_FUNC XrtManagedStatus xrt_test_session_create(const XrtModuleLayoutSpec *spec, XrtManagedLease code,
    bool track_live_values, XrtTestSession **output) {
    XRT_PROVEN(output && !*output, "a test session is created into an empty output");
    XrtTestSession *session = xr_calloc(1, sizeof(*session));
    if (!session) return XRT_MANAGED_OOM;
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (spec) {
        XrtBillingOwner *billing = NULL;
        status = xrt_billing_owner_new(NULL, SIZE_MAX, &billing);
        if (status == XRT_MANAGED_OK && track_live_values)
            status = xrt_billing_track_live_values(billing, NULL);
        if (status == XRT_MANAGED_OK)
            status = xrt_module_layout_new(billing, spec, code, &session->layout);
        if (status == XRT_MANAGED_OK)
            status = xrt_module_state_new(session->layout, billing, &session->state);
        if (status == XRT_MANAGED_OK && track_live_values) session->monitoring_billing = billing;
        if (billing) xrt_billing_owner_drop(billing);
    }
    if (status != XRT_MANAGED_OK) {
        xrt_test_session_free(&session);
        return status;
    }
    *output = session;
    return XRT_MANAGED_OK;
}

XR_FUNCDEF const XrtBillingOwner *xrt_test_session_monitoring_billing(const XrtTestSession *session) {
    return session->monitoring_billing;
}

XR_FUNC XrtExecutionStatus xrt_test_session_run(XrtTestSession *session, XrtTestSessionStep step,
    void *context) {
    if (!session || session->active || session->initialization_failed || !step)
        return XRT_EXECUTION_INVALID;
    session->active = true;
    XrtExecutionStatus status = XRT_EXECUTION_COMPLETED;
    if (!session->initialized) {
        status = step(context, session->layout, session->state, true);
        session->initialized = status == XRT_EXECUTION_COMPLETED;
        session->initialization_failed = !session->initialized;
    }
    if (status == XRT_EXECUTION_COMPLETED)
        status = step(context, session->layout, session->state, false);
    session->active = false;
    return status;
}

XR_FUNC XrOsIoStatus xrt_test_session_free(XrtTestSession **owner) {
    if (!owner || !*owner) return XR_OS_IO_OK;
    XrtTestSession *session = *owner;
    if (session->active) return XR_OS_IO_BAD_ARGUMENT;
    XrOsIoStatus status = session->close_metadata ?
        xrt_value_root_drain_with(&session->native_root, session->close_metadata) : XR_OS_IO_OK;
    if (status != XR_OS_IO_OK) return status;
    *owner = NULL;
    xrt_module_state_drop(&session->state);
    xrt_module_layout_drop(&session->layout);
    xrt_locations_release(session->locations);
    xr_free(session);
    return XR_OS_IO_OK;
}

XR_FUNC bool xrt_test_session_active(const XrtTestSession *session) {
    return session && session->active;
}

typedef struct XrtNativeTestAction {
    XrtTestSession *session;
    XrtExecutionFailure *failure;
    uint32_t action;
    const XrtTestRetirementHook *hook;
    const XrtHostExecutionControl *control;
    XrtNativeTestActionStage stage;
} XrtNativeTestAction;

static XrtExecutionStatus native_test_step(void *context, XrtModuleLayout *layout,
    XrtModuleState *state, bool initialize) {
    (void)layout;
    XrtNativeTestAction *action = context;
    action->stage = initialize ? XRT_NATIVE_TEST_INITIALIZATION : XRT_NATIVE_TEST_PREPARE;
    XrtTestSession *session = action->session;
    const XrtNativeTestFile *file = session->native_file;
    XrtValueRoot *root = &session->native_root;
    XrOsIoStatus closed = xrt_value_root_drain_with(root, session->close_metadata);
    if (closed != XR_OS_IO_OK) {
        *action->failure = (XrtExecutionFailure){.kind=XRT_FAILURE_VALUE,
            .detail.value={.status=xrt_host_io_failure(closed)}};
        return XRT_EXECUTION_FAILURE;
    }
    root->track_live_values = execution_tracks_live_values(file->flags);
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = session->monitoring_billing
        ? xrt_native_values_prepare_in_domain(root, session->monitoring_billing)
        : xrt_native_values_prepare(root, &billing);
    if (status != XRT_MANAGED_OK) {
        *action->failure = (XrtExecutionFailure){.kind=XRT_FAILURE_VALUE,
            .detail.value={.status=xrt_managed_value_status(status)}};
        return XRT_EXECUTION_FAILURE;
    }
    if (state) xrt_native_values_use_state(root, state, file->state->values);
    XrtStateInvocation invocation = {
        initialize ? file->initializer : file->actions[action->action], NULL, state};
    XrtTestActionBudget budget = {0};
    if (!initialize) {
        action->stage = XRT_NATIVE_TEST_INVOKE;
        if (file->deadlines) budget.milliseconds = file->deadlines[action->action].milliseconds;
    }
    return xrt_run_embedded_test_action(session->locations, action->failure, state_root_invoke,
        &invocation, root, session->close_metadata, initialize ? NULL : action->hook,
        initialize ? NULL : action->control, budget);
}

/* Each timed action names its own action entry; an untimed action names none. */
XR_UNUSED static bool test_deadlines_valid(const XrtNativeTestFile *file) {
    if (!file->deadlines) return true;
    for (uint32_t i = 0; i < file->action_count; ++i) {
        XrtNativeTestDeadline deadline = file->deadlines[i];
        if (deadline.milliseconds > INT32_MAX || (deadline.milliseconds ?
            !deadline.invoke || deadline.invoke != file->actions[i] : deadline.invoke != NULL)) return false;
    }
    return true;
}
XR_FUNC XrtManagedStatus xrt_test_session_create_native_with_metadata_close(const XrtNativeTestFile *file,
    XrtMetadataCloser close_metadata, XrtTestSession **output) {
    XRT_PROVEN(file && file->sources && file->initializer && file->actions && file->action_count &&
        close_metadata && output && !*output && test_deadlines_valid(file),
        "a compiled test file has sources, an initializer, actions and their deadlines");
    XrtTestSession *session = NULL;
    XrtManagedStatus status = xrt_test_session_create(file->state, (XrtManagedLease){0},
        execution_tracks_live_values(file->flags), &session);
    if (status != XRT_MANAGED_OK) return status;
    XrtLocationStatus located = xrt_locations_create(file->sources->locations, file->sources->count,
        &session->locations);
    if (located != XRT_LOCATION_OK) {
        xrt_test_session_free(&session);
        XRT_PROVEN(located != XRT_LOCATION_INVALID, "a compiled test file carries valid source locations");
        return located == XRT_LOCATION_OUT_OF_MEMORY ? XRT_MANAGED_OOM : XRT_MANAGED_LIMIT;
    }
    session->native_file = file;
    session->close_metadata = close_metadata;
    *output = session;
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_test_session_create_native(const XrtNativeTestFile *file,
    XrtTestSession **output) {
    return xrt_test_session_create_native_with_metadata_close(file, xr_os_io_file_metadata_close, output);
}

XR_FUNC XrtLocationOwner *xrt_test_session_locations(const XrtTestSession *session) {
    return session ? session->locations : NULL;
}

static XrtExecutionStatus run_native_test_action(XrtTestSession *session, uint32_t action,
    const XrtTestRetirementHook *hook, const XrtHostExecutionControl *control, XrtExecutionFailure *failure,
    XrtNativeTestActionStage *stage) {
    if (stage) *stage = XRT_NATIVE_TEST_REJECTED;
    const XrtNativeTestFile *file = session ? session->native_file : NULL;
    if (!file || action >= file->action_count || !file->actions[action] || !failure ||
        (control && !control->current)) return XRT_EXECUTION_INVALID;
    XrtNativeTestAction request = {session, failure, action, hook, control, XRT_NATIVE_TEST_REJECTED};
    XrtExecutionStatus status = xrt_test_session_run(session, native_test_step, &request);
    if (stage) *stage = request.stage;
    return status;
}

XR_FUNC XrtExecutionStatus xrt_test_session_run_native(XrtTestSession *session, uint32_t action,
    XrtExecutionFailure *failure) {
    return run_native_test_action(session, action, NULL, NULL, failure, NULL);
}

XR_FUNC XrtExecutionStatus xrt_test_session_run_native_detailed(XrtTestSession *session, uint32_t action,
    XrtExecutionFailure *failure, XrtNativeTestActionStage *stage) {
    return run_native_test_action(session, action, NULL, NULL, failure, stage);
}

XR_FUNC XrtExecutionStatus xrt_test_session_run_native_controlled(XrtTestSession *session, uint32_t action,
    const XrtHostExecutionControl *control, XrtExecutionFailure *failure) {
    return run_native_test_action(session, action, NULL, control, failure, NULL);
}

XR_FUNC XrtExecutionStatus xrt_test_session_run_native_with_retirement_hook(XrtTestSession *session,
    uint32_t action, const XrtTestRetirementHook *hook, XrtExecutionFailure *failure) {
    return run_native_test_action(session, action, hook, NULL, failure, NULL);
}
XR_FUNC XrtExecutionStatus xrt_run_embedded_receiving_temp(const XrtLocationOwner *locations,
    XrtExecutionFailure *failure, XrtSynchronousRoot root, void *context, XrtValueRoot *strings,
    XrtTempFailure *receiver) {
    if (!receiver) return XRT_EXECUTION_INVALID;
    const XrtExecutionHooks hooks = {.close_metadata=xr_os_io_file_metadata_close,
        .temp=receiver};
    return run_embedded_owned(locations, failure, root, context, strings, hooks);
}

XR_FUNC XrtStatus xrt_fail_output(XrtExec *exec, XrtIoResult failure, XrtOutputOperation operation,
    uint32_t source_id) {
    XR_CHECK(exec && failure.failed, "Output failure requires an active execution");
    return xrt_fail_publish(exec, (XrtExecutionFailure){.kind=XRT_FAILURE_OUTPUT,
        .detail.output=(XrtOutputFailure){failure, operation, source_id}});
}

static int panic_write(void *context, const void *bytes, size_t length) {
    (void)context;
    return !xrt_io_write(2, bytes, length).failed;
}

XR_FUNC bool xrt_test_timeout_format(const XrtSourceLocation *source, const XrValueFormatSink *sink) {
    static const char message[] = "[Test Timeout]";
    if (!sink || !xr_value_format_write(*sink, message, sizeof(message) - 1)) return false;
    if (source && source->path) {
        char position[48];
        int length = snprintf(position, sizeof(position), ":%" PRIu32 ":%" PRIu32 "-%" PRIu32 ":%" PRIu32,
            source->line, source->column, source->end_line, source->end_column);
        if (length <= 0 || (size_t)length >= sizeof(position) ||
            !xr_value_format_write(*sink, " at ", 4) ||
            !xr_value_format_write(*sink, source->path, source->path_length) ||
            !xr_value_format_write(*sink, position, (size_t)length)) return false;
    }
    return xr_value_format_write(*sink, "\n", 1);
}

XR_FUNC bool xrt_test_timeout_report(const XrtSourceLocation *source) {
    const XrValueFormatSink output = {NULL, panic_write};
    return xrt_test_timeout_format(source, &output);
}

static int error_snapshot_read(const void *context,XrValueFormatNode node,XrValueFormatView *view) {
    const XrtErrorSnapshot *failure=context;
    if (!node.type) {
        view->kind=XR_VALUE_FORMAT_ENUM;
        view->name=failure->name;
        view->name_size=failure->name_size;
        view->member=failure->variant;
        view->member_size=failure->variant_size;
        view->children=failure->fields;
        return 1;
    }
    if (node.type>failure->fields || node.value!=&failure->values[node.type-1]) return 0;
    return error_scalar_view(failure->values[node.type-1],view);
}

static int error_scalar_view(XrtErrorField scalar,XrValueFormatView *view) {
    if (scalar.rendered) {
        view->kind=XR_VALUE_FORMAT_LITERAL;
        view->name=scalar.text;
        view->name_size=scalar.size;
    } else if (scalar.type==XR_POD_SCALAR_COUNT) {
        view->kind=XR_VALUE_FORMAT_BYTES;
        view->bytes=(const unsigned char *)scalar.text;
        view->size=scalar.size;
        view->quote='"';
    } else if (scalar.type==XR_POD_BOOL) {
        view->kind=XR_VALUE_FORMAT_BOOL;
        view->unsigned_value=scalar.bits;
    } else if (scalar.type>=XR_POD_I8 && scalar.type<=XR_POD_I64) {
        XrPodLayout layout;
        if (!xr_pod_scalar_layout(scalar.type,&layout)) return 0;
        uint64_t bits=scalar.bits;
        if (layout.size<8 && bits & (UINT64_C(1)<<(layout.size*8-1)))
            bits|=UINT64_MAX<<(layout.size*8);
        memcpy(&view->signed_value,&bits,sizeof(bits));
        view->kind=XR_VALUE_FORMAT_SIGNED;
    } else if (scalar.type>=XR_POD_U8 && scalar.type<=XR_POD_U64) {
        view->kind=XR_VALUE_FORMAT_UNSIGNED;
        view->unsigned_value=scalar.bits;
    } else if (scalar.type==XR_POD_RUNE) {
        if (!xr_text_rune_is_scalar(scalar.bits)) return 0;
        view->size=xr_text_encode_rune((uint32_t)scalar.bits,view->scalar_bytes);
        view->kind=XR_VALUE_FORMAT_BYTES;
        view->bytes=view->scalar_bytes;
    } else if (scalar.type==XR_POD_F32 || scalar.type==XR_POD_F64) {
        if (!xr_float_to_decimal(scalar.type==XR_POD_F32 ? 32u : 64u,scalar.bits,
            (char *)view->scalar_bytes,sizeof(view->scalar_bytes),&view->size)) return 0;
        view->kind=XR_VALUE_FORMAT_BYTES;
        view->bytes=view->scalar_bytes;
    } else return 0;
    return 1;
}

static int error_snapshot_child(const void *context,XrValueFormatNode node,uint32_t index,XrValueFormatNode *child) {
    const XrtErrorSnapshot *failure=context;
    if (node.type || index>=failure->fields) return 0;
    *child=(XrValueFormatNode){&failure->values[index],index+1};
    return 1;
}

XR_FUNC const XrtSourceLocation *xrt_try_assert_location(const XrtTryAssertFailure *failure) {
    return failure && failure->location.path ? &failure->location : NULL;
}

XR_FUNC bool xrt_try_assert_value(const XrtTryAssertFailure *failure,XrtTryAssertValue *output) {
    if (!failure || !output) return false;
    *output=(XrtTryAssertValue){failure->metadata,failure->metadata_size,failure->selected,failure->fields};
    return true;
}

XR_FUNC bool xrt_try_assert_field(const XrtTryAssertFailure *failure,uint32_t field,uint32_t *scalar,uint64_t *bits) {
    if (!failure || field>=failure->fields || !scalar || !bits ||
        failure->values[field].type==XR_POD_SCALAR_COUNT || failure->values[field].rendered) return false;
    *scalar=(uint32_t)failure->values[field].type;
    *bits=failure->values[field].bits;
    return true;
}

XR_FUNC XrtManagedStatus xrt_try_assert_message_create(const XrtBackingTypes *types,
    const XrtTryAssertFailure *failure, XrtManagedHeader **empty) {
    XrValueFormatReader reader = {failure,error_snapshot_read,error_snapshot_child};
    return xrt_string_backing_format_prefixed_create(types, reader, (XrValueFormatNode){failure,0},
        XR_XIR_TRY_ASSERT_MESSAGE, empty);
}
XR_FUNC bool xrt_try_assert_format(const XrtTryAssertFailure *failure, const XrValueFormatSink *sink) {
    XrValueFormatReader reader={failure,error_snapshot_read,error_snapshot_child};
    return failure && sink && xr_value_format_try_assert(reader,(XrValueFormatNode){failure,0},*sink);
}
XR_FUNC bool xrt_uncaught_error_format(const XrtErrorSnapshot *failure, const XrValueFormatSink *sink) {
    XrValueFormatReader reader={failure,error_snapshot_read,error_snapshot_child};
    return failure && sink && xr_value_format_uncaught(reader,(XrValueFormatNode){failure,0},*sink,0,0);
}
XR_FUNC bool xrt_replaced_error_format(const XrtErrorSnapshot *error, const XrValueFormatSink *sink) {
    XrValueFormatReader reader={error,error_snapshot_read,error_snapshot_child};
    return error && sink && xr_value_format_text(*sink,"[Replaced Error] ") &&
        xr_value_format_value(reader,(XrValueFormatNode){error,0},*sink,0) && xr_value_format_text(*sink,"\n");
}
XR_FUNC bool xrt_try_assert_report(const XrtTryAssertFailure *failure) {
    return xrt_try_assert_format(failure,&(XrValueFormatSink){NULL,panic_write});
}
XR_FUNC bool xrt_uncaught_error_report(const XrtErrorSnapshot *failure) {
    return xrt_uncaught_error_format(failure,&(XrValueFormatSink){NULL,panic_write});
}
XR_FUNC bool xrt_message_panic_format(uint32_t code, const char *message, size_t length,
    const XrtSourceLocation *source, const XrValueFormatSink *sink) {
    if (!sink || !xr_value_format_panic(*sink, code, 0, 0, 0, 1, (const uint8_t *)message, length, 0)) return false;
    if (code != 445 || !source) return true;
    char position[48];
    int written = snprintf(position, sizeof(position), ":%u:%u\n", source->line, source->column);
    return written > 0 && (size_t)written < sizeof(position) &&
        xr_value_format_write(*sink, "    at ", 7) && xr_value_format_write(*sink, source->path, source->path_length) &&
        xr_value_format_write(*sink, position, (size_t)written);
}
XR_FUNC bool xrt_typed_panic_format(const XrtArithmeticPanic *panic, const XrValueFormatSink *sink) {
    const char *message = panic->static_message;
    return xr_value_format_panic(*sink, panic->code, 0, 0, 0, message != NULL,
        (const uint8_t *)message, message ? strlen(message) : 0, 0);
}

XR_FUNC bool xrt_message_panic_report(uint32_t code, const char *message, size_t length,
    const XrtSourceLocation *source) {
    return xrt_message_panic_format(code, message, length, source, &(XrValueFormatSink){NULL, panic_write});
}
/* Reports a panic that no recovery boundary takes, on standard error. */
static const XrtSourceLocation *panic_source(const XrtSourceMap *map, uint32_t id) {
    return id && id <= map->count ? &map->locations[id - 1] : NULL;
}
static void panic_format(const XrtSourceMap *map, const XrtExecutionFailure *failure, const XrValueFormatSink *sink) {
    bool written;
    switch (failure->kind) {
    case XRT_FAILURE_NULL_UNWRAP:
        written = xrt_null_unwrap_format(panic_source(map, failure->detail.panic.source_id), sink);
        break;
    case XRT_FAILURE_VALUE:
        written = xrt_value_failure_format(failure->detail.value.status,
            panic_source(map, failure->detail.value.source_id),
            panic_source(map, failure->detail.value.directory_close_source_id), sink);
        break;
    case XRT_FAILURE_TRY_ASSERT:
        written = xrt_try_assert_format(failure->detail.assertion, sink);
        break;
    case XRT_FAILURE_MESSAGE_PANIC: {
        const XrtStringBacking *message = (const XrtStringBacking *)failure->detail.message.message;
        written = xrt_message_panic_format(failure->detail.message.code, message->bytes, message->length,
            panic_source(map, failure->detail.message.source_id), sink);
        break;
    }
    default:
        XR_CHECK(failure->kind == XRT_FAILURE_TYPED_PANIC, "Native failure has a known physical carrier");
        written = xrt_typed_panic_format(&failure->detail.panic, sink);
        break;
    }
    if (!written) {
        static const char fallback[] = "XR_RUN_6005: cannot render uncaught panic\n";
        (void)xrt_io_write(2, fallback, sizeof(fallback) - 1);
    }
}
/* A double fault reports each panic under its own tag. */
typedef struct PanicRelabel {
    const char *tag;
    bool first;
} PanicRelabel;
static int panic_relabel_write(void *context, const void *bytes, size_t length) {
    static const char uncaught[] = "[Uncaught Panic]";
    PanicRelabel *relabel = context;
    if (relabel->first) {
        relabel->first = false;
        if (length >= sizeof(uncaught) - 1 && !memcmp(bytes, uncaught, sizeof(uncaught) - 1)) {
            if (!panic_write(NULL, relabel->tag, strlen(relabel->tag))) return 0;
            bytes = (const char *)bytes + sizeof(uncaught) - 1;
            length -= sizeof(uncaught) - 1;
        }
    }
    return !length || panic_write(NULL, bytes, length);
}

/* The first thread to end the process reports; any other waits for the exit. */
static void fatal_claim(void) {
    static _Atomic(bool) claimed;
    if (atomic_exchange_explicit(&claimed, true, memory_order_acq_rel))
        for (;;) xr_time_sleep_ms(1000);
}

/* A panic outside every recovery boundary ends the program where it happens:
 * nothing unwinds and no defer runs, and output already written stays. */
static XR_NORET void panic_fatal(XrtExecutionBinding *binding, const XrtExec *exec) {
    fatal_claim();
    (void)xrt_io_flush_stdout();
    /* A panic in cleanup code that cancellation is unwinding is a double
     * fault. One that a business error's propagation is running replaces
     * that error, which the report names. */
    if (cancellation_unwinding(binding)) {
        PanicRelabel fatal = {"[Fatal Cleanup]", true};
        panic_format(&binding->map, binding->failure, &(XrValueFormatSink){&fatal, panic_relabel_write});
        static const char prior[] = "[Prior Cancellation]\n";
        (void)xrt_io_write(2, prior, sizeof(prior) - 1);
        _Exit(XR_ERROR_CORE_DEFER_THROW_EXIT);
    }
    const XrValueFormatSink sink = {NULL, panic_write};
    panic_format(&binding->map, binding->failure, &sink);
    if (exec->replaced && !xrt_replaced_error_format(exec->replaced->error, &sink)) {
        static const char fallback[] = "XR_RUN_6005: cannot render the replaced error\n";
        (void)xrt_io_write(2, fallback, sizeof(fallback) - 1);
    }
    if (binding->fatal_observer) binding->fatal_observer(binding->fatal_context, binding->failure);
    _Exit(1);
}

static XR_NORET void native_failure_exit(const XrtSourceMap *map, XrtExecutionFailure *failure);
/* A failure that would leave cleanup code a landing runs is a double fault:
 * a panic reports itself and the failure being unwound, and the process
 * ends without running more Xray code. Any other failure ends it as it
 * would at its root. */
static XR_NORET void unwind_fault(XrtExecutionBinding *binding, const XrtExec *exec) {
    if (exec->status != XRT_STATUS_PANIC) failure_fatal(binding);
    fatal_claim();
    (void)xrt_io_flush_stdout();
    PanicRelabel fatal = {"[Fatal Cleanup]", true};
    panic_format(&binding->map, binding->failure, &(XrValueFormatSink){&fatal, panic_relabel_write});
    const XrtUnwind *prior = exec->unwinding;
    if (prior->status == XRT_STATUS_CANCEL) {
        static const char cancelled[] = "[Prior Cancellation]\n";
        (void)xrt_io_write(2, cancelled, sizeof(cancelled) - 1);
    } else {
        PanicRelabel previous = {"[Prior Panic]", true};
        panic_format(&binding->map, &prior->failure, &(XrValueFormatSink){&previous, panic_relabel_write});
    }
    _Exit(XR_ERROR_CORE_DEFER_THROW_EXIT);
}

static XR_NORET void failure_fatal(XrtExecutionBinding *binding) {
    fatal_claim();
    (void)xrt_io_flush_stdout();
    native_failure_exit(&binding->map, binding->failure);
}

static const XrtSourceLocation *execution_source(const XrtSourceMap *map, uint32_t id) {
    return id && id <= map->count ? &map->locations[id - 1] : NULL;
}

static bool cleanup_cause_location(XrValueFormatSink sink, const XrtSourceLocation *source) {
    if (!source) return true;
    char position[48];
    int written = snprintf(position, sizeof(position), ":%u:%u\n", source->line, source->column);
    return written > 0 && (size_t)written < sizeof(position) && xr_value_format_write(sink, "    at ", 7) &&
        xr_value_format_write(sink, source->path, source->path_length) && xr_value_format_write(sink, position, (size_t)written);
}

static bool cleanup_cause_format(const XrtSourceMap *map, XrtExecutionFailureKind kind,
    XrtExecutionFailureDetail detail, uint32_t temp_source, const XrValueFormatSink *sink) {
    switch (kind) {
    case XRT_FAILURE_VALUE:
        return xrt_value_failure_format(detail.value.status, execution_source(map,detail.value.source_id),
            execution_source(map,detail.value.directory_close_source_id), sink);
    case XRT_FAILURE_TYPED_PANIC:
        return xrt_typed_panic_format(&detail.panic, sink) &&
            cleanup_cause_location(*sink, execution_source(map, detail.panic.source_id));
    case XRT_FAILURE_MESSAGE_PANIC: {
        const XrtStringBacking *message = (const XrtStringBacking *)detail.message.message;
        return xrt_message_panic_format(detail.message.code, message->bytes, message->length, NULL, sink) &&
            cleanup_cause_location(*sink, execution_source(map, detail.message.source_id));
    }
    case XRT_FAILURE_NULL_UNWRAP:
        return xrt_null_unwrap_format(execution_source(map, detail.panic.source_id), sink);
    case XRT_FAILURE_OUTPUT:
        if (detail.output.io.broken_pipe)
            return xr_value_format_text(*sink, "xray: output pipe closed\n") &&
                cleanup_cause_location(*sink, execution_source(map, detail.output.source_id));
        return xrt_output_failure_format(map, detail.output, sink);
    case XRT_FAILURE_HOST_CLOCK: return xrt_clock_failure_format(map, detail.clock, sink);
    case XRT_FAILURE_TRY_ASSERT: return xrt_try_assert_format(detail.assertion, sink);
    case XRT_FAILURE_UNCAUGHT_ERROR: return xrt_uncaught_error_format(detail.error, sink);
    case XRT_FAILURE_TEMP: return xrt_temp_failure_format(execution_source(map, temp_source), sink);
    case XRT_FAILURE_DEADLOCK: return xrt_deadlock_format(detail.deadlock, sink);
    case XRT_FAILURE_TEST_TIMEOUT: return xrt_test_timeout_format(execution_source(map, detail.test_timeout_source), sink);
    case XRT_FAILURE_CLEANUP_DOUBLE: return false;
    }
    return false;
}

static bool cleanup_failure_format(const XrtSourceMap *map, const XrtExecutionFailure *failure, const XrValueFormatSink *sink) {
    return sink && xr_value_format_text(*sink, "xray: double fault in cleanup\nOriginal failure:\n") &&
        cleanup_cause_format(map, failure->original_kind, failure->detail, failure->temp_source, sink) &&
        xr_value_format_text(*sink, "Cleanup failure:\n") &&
        cleanup_cause_format(map, failure->cleanup.kind, failure->cleanup.detail, failure->cleanup.temp_source, sink);
}

XR_FUNC bool xrt_execution_cleanup_failure_format(const XrtLocationOwner *locations, const XrtExecutionFailure *failure,
    const XrValueFormatSink *sink) {
    if (!failure || failure->kind != XRT_FAILURE_CLEANUP_DOUBLE) return false;
    const XrtSourceMap map = {xrt_locations_get(locations, 1), xrt_locations_count(locations), NULL, 0};
    return cleanup_failure_format(&map, failure, sink);
}

XR_FUNC void xrt_execution_cleanup_failure_report(const XrtLocationOwner *locations, const XrtExecutionFailure *failure) {
    (void)xrt_execution_cleanup_failure_format(locations, failure, &(XrValueFormatSink){NULL, panic_write});
}

static XR_NORET void native_failure_exit(const XrtSourceMap *map, XrtExecutionFailure *failure) {
    if (failure->kind == XRT_FAILURE_CLEANUP_DOUBLE) {
        (void)cleanup_failure_format(map, failure, &(XrValueFormatSink){NULL, panic_write});
        xrt_execution_failure_drop(failure);
        _Exit(70);
    }
    if (failure->kind == XRT_FAILURE_TEMP) {
        uint32_t id = failure->temp_source;
        xrt_temp_failure_report(id && id <= map->count ? &map->locations[id - 1] : NULL);
        _Exit(1);
    }
    if (failure->kind == XRT_FAILURE_OUTPUT)
        xrt_output_exit(map, failure->detail.output.io,
            failure->detail.output.operation, failure->detail.output.source_id);
    if (failure->kind == XRT_FAILURE_HOST_CLOCK) xrt_clock_exit(map, failure->detail.clock);
    if (failure->kind==XRT_FAILURE_UNCAUGHT_ERROR) {
        if (!xrt_uncaught_error_report(failure->detail.error)) {
            static const char fallback[]="XR_RUN_6005: cannot render uncaught error\n";
            (void)xrt_io_write(2,fallback,sizeof(fallback)-1);
        }
        xrt_execution_failure_drop(failure);
        _Exit(1);
    }
    if (failure->kind == XRT_FAILURE_DEADLOCK) {
        if (!xrt_deadlock_report(failure->detail.deadlock)) {
            static const char fallback[] = "XR_RUN_6005: cannot render deadlock\n";
            (void)xrt_io_write(2, fallback, sizeof(fallback) - 1);
        }
        xrt_execution_failure_drop(failure);
        _Exit(1);
    }
    panic_format(map, failure, &(XrValueFormatSink){NULL, panic_write});
    xrt_execution_failure_drop(failure);
    _Exit(1);
}

XRAY_API XrtStatus xrt_fail_null_unwrap(XrtExec *exec, uint32_t source_id) {
    XrtExecutionBinding *binding = exec_binding(exec);
    XR_CHECK(binding && source_id <= binding->map.count,
        "Null unwrap uses the active execution and its actual source point");
    return xrt_fail_publish(exec, (XrtExecutionFailure){.kind=XRT_FAILURE_NULL_UNWRAP,
        .detail.panic=(XrtArithmeticPanic){.code=413, .source_id=source_id}});
}

XRAY_API bool xrt_range_valid(int64_t start, int64_t end, int64_t length, uint32_t source_id) {
    if (XR_LIKELY(xr_range_valid(start, end, length))) return true;
    (void)xrt_fail_value(xrt_exec_current(), (XrtValueFailure){.status=XR_XIR_VALUE_BOUNDS, .source_id=source_id});
    return false;
}

/* message is process-lifetime text, or NULL for the default of code. */
XR_FUNC XrtStatus xrt_fail_static(XrtExec *exec, uint32_t code, const char *message, uint32_t source_id) {
    XrtExecutionBinding *binding = exec_binding(exec);
    XR_CHECK(binding && source_id <= binding->map.count &&
        (code == 420 || code == 421 || code == 422 || code == 431 || code == XR_ERR_ITERATOR_EXHAUSTED ||
         code == XR_ERR_STRING_SLICE_RANGE || code == XR_ERR_CORO_CHANNEL_CLOSED || code == XR_ERR_CORO_DEADLOCK ||
         code == XR_ERR_MOD_UNINITIALIZED || (code == XR_ERR_INDEX_OUT_OF_BOUNDS && message)),
        "Typed panic requires an active execution, admitted code and source id");
    return xrt_fail_publish(exec, (XrtExecutionFailure){.kind=XRT_FAILURE_TYPED_PANIC,
        .detail.panic=(XrtArithmeticPanic){.code=code, .source_id=source_id, .static_message=message}});
}
XRAY_API_NORET void xrt_exec_leave(XrtExec *exec) {
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    /* A leave without a failure is a defect of generated code or of the
     * runtime. The report names the context first, so a failure seen only
     * on a machine that is not at hand still says which path reached it. */
    if (XR_UNLIKELY(!exec || exec->status == XRT_STATUS_OK)) {
        const XrtExecutionBinding *binding = exec ? exec_binding(exec) : NULL;
        const XrtTask *t = binding && binding->tasks ? xrt_task_current(binding->tasks) : NULL;
        fprintf(stderr, "[Diagnostic] leave without a failure: bound %d, current %d, recovery %u, unwinding %d, "
            "replaced %d, task %u, pending failure kind %d\n", binding != NULL, binding == current_execution,
            exec ? (unsigned)exec->recovery : 0u, exec && exec->unwinding != NULL, exec && exec->replaced != NULL,
            t ? (unsigned)t->id : 0u, binding && binding->failure ? (int)binding->failure->kind : -1);
    }
#endif
    XRT_PROVEN(exec && exec->status != XRT_STATUS_OK, "generated code leaves only with a recorded failure");
    xrt_exec_raise(exec);
}
XRAY_API XrtStatus xrt_fail_typed(XrtExec *exec, uint32_t code, uint32_t source_id) {
    return xrt_fail_static(exec, code, NULL, source_id);
}
XRAY_API XrtStatus xrt_fail_arithmetic(XrtExec *exec, uint32_t code, uint32_t source_id) {
    XR_CHECK(code == 420 || code == 421 || code == 422, "arithmetic operations use their admitted panic codes");
    return xrt_fail_typed(exec, code, source_id);
}

static XrtStatus clock_fail(XrtExec *exec, uint32_t kind, uint32_t source_id, XrtHostClockReason reason) {
    return xrt_fail_publish(exec, (XrtExecutionFailure){.kind=XRT_FAILURE_HOST_CLOCK,
        .detail.clock=(XrtHostClockFailure){kind, source_id, reason}});
}
XRAY_API XrtStatus xrt_native_rune_from_i64(XrtExec *exec, int64_t value, uint32_t source_id, uint64_t *out) {
    if (value < 0 || value > UINT32_MAX || !xr_text_rune_is_scalar((uint32_t)value))
        return xrt_fail_typed(exec, 422, source_id);
    *out = (uint32_t)value;
    return XRT_STATUS_OK;
}

XR_FUNC XrtStatus xrt_fail_timer_clock(XrtExec *exec, uint32_t source_id) {
    return clock_fail(exec, 3, source_id, XRT_CLOCK_READ_FAILED);
}
/* Zero with the failure recorded in exec when the host clock cannot answer. */
static int64_t clock_read(XrtExec *exec, uint32_t kind, uint32_t source_id) {
    const XrtExecutionBinding *binding = exec_binding(exec);
    XR_CHECK(binding && kind >= 1 && kind <= 3 && source_id <= binding->map.count,
        "Clock reads require an active execution, registered kind and source id");
    uint64_t reading = kind == 1 ? xr_time_realtime_ns() : kind == 2 ?
        xr_time_process_cpu_ns() : xr_time_monotonic_ns();
    if (reading <= INT64_MAX && (reading || kind == 2)) return (int64_t)reading;
    (void)clock_fail(exec, kind, source_id,
        reading > INT64_MAX ? XRT_CLOCK_OUT_OF_RANGE : XRT_CLOCK_READ_FAILED);
    return 0;
}
XRAY_API int64_t xrt_clock_realtime_nanos(uint32_t source_id) {
    return clock_read(xrt_exec_current(), 1, source_id);
}
XRAY_API int64_t xrt_clock_process_cpu_nanos(uint32_t source_id) {
    return clock_read(xrt_exec_current(), 2, source_id);
}
XRAY_API int64_t xrt_clock_monotonic_nanos(uint32_t source_id) {
    return clock_read(xrt_exec_current(), 3, source_id);
}
XRAY_API void xrt_sys_thread_yield(uint32_t source_id) {
    (void)source_id;
    xr_thread_yield();
}

XRAY_API void xrt_native_mem_fence(int64_t ordering) {
    xr_sync_core_fence(ordering);
}

XRAY_API int64_t xrt_os_cpu_count(uint32_t source_id) {
    const XrtExecutionBinding *binding = current_execution;
    XR_CHECK(binding && source_id <= binding->map.count,
        "CPU count queries require an active execution and registered source id");
    return (int64_t)xr_os_cpu_count();
}

XRAY_API int64_t xrt_clock_utc_offset_at(int64_t seconds, uint32_t source_id) {
    const XrtExecutionBinding *binding = current_execution;
    XR_CHECK(binding && source_id <= binding->map.count,
        "UTC offset queries require an active execution and registered source id");
    int64_t minutes = 0;
    if (xr_time_utc_offset_at(seconds, &minutes)) return minutes;
    (void)clock_fail(xrt_exec_current(), 4, source_id, XRT_CLOCK_OUT_OF_RANGE);
    return 0;
}
