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
    XrtModuleState *worker_state;
    XrtSourceMap map;
    const struct XrtExecutionBinding *previous;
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
    bool root_driver;
} XrtExecutionBinding;

static XR_THREAD_LOCAL const XrtExecutionBinding *current_execution;
/* Temporary local owners belong to the execution on the current thread
 * until the generated continuation is ready to publish. */
static XR_THREAD_LOCAL struct {
    const XrtExecutionBinding *binding;
    XrtTaskLocalOwners owners;
    XrtTaskHandle inline_slots[XRT_TASK_LOCAL_OWNER_INLINE];
} task_transit;
static XR_THREAD_LOCAL struct {
    const XrtExecutionBinding *binding;
    XrtTaskFrameDrop drop;
    void *frame;
} step_transit;
XR_DATADEF XR_THREAD_LOCAL XrtScheduler *xrt_bound_tasks;

static void step_transit_clear(void) {
    step_transit.binding = NULL;
    step_transit.drop = NULL;
    step_transit.frame = NULL;
}

XRAY_API void xrt_native_task_stage_step(const XrtTaskStep *step) {
    XR_CHECK(current_execution && current_execution->tasks && !step_transit.binding &&
        step && step->wait_for && step->resume && step->drop_frame && step->frame,
        "the current landing protects one unpublished continuation");
    step_transit.binding = current_execution;
    step_transit.drop = step->drop_frame;
    step_transit.frame = step->frame;
}

XRAY_API void xrt_native_task_publish_step(const XrtTaskStep *step) {
    XR_CHECK(step_transit.binding && step_transit.binding == current_execution &&
        step && step->drop_frame == step_transit.drop && step->frame == step_transit.frame,
        "the current activation publishes its own continuation");
    step_transit_clear();
}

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

XRAY_API void xrt_native_task_local_owners_reserve(uint32_t count, uint32_t source) {
    XR_CHECK(current_execution && current_execution->tasks &&
        count && count <= XRT_TASK_LOCAL_OWNER_MAX &&
        (!task_transit.binding || (task_transit.binding == current_execution && task_transit.owners.count == count)),
        "an execution activation protects its own temporary Task owners");
    if (!task_transit.binding) {
        XrtTaskHandle *slots = task_transit.inline_slots;
        if (count > sizeof(task_transit.inline_slots) / sizeof(*slots))
            slots = xrt_native_task_frame_allocate((size_t)count * sizeof(*slots), source);
        task_transit.owners = (XrtTaskLocalOwners){slots, count};
        task_transit.binding = current_execution;
    }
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
static void bind_execution(const XrtExecutionBinding *binding) {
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
    if (step_transit.binding && step_transit.binding == current_execution) {
        XrtTaskFrameDrop drop = step_transit.drop;
        void *frame = step_transit.frame;
        step_transit_clear();
        drop(frame);
    }
    if (task_transit.binding && task_transit.binding == current_execution) {
        xrt_sched_local_owners_drop(tasks, task_transit.owners);
        local_task_transit_reset();
    }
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
    const XrtExecutionBinding binding = {.worker_state=xrt_native_values_worker_state(loan->values),
        .map=loan->map,.target=&target,.failure=failure,.pipe_pending=&pipe_pending,.strings=loan->values,
        .host_control=loan->host_control,.temp=loan->temp,.tasks=loan->tasks};
    const XrtStdoutBinding previous_stdout = xrt_stdout_get_guard();
    const XrtValueBinding previous_values = xrt_value_root_bind((XrtValueBinding){.root=loan->values,
        .sources=loan->map.count,.frames=frames,.metadata=metadata});
    xrt_stdout_set_guard(loan->stdout_guard.guard,loan->stdout_guard.context);
    bind_execution(&binding);
    const uint32_t depth = landing_depth(loan->tasks);
    bool completed;
    if (XRT_SETJMP(target) == 0) {
        run(context);
        completed = true;
    } else {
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
    const XrtExecutionBinding binding = {.map=*map,.target=&target,.failure=failure,.strings=values,
        .pipe_pending=&pipe_pending,.previous=current_execution};
    XrtValueBinding previous = xrt_value_root_bind((XrtValueBinding){.root=values,.sources=map->count});
    XrtScheduler *tasks = binding.previous ? binding.previous->tasks : NULL;
    const uint32_t depth = landing_depth(tasks);
    bind_execution(&binding);
    bool complete = false;
    if (XRT_SETJMP(target) == 0) {
        run(context);
        complete = true;
    } else landing_restore(tasks,depth);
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
    if (XRT_SETJMP(target) == 0) { run(context); completed = true; }
    else landing_restore(step.tasks,depth);
    bind_execution(step.previous);
    if (mask) *mask = previous_mask;
    if (values) (void)xrt_value_root_bind(previous_values);
    return completed;
}

XR_FUNC bool xrt_execution_task_guard(XrtSynchronousRoot run, void *context, XrtExecutionFailure *failure) {
    return xrt_execution_task_step(NULL, run, context, failure);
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
    loop.previous = current_execution;
    loop.failure = failure;
    loop.pipe_pending = &pipe_pending;
    loop.target = &target;
    XrtScheduler *tasks = loop.tasks;
    /* The failure handler can still be unwinding a different task. Restore
     * the mask of the activation that entered this loop. */
    bool *mask = xrt_sched_cancel_mask_slot(tasks);
    bool previous_mask = mask && *mask;
    const uint32_t depth = landing_depth(tasks);
    bind_execution(&loop);
    if (XRT_SETJMP(target) != 0) {
        landing_restore(tasks,depth);
        if (mask) *mask = previous_mask;
        if (!caught(context, failure)) {
            bind_execution(loop.previous);
            xrt_execution_rethrow_take(failure);
        }
    }
    body(context);
    bind_execution(loop.previous);
    if (mask) *mask = previous_mask;
}

static void execution_cleanup_pair(XrtExecutionFailure *original, XrtExecutionFailure *cleanup) {
    XR_CHECK(original->kind != XRT_FAILURE_CLEANUP_DOUBLE && cleanup->kind != XRT_FAILURE_CLEANUP_DOUBLE &&
        original != cleanup,
        "a double fault takes two owned leaf failures");
    original->original_kind = original->kind;
    original->kind = XRT_FAILURE_CLEANUP_DOUBLE;
    original->cleanup.kind = cleanup->kind;
    original->cleanup.detail = cleanup->detail;
    original->cleanup.temp_source = cleanup->temp_source;
    *cleanup = (XrtExecutionFailure){0};
}

static XR_NORET void execution_publish_failure(const XrtExecutionBinding *binding, XrtExecutionFailure failure) {
    XrtExecutionFailure *slot = binding->failure;
    if (*binding->pipe_pending) {
        *binding->pipe_pending = false;
        if (failure.kind == XRT_FAILURE_CLEANUP_DOUBLE) {
            xrt_execution_failure_drop(slot);
            *slot = failure;
        } else execution_cleanup_pair(slot, &failure);
    } else *slot = failure;
    XRT_LONGJMP(*binding->target);
}

XR_FUNC XR_NORET void xrt_execution_rethrow_take(XrtExecutionFailure *owned) {
    const XrtExecutionBinding *binding = current_execution;
    XR_CHECK(binding && binding->target && owned && owned != binding->failure,
        "Rethrow transfers an owned failure into the active execution");
    XrtExecutionFailure failure = *owned;
    *owned = (XrtExecutionFailure){0};
    execution_publish_failure(binding, failure);
}

XR_FUNC XR_NORET void xrt_execution_cleanup_rethrow_take(XrtExecutionFailure *original,
    XrtExecutionFailure *cleanup) {
    execution_cleanup_pair(original, cleanup);
    xrt_execution_rethrow_take(original);
}

XRAY_API bool xrt_native_pipe_call_checked(XrtSynchronousRoot wrapper, void *context, uint32_t source) {
    const XrtExecutionBinding *owner = current_execution;
    XR_CHECK(owner && owner->target && wrapper && source <= owner->map.count && !*owner->pipe_pending,
        "a checked Pipe wrapper belongs to one synchronous caller");
    const XrtExecutionFrameBoundary caller = xrt_execution_frame_boundary(xrt_value_root_current(source));
    XrtExecutionFailure failure = {0};
    bool completed = xrt_execution_task_guard(wrapper, context, &failure);
    xrt_execution_finish_frames(caller, completed);
    if (!completed) {
        if (xrt_execution_failure_is_fatal(&failure)) xrt_execution_rethrow_take(&failure);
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

XRAY_API_NORET void xrt_native_pipe_call_failure(uint64_t witness) {
    XrtExecutionFailure failure = {0};
    XR_CHECK(witness == 1 && xrt_execution_take_pipe_failure(&failure),
        "only the verified cleanup edge can finish its Pipe failure");
    xrt_execution_rethrow_take(&failure);
}

XR_FUNC void xrt_execution_pipe_cleanup_failure(XrXirValueStatus status, uint32_t source) {
    const XrtExecutionBinding *binding = current_execution;
    XR_CHECK(binding && binding->target && status != XR_XIR_VALUE_OK && source <= binding->map.count,
        "a Pipe close failure belongs to its active cleanup and source");
    if (*binding->pipe_pending) xrt_value_failure(status, source);
    *binding->failure = (XrtExecutionFailure){.kind=XRT_FAILURE_VALUE,
        .detail.value={.status=status,.source_id=source}};
    *binding->pipe_pending = true;
}

XRAY_API void xrt_native_exec_pipe_cleanup_finish(void) {
    const XrtExecutionBinding *binding = current_execution;
    XR_CHECK(binding && binding->target, "Pipe cleanup finishes in its active execution");
    if (*binding->pipe_pending) xrt_native_pipe_call_failure(1);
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
    out->selected=selected;
    out->value=value;
    out->value_size=row->size;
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
    const XrtErrorClassPlans *plans,XrtErrorSnapshot **output) {
    XrtErrorCursor cursor={metadata,metadata_size};
    XrtErrorEnum chosen={0};
    if (!image || !image->types || !metadata || !value ||
        !error_record(&cursor,image,value,value_size,&chosen) || cursor.remaining)
        return XRT_MANAGED_ARGUMENT;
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
        if (!error_field(&scan,image,value_size,&id,&offset)) return XRT_MANAGED_ARGUMENT;
        const XrtValueImageType *field=&image->types[id-1];
        size_t length=0;
        if (field->kind==XRT_VALUE_CLASS || field->kind==XRT_VALUE_SUM) {
            XrtErrorText measure={.capacity=SIZE_MAX};
            if (!error_structured_field(&scan,image,id,plans,value+offset,(XrValueFormatSink){&measure,error_text_write}))
                return XRT_MANAGED_ARGUMENT;
            length=measure.count;
        } else if (field->kind==XRT_VALUE_STRING) {
            const XrtStringBacking *string=error_string(value,offset);
            if (!string) return XRT_MANAGED_ARGUMENT;
            length=string->length;
        }
        if (length>SIZE_MAX-text_size) return XRT_MANAGED_OVERFLOW;
        text_size+=length;
    }
    if (active_fields && sizeof(XrtErrorField)>(SIZE_MAX-sizeof(XrtErrorSnapshot))/active_fields)
        return XRT_MANAGED_OVERFLOW;
    size_t allocation=sizeof(XrtErrorSnapshot)+(size_t)active_fields*sizeof(XrtErrorField);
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
    uint8_t *copy=(uint8_t *)(values+active_fields);
    *failure=(XrtErrorSnapshot){.billing=billing,.allocation=allocation,
        .name=(const char *)copy+(name-(const char *)metadata),.name_size=name_size,
        .variant=(const char *)copy+(variant-(const char *)metadata),.variant_size=variant_size,
        .selected=selected,.fields=active_fields,.metadata=copy,.metadata_size=metadata_size,.values=values};
    atomic_init(&failure->references,1);
    memcpy(copy,metadata,metadata_size);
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
        if (!good) {
            xrt_managed_metadata_free(billing,failure,allocation);
            xrt_billing_owner_drop(billing);
            return XRT_MANAGED_ARGUMENT;
        }
    }
    *output=failure;
    return XRT_MANAGED_OK;
}

static XrtManagedStatus native_error_class_plan(const void *context,uint32_t type,const XrtValuePlan **empty) {
    return xrt_native_values_bound_class_plan(xrt_value_root_active(),context,type,empty);
}

XR_FUNC XR_NORET void xrt_execution_typed_error(const XrtValueImage *image,const uint8_t *metadata,
    size_t metadata_size,const void *error,size_t error_size,uint32_t source_id,const XrtErrorClassPlans *plans) {
    const XrtExecutionBinding *binding=current_execution;
    XR_CHECK(binding && binding->target && source_id<=binding->map.count,
        "A typed failure uses its active execution root and actual source location");
    const XrtSourceLocation *location=source_id ? &binding->map.locations[source_id-1] : NULL;
    XrtErrorClassPlans native={image,native_error_class_plan};
    XrtErrorSnapshot *failure=NULL;
    XrtManagedStatus status=error_snapshot_create(binding->strings,location,image,metadata,metadata_size,
        error,error_size,plans ? plans : &native,&failure);
    if (status!=XRT_MANAGED_OK) xrt_native_managed_failure(status,source_id);
    if (source_id) execution_publish_failure(binding,
        (XrtExecutionFailure){.kind=XRT_FAILURE_TRY_ASSERT,.detail.assertion=failure});
    execution_publish_failure(binding, (XrtExecutionFailure){.kind=XRT_FAILURE_UNCAUGHT_ERROR,.detail.error=failure});
}

XRAY_API_NORET void xrt_try_assert_panic(const XrtValueImage *image,const uint8_t *metadata,size_t metadata_size,
    const void *error,size_t error_size,uint32_t source_id) {
    XR_CHECK(source_id,"A try assertion has a source location");
    xrt_execution_typed_error(image,metadata,metadata_size,error,error_size,source_id,NULL);
}

XRAY_API_NORET void xrt_uncaught_error(const XrtValueImage *image,const uint8_t *metadata,size_t metadata_size,
    const void *error,size_t error_size) {
    xrt_execution_typed_error(image,metadata,metadata_size,error,error_size,0,NULL);
}

XR_FUNC XR_NORET void xrt_value_failure_publish(XrtValueFailure failure) {
    const XrtExecutionBinding *binding = current_execution;
    XR_CHECK(binding && binding->target && failure.status != XR_XIR_VALUE_OK &&
        failure.source_id <= binding->map.count && failure.directory_close_source_id <= binding->map.count,
        "Value failure retains the actual root status and source ids");
    execution_publish_failure(binding, (XrtExecutionFailure){.kind=XRT_FAILURE_VALUE,.detail.value=failure});
}
XR_FUNC XR_NORET void xrt_value_failure(XrXirValueStatus status, uint32_t source_id) {
    xrt_value_failure_publish((XrtValueFailure){.status=status,.source_id=source_id});
}
XRAY_API_NORET void xrt_native_process_exit(int64_t code) {
    const XrtExecutionBinding *binding = current_execution;
    if (!binding || !binding->tasks || !binding->tasks->owns_process)
        xrt_value_failure(XR_XIR_VALUE_UNSUPPORTED, 0);
    _Static_assert(INT_MAX == INT32_MAX && INT_MIN == INT32_MIN, "C process status is signed 32-bit");
    uint32_t low = (uint32_t)(uint64_t)code;
    int64_t status = low <= INT32_MAX ? (int64_t)low : (int64_t)low - INT64_C(4294967296);
    exit((int)status);
}
static XR_NORET void native_failure_exit(const XrtSourceMap *map, XrtExecutionFailure *failure);
XR_FUNC bool xrt_execution_failure_copy(const XrtExecutionFailure *source, XrtExecutionFailure *empty) {
    if (!source || !empty || empty == source) return false;
    if (source->kind == XRT_FAILURE_CLEANUP_DOUBLE) {
        const XrtExecutionFailure first = {.kind=source->original_kind, .detail=source->detail,
            .temp_source=source->temp_source};
        const XrtExecutionFailure second = {.kind=source->cleanup.kind, .detail=source->cleanup.detail,
            .temp_source=source->cleanup.temp_source};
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
        empty->cleanup.temp_source = copied.temp_source;
        return true;
    }
    XrtErrorSnapshot *error = source->kind == XRT_FAILURE_TRY_ASSERT ? source->detail.assertion :
        source->kind == XRT_FAILURE_UNCAUGHT_ERROR ? source->detail.error : NULL;
    if (error) {
        size_t refs = atomic_load_explicit(&error->references,memory_order_relaxed);
        do {
            if (!refs || refs == SIZE_MAX) return false;
        } while (!atomic_compare_exchange_weak_explicit(&error->references,&refs,refs+1,
            memory_order_relaxed,memory_order_relaxed));
    }
    if (source->kind == XRT_FAILURE_MESSAGE_PANIC && !xrt_managed_retain(source->detail.message.message))
        return false;
    XrtDeadlockReport *deadlock = NULL;
    if (source->kind == XRT_FAILURE_DEADLOCK) {
        deadlock = xr_malloc(sizeof(*deadlock));
        if (!deadlock) return false;
        *deadlock = *source->detail.deadlock;
    }
    *empty = *source;
    if (deadlock) empty->detail.deadlock = deadlock;
    return true;
}

XR_FUNC void xrt_execution_failure_drop(XrtExecutionFailure *failure) {
    if (!failure) return;
    const bool double_fault = failure->kind == XRT_FAILURE_CLEANUP_DOUBLE;
    XrtExecutionFailure cleanup = double_fault ? (XrtExecutionFailure){.kind=failure->cleanup.kind,
        .detail=failure->cleanup.detail, .temp_source=failure->cleanup.temp_source} : (XrtExecutionFailure){0};
    const XrtExecutionFailureKind original = double_fault ? failure->original_kind : failure->kind;
    XrtManagedHeader *message = original == XRT_FAILURE_MESSAGE_PANIC ? failure->detail.message.message : NULL;
    XrtErrorSnapshot *error = NULL;
    if (original == XRT_FAILURE_TRY_ASSERT) error = failure->detail.assertion;
    if (original == XRT_FAILURE_UNCAUGHT_ERROR) error = failure->detail.error;
    XrtDeadlockReport *deadlock = original == XRT_FAILURE_DEADLOCK ? failure->detail.deadlock : NULL;
    *failure = (XrtExecutionFailure){0};
    if (double_fault) xrt_execution_failure_drop(&cleanup);
    xr_free(deadlock);
    xrt_managed_drop(message);
    if (error && atomic_fetch_sub_explicit(&error->references,1,memory_order_acq_rel) == 1) {
        XrtBillingOwner *billing=error->billing;
        xrt_managed_metadata_free(billing,error,error->allocation);
        xrt_billing_owner_drop(billing);
    }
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
    if (source_id > binding->map.count || temp_receiver_taken(binding))
        return (XrtHostTempResult){.managed=XRT_MANAGED_ARGUMENT};
    return (XrtHostTempResult){0};
}
XR_FUNC XrtHostLinkResult xrt_execution_link_result(const XrtHostNullableSlots *output,
    const XrtManagedHeader *path, bool follow, uint32_t source_id) {
    XrtHostTempResult admitted = xrt_execution_receiving_admission(source_id);
    if (admitted.managed != XRT_MANAGED_OK)
        return (XrtHostLinkResult){.managed=admitted.managed};
    /* An absent receiving binding has no place to publish a present answer,
     * so the query must not run at all: treat it as an argument failure rather
     * than as the host's empty optional. */
    if (admitted.host != XR_OS_IO_OK)
        return (XrtHostLinkResult){.managed=XRT_MANAGED_ARGUMENT};
    return xrt_host_link_text_publish(output, path, follow, source_id);
}

XR_FUNC XR_NORET void xrt_execution_temp_failure_take(XrtTempFailure *owned) {
    const XrtExecutionBinding *binding = current_execution;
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
        xrt_value_failure(xrt_host_io_failure(owned->result.rollback), owned->source_id);
    }
    XR_CHECK(!binding->temp->owner, "the receiver takes one rollback failure");
    *binding->temp = *owned;
    owned->owner = NULL;
    execution_publish_failure(binding, (XrtExecutionFailure){.kind=XRT_FAILURE_TEMP,.temp_source=owned->source_id});
}
XR_FUNC const XrtSourceLocation *xrt_execution_location(uint32_t source_id) {
    const XrtExecutionBinding *binding = current_execution;
    return binding && source_id && source_id <= binding->map.count ? &binding->map.locations[source_id - 1] : NULL;
}
XR_FUNC XR_NORET void xrt_deadlock_failure_take(XrtDeadlockReport **owned) {
    const XrtExecutionBinding *binding = current_execution;
    XR_CHECK(binding && owned && *owned, "a deadlock report ends the active execution");
    XrtDeadlockReport *report = *owned; *owned = NULL;
    if (binding->target)
        execution_publish_failure(binding, (XrtExecutionFailure){.kind=XRT_FAILURE_DEADLOCK,.detail.deadlock=report});
    if (!xrt_deadlock_report(report)) {
        static const char fallback[] = "XR_RUN_6005: cannot render deadlock\n";
        (void)xrt_io_write(2, fallback, sizeof(fallback) - 1);
    }
    xr_free(report);
    _Exit(1);
}
XR_FUNC XR_NORET void xrt_message_panic_take(XrtManagedHeader **owned, uint32_t code, uint32_t source_id) {
    const XrtExecutionBinding *binding = current_execution;
    XR_CHECK(binding && binding->target && (code == 434 || code == 445) && source_id <= binding->map.count && owned && *owned,
        "message panic consumes a genuine String owner at its active source point");
    XrtManagedHeader *message = *owned; *owned = NULL;
    execution_publish_failure(binding, (XrtExecutionFailure){.kind=XRT_FAILURE_MESSAGE_PANIC,
        .detail.message={.code=code,.source_id=source_id,.message=message}});
}
XRAY_API void xrt_assert_condition(uint8_t condition, const XrtStringBacking *message, uint32_t source_id) {
    XR_CHECK(condition <= 1 && message, "assertion operands are an evaluated Bool and genuine String borrow");
    if (condition) return;
    XrtManagedHeader *owned = (XrtManagedHeader *)&message->managed;
    if (!xrt_managed_retain(owned)) xrt_native_managed_failure(XRT_MANAGED_REFCOUNT, source_id);
    xrt_message_panic_take(&owned, 445, source_id);
}
XRAY_API_NORET void xrt_fixed_array_bounds(uint32_t source_id) {
    xrt_value_failure(XR_XIR_VALUE_BOUNDS, source_id);
}

typedef struct XrtExecutionHooks {
    XrtMetadataCloser close_metadata;
    const XrtHostExecutionControl *control;
    XrtTempFailure *temp;
    const XrtTestRetirementHook *retirement;
    XrtRootResultGuard *result_guard;
    XrtTestActionBudget test_budget;
    bool owns_process;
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

XR_FUNC XR_NORET void xrt_test_action_deadline_raise(void) {
    XrtTestActionDeadline *deadline = current_test_deadline();
    XR_CHECK(deadline && deadline->started_ns &&
        (deadline->pending.kind == XRT_FAILURE_TEST_TIMEOUT || deadline->pending.kind == XRT_FAILURE_HOST_CLOCK),
        "a test deadline publishes a latched cause after unwinding");
    xrt_execution_rethrow_take(&deadline->pending);
}

static void test_deadline_start(XrtTestActionDeadline *deadline) {
    uint64_t now = xr_time_monotonic_ns();
    if (!now || now > INT64_MAX) {
        /* No guest instruction has run and there is no lexical cleanup yet. */
        test_deadline_observe(deadline, deadline->source_id, now);
        xrt_execution_rethrow_take(&deadline->pending);
    }
    deadline->started_ns = now;
}

static void test_deadline_finish(XrtTestActionDeadline *deadline) {
    if (!deadline->pending.kind)
        test_deadline_observe(deadline, deadline->source_id, xr_time_monotonic_ns());
    deadline->started_ns = 0;
    if (deadline->pending.kind) xrt_execution_rethrow_take(&deadline->pending);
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
    volatile bool pipe_pending = false;
    const XrtExecutionBinding binding = {.worker_state=xrt_native_values_worker_state(strings), .map = *map, .previous = current_execution,
        .target = &target, .failure = failure, .pipe_pending=&pipe_pending, .strings = strings,
        .host_control = hooks.control, .temp = hooks.temp, .tasks = tasks,
        .result_guard = hooks.result_guard, .test_deadline = deadline, .root_driver = true};
    bind_execution(&binding);
    const XrtValueBinding previous_strings = xrt_value_root_bind((XrtValueBinding){.root=strings,.sources=map->count});
    XrtExecutionStatus result;
    if (XRT_SETJMP(target) == 0) {
        if (strings->track_live_values && !strings->managed) {
            XrtBillingOwner *billing = NULL;
            XrtManagedStatus prepared = xrt_native_values_prepare(strings, &billing);
            if (prepared != XRT_MANAGED_OK) xrt_native_managed_failure(prepared, 0);
        }
        XrtManagedStatus started = xrt_sched_init(tasks);
        if (started != XRT_MANAGED_OK) xrt_native_managed_failure(started,0);
        if (deadline) test_deadline_start(deadline);
        root(context);
        xrt_sched_require_host_uninstalled(tasks);
        if (deadline) test_deadline_finish(deadline);
        XrtManagedStatus settled=xrt_sched_settle(tasks);
        if (settled!=XRT_MANAGED_OK) xrt_native_managed_failure(settled,0);
        if (xrt_sched_live(tasks)) {
            xrt_sched_report_shutdown(tasks);
            xrt_sched_require_finished(tasks);
        }
        result = XRT_EXECUTION_COMPLETED;
    } else {
        if (deadline) deadline->started_ns = 0;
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
    if (thawed == XRT_MANAGED_OK && result == XRT_EXECUTION_FAILURE && failure->kind == XRT_FAILURE_MESSAGE_PANIC)
        thawed = xrt_managed_thaw(&failure->detail.message.message);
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
    XR_CHECK(!(flags & ~(uint32_t)XRT_EXECUTION_TRACK_LIVE_VALUES), "unknown execution flags");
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
        .owns_process=true};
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
        .owns_process=true};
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
        .owns_process=true};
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
        .owns_process=true};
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
    if (!output || *output) return XRT_MANAGED_ARGUMENT;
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

XR_FUNC XrtManagedStatus xrt_test_session_create_native_with_metadata_close(const XrtNativeTestFile *file,
    XrtMetadataCloser close_metadata, XrtTestSession **output) {
    if (!file || !file->sources || !file->initializer || !file->actions || !file->action_count ||
        !close_metadata || !output || *output) return XRT_MANAGED_ARGUMENT;
    if (file->deadlines) for (uint32_t i = 0; i < file->action_count; ++i) {
        XrtNativeTestDeadline deadline = file->deadlines[i];
        if (deadline.milliseconds > INT32_MAX || (deadline.milliseconds ?
            !deadline.invoke || deadline.invoke != file->actions[i] : deadline.invoke != NULL))
            return XRT_MANAGED_ARGUMENT;
    }
    XrtTestSession *session = NULL;
    XrtManagedStatus status = xrt_test_session_create(file->state, (XrtManagedLease){0},
        execution_tracks_live_values(file->flags), &session);
    if (status != XRT_MANAGED_OK) return status;
    XrtLocationStatus located = xrt_locations_create(file->sources->locations, file->sources->count,
        &session->locations);
    if (located != XRT_LOCATION_OK) {
        xrt_test_session_free(&session);
        return located == XRT_LOCATION_OUT_OF_MEMORY ? XRT_MANAGED_OOM : XRT_MANAGED_ARGUMENT;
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

XR_FUNC XR_NORET void xrt_end_execution(XrtIoResult failure,
    XrtOutputOperation operation, uint32_t source_id) {
    const XrtExecutionBinding *binding = current_execution;
    XR_CHECK(binding && failure.failed, "Output failure requires an active execution");
    if (binding->target) execution_publish_failure(binding, (XrtExecutionFailure){.kind=XRT_FAILURE_OUTPUT,
        .detail.output={failure,operation,source_id}});
    xrt_output_exit(&binding->map, failure, operation, source_id);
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

XR_FUNC XrtManagedStatus xrt_try_assert_message_create(XrtManagedFrame *frame, size_t slot, const XrtBackingTypes *types,
    const XrtTryAssertFailure *failure) {
    XrValueFormatReader reader = {failure,error_snapshot_read,error_snapshot_child};
    return xrt_string_backing_format_prefixed_create(frame, slot, types, reader, (XrValueFormatNode){failure,0},
        XR_XIR_TRY_ASSERT_MESSAGE);
}
XR_FUNC bool xrt_try_assert_format(const XrtTryAssertFailure *failure, const XrValueFormatSink *sink) {
    XrValueFormatReader reader={failure,error_snapshot_read,error_snapshot_child};
    return failure && sink && xr_value_format_try_assert(reader,(XrValueFormatNode){failure,0},*sink);
}
XR_FUNC bool xrt_uncaught_error_format(const XrtErrorSnapshot *failure, const XrValueFormatSink *sink) {
    XrValueFormatReader reader={failure,error_snapshot_read,error_snapshot_child};
    return failure && sink && xr_value_format_uncaught(reader,(XrValueFormatNode){failure,0},*sink,0,0);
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
    if (failure->kind == XRT_FAILURE_NULL_UNWRAP) {
        uint32_t id = failure->detail.panic.source_id;
        xrt_null_unwrap_report(id && id <= map->count ? &map->locations[id - 1] : NULL);
        _Exit(1);
    }
    if (failure->kind == XRT_FAILURE_VALUE) {
        uint32_t id = failure->detail.value.source_id;
        const XrtSourceLocation *source = id && id <= map->count ? &map->locations[id - 1] : NULL;
        uint32_t close_id = failure->detail.value.directory_close_source_id;
        const XrtSourceLocation *close = close_id && close_id <= map->count ? &map->locations[close_id - 1] : NULL;
        xrt_value_failure_report_with_directory_close(failure->detail.value.status, source, close);
        _Exit(1);
    }
    if (failure->kind==XRT_FAILURE_TRY_ASSERT) {
        if (!xrt_try_assert_report(failure->detail.assertion)) {
            static const char fallback[]="XR_RUN_6005: cannot render uncaught try assertion\n";
            (void)xrt_io_write(2,fallback,sizeof(fallback)-1);
        }
        xrt_execution_failure_drop(failure);
        _Exit(1);
    }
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
    XrValueFormatSink sink = {NULL, panic_write};
    if (failure->kind == XRT_FAILURE_MESSAGE_PANIC) {
        const XrtStringBacking *message = (const XrtStringBacking *)failure->detail.message.message;
        uint32_t id = failure->detail.message.source_id;
        const XrtSourceLocation *source = id && id <= map->count ? &map->locations[id - 1] : NULL;
        if (!xrt_message_panic_report(failure->detail.message.code, message->bytes, message->length, source)) {
            static const char fallback[] = "XR_RUN_6005: cannot render uncaught message panic\n";
            (void)xrt_io_write(2, fallback, sizeof(fallback) - 1);
        }
        xrt_execution_failure_drop(failure);
        _Exit(1);
    }
    XR_CHECK(failure->kind == XRT_FAILURE_TYPED_PANIC, "Native failure has a known physical carrier");
    if (!xrt_typed_panic_format(&failure->detail.panic, &sink)) {
        static const char fallback[] = "XR_RUN_6005: cannot render uncaught typed panic\n";
        (void)xrt_io_write(2, fallback, sizeof(fallback) - 1);
    }
    _Exit(1);
}

XRAY_API_NORET void xrt_null_unwrap(uint32_t source_id) {
    const XrtExecutionBinding *binding = current_execution;
    XR_CHECK(binding && binding->target && source_id <= binding->map.count,
        "Null unwrap uses the active execution and its actual source point");
    execution_publish_failure(binding, (XrtExecutionFailure){.kind=XRT_FAILURE_NULL_UNWRAP,
        .detail.panic={.code=413,.source_id=source_id}});
}

XRAY_API void xrt_range_check(int64_t start, int64_t end, int64_t length, uint32_t source_id) {
    if (!xr_range_valid(start, end, length)) xrt_value_failure(XR_XIR_VALUE_BOUNDS, source_id);
}

XR_FUNC XR_NORET void xrt_static_panic(uint32_t code, const char *message, uint32_t source_id) {
    const XrtExecutionBinding *binding = current_execution;
    XR_CHECK(binding && source_id <= binding->map.count &&
        (code == 420 || code == 421 || code == 422 || code == 431 || code == XR_ERR_ITERATOR_EXHAUSTED ||
         code == XR_ERR_STRING_SLICE_RANGE || code == XR_ERR_CORO_CHANNEL_CLOSED || code == XR_ERR_CORO_DEADLOCK ||
         (code == XR_ERR_INDEX_OUT_OF_BOUNDS && message)),
        "Typed panic requires an active execution, admitted code and source id");
    XrtArithmeticPanic panic = {.code=code, .source_id=source_id, .static_message=message};
    if (binding->target)
        execution_publish_failure(binding, (XrtExecutionFailure){.kind=XRT_FAILURE_TYPED_PANIC,.detail.panic=panic});
    XrValueFormatSink sink = {NULL, panic_write};
    if (!xrt_typed_panic_format(&panic, &sink)) {
        static const char fallback[] = "XR_RUN_6005: cannot render uncaught typed panic\n";
        (void)xrt_io_write(2, fallback, sizeof(fallback) - 1);
    }
    _Exit(1);
}
XRAY_API_NORET void xrt_typed_panic(uint32_t code, uint32_t source_id) {
    xrt_static_panic(code, NULL, source_id);
}
XRAY_API_NORET void xrt_arithmetic_panic(uint32_t code, uint32_t source_id) {
    XR_CHECK(code == 420 || code == 421 || code == 422, "arithmetic operations use their admitted panic codes");
    xrt_typed_panic(code, source_id);
}

XRAY_API uint32_t xrt_native_rune_from_i64(int64_t value, uint32_t source_id) {
    if (value < 0 || value > UINT32_MAX || !xr_text_rune_is_scalar((uint32_t)value))
        xrt_arithmetic_panic(422, source_id);
    return (uint32_t)value;
}

static XR_NORET void clock_failure(uint32_t kind, uint32_t source_id, XrtHostClockReason reason) {
    const XrtExecutionBinding *binding = current_execution;
    XrtHostClockFailure failure = {kind, source_id, reason};
    if (binding->target)
        execution_publish_failure(binding, (XrtExecutionFailure){.kind=XRT_FAILURE_HOST_CLOCK,.detail.clock=failure});
    xrt_clock_exit(&binding->map, failure);
}
XR_FUNC XR_NORET void xrt_execution_timer_clock_failure(uint32_t source_id) {
    clock_failure(3, source_id, XRT_CLOCK_READ_FAILED);
}
static int64_t clock_read(uint32_t kind, uint32_t source_id) {
    const XrtExecutionBinding *binding = current_execution;
    XR_CHECK(binding && kind >= 1 && kind <= 3 && source_id <= binding->map.count,
        "Clock reads require an active execution, registered kind and source id");
    uint64_t reading = kind == 1 ? xr_time_realtime_ns() : kind == 2 ?
        xr_time_process_cpu_ns() : xr_time_monotonic_ns();
    if (reading <= INT64_MAX && (reading || kind == 2)) return (int64_t)reading;
    clock_failure(kind, source_id,
        reading > INT64_MAX ? XRT_CLOCK_OUT_OF_RANGE : XRT_CLOCK_READ_FAILED);
}
XRAY_API int64_t xrt_clock_realtime_nanos(uint32_t source_id) {
    return clock_read(1, source_id);
}
XRAY_API int64_t xrt_clock_process_cpu_nanos(uint32_t source_id) {
    return clock_read(2, source_id);
}
XRAY_API int64_t xrt_clock_monotonic_nanos(uint32_t source_id) {
    return clock_read(3, source_id);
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
    clock_failure(4, source_id, XRT_CLOCK_OUT_OF_RANGE);
}
