/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_execution.c - Scoped image binding and synchronous output recovery
 *
 * KEY CONCEPT:
 *   Bindings stay immutable while active. Only caller-prepared failure data
 *   changes across recovery, so no changed automatic owner is lost to a jump.
 */
#include "xnative_execution.h"
#include "xnative_string_backing.h"
#include "xir/xxir_panic.h"
#include "xnative_task_record.h"
#include "xnative_host_io.h"
#include "xnative_module_state.h"
#include "xnative_status.h"
#include "xnative_values.h"
#include "xray_native_values.h"
#include "xray_native_string_value.h"
#include "xray_native_pod.h"
#include "base/xchecks.h"
#include "base/xconstants.h"
#include "base/xmalloc.h"
#include "os/os_time.h"
#include "shared/xerror_codes.h"
#include "shared/xr_time_offset.h"
#include "shared/xr_value_format_core.h"
#include "shared/xr_float_to_decimal.h"
#include "shared/xr_range_core.h"
#include <limits.h>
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
    /* A caller-owned value the root may have written into; it outlives the run. */
    XrtManagedHeader **input;
} XrtRootResultGuard;

typedef struct XrtExecutionBinding {
    /* First, so the context a caller holds is the binding itself. */
    XrtExec exec;
    XrtModuleState *worker_state;
    XrtSourceMap map;
    struct XrtExecutionBinding *previous;
    jmp_buf *target;
    XrtExecutionFailure *failure;
    XrtValueRoot *strings;
    const XrtHostExecutionControl *host_control;
    XrtTempFailure *temp;
    XrtScheduler *tasks;
    XrtRootResultGuard *result_guard;
    bool root_driver;
} XrtExecutionBinding;

static XR_THREAD_LOCAL XrtExecutionBinding *current_execution;
XR_DATADEF XR_THREAD_LOCAL XrtScheduler *xrt_bound_tasks;

XRAY_API void xrt_standalone_guard_result(XrtManagedHeader **empty) {
    const XrtExecutionBinding *binding = current_execution;
    XR_CHECK(binding && binding->root_driver && binding->tasks && !xrt_task_current(binding->tasks) &&
        binding->result_guard && !binding->result_guard->owner && empty && !*empty,
        "a root may guard one empty result slot in the runner's caller");
    binding->result_guard->owner = empty;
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
    if (tasks) xrt_sched_lock_unwind(tasks, depth);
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
    XrtExecutionBinding binding = {.worker_state=xrt_native_values_worker_state(loan->values),
        .map=loan->map,.target=&target,.failure=failure,.strings=loan->values,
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
    XrtExecutionBinding binding = {.map=*map,.target=&target,.failure=failure,.strings=values,
        .previous=current_execution};
    XrtValueBinding previous = xrt_value_root_bind((XrtValueBinding){.root=values,.sources=map->count});
    XrtScheduler *tasks = binding.previous ? binding.previous->tasks : NULL;
    const uint32_t depth = landing_depth(tasks);
    bind_execution(&binding);
    bool complete = false;
    if (XRT_SETJMP(target) == 0) {
        run(context);
        complete = true;
    } else {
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
    XrtExecutionBinding step = *current_execution;
    step.exec.status = XRT_STATUS_OK;
    step.previous = current_execution;
    step.failure = failure;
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
    else {
        landing_receive(&step);
        landing_restore(step.tasks,depth);
    }
    bind_execution(step.previous);
    if (mask) *mask = previous_mask;
    if (values) (void)xrt_value_root_bind(previous_values);
    return completed;
}

XR_FUNC bool xrt_execution_task_guard(XrtSynchronousRoot run, void *context, XrtExecutionFailure *failure) {
    return xrt_execution_task_step(NULL, run, context, failure);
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
    XrtExecutionBinding loop = *current_execution;
    loop.exec.status = XRT_STATUS_OK;
    loop.previous = current_execution;
    loop.failure = failure;
    loop.target = &target;
    XrtScheduler *tasks = loop.tasks;
    /* The failure handler can still be unwinding a different task. Restore
     * the mask of the activation that entered this loop. */
    bool *mask = xrt_sched_cancel_mask_slot(tasks);
    bool previous_mask = mask && *mask;
    const uint32_t depth = landing_depth(tasks);
    bind_execution(&loop);
    if (XRT_SETJMP(target) != 0) {
        landing_receive(&loop);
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

XRAY_API XrtExec *xrt_exec_current(void) {
    return current_execution ? &current_execution->exec : NULL;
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
        /* The runtime reports UNSUPPORTED only when the embedding host
         * installed no receiving binding the operation needs. */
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

XR_FUNCDEF XrtStatus xrt_fail_publish(XrtExec *exec, XrtExecutionFailure owned) {
    XrtExecutionBinding *binding = exec_binding(exec);
    XR_CHECK(binding && binding->failure && exec->status == XRT_STATUS_OK,
        "a context holds one pending failure until its receiver takes it");
    *binding->failure = owned;
    exec->status = xrt_failure_status(&owned);
    return exec->status;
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

XR_FUNC const XrtHostExecutionControl *xrt_execution_host_control(void) {
    return current_execution ? current_execution->host_control : NULL;
}

/* A scalar keeps its bits. A String copies its bytes into the snapshot, so
 * the report outlives the frames that owned the error. */
typedef struct XrtErrorField {
    uint64_t bits;
    XrPodScalar type; /* XR_POD_SCALAR_COUNT marks a String. */
    const char *text;
    size_t size;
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

/* One field record: its image type, payload offset and name. A String
 * field is one non-NULL backing pointer while its variant is selected. */
static bool error_field(XrtErrorCursor *cursor,const XrtValueImage *image,size_t size,
    XrPodScalar *scalar,uint32_t *offset) {
    uint32_t id=0,length=0;
    const char *name=NULL;
    if (!error_u32(cursor,&id) || !id || id>image->type_count || !error_u32(cursor,offset) ||
        !error_name(cursor,&name,&length)) return false;
    const XrtValueImageType *type=&image->types[id-1];
    size_t width=sizeof(XrtStringBacking *),alignment=_Alignof(XrtStringBacking *);
    *scalar=type->kind==XRT_VALUE_STRING ? XR_POD_SCALAR_COUNT : error_image_scalar(type->kind);
    if (*scalar!=XR_POD_SCALAR_COUNT) {
        XrPodLayout layout={0};
        if (!xr_pod_scalar_layout(*scalar,&layout) || !layout.size) return false;
        width=layout.size;
        alignment=layout.alignment;
    } else if (type->kind!=XRT_VALUE_STRING) return false;
    return width==type->size && *offset<=size && width<=size-*offset && *offset%alignment==0;
}

static const XrtStringBacking *error_string(const uint8_t *value,uint32_t offset) {
    const XrtStringBacking *string=NULL;
    memcpy(&string,value+offset,sizeof(string));
    return string;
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

static bool error_header(XrtErrorCursor *cursor,uint32_t *kind) {
    uint32_t version=0,form=0;
    return error_u32(cursor,&version) && version==XR_ERROR_METADATA_VERSION &&
        error_u32(cursor,&form) && form==XR_ERROR_METADATA_IMAGE_IDS && error_u32(cursor,kind);
}

/* An enum record after its header. Without a value it is only validated
 * against its own size; with one, the tag selects the formatted variant. */
static bool error_enum(XrtErrorCursor *cursor,const XrtValueImage *image,const uint8_t *value,size_t value_size,
    XrtErrorEnum *out) {
    uint32_t key=0,size=0,tag=0,variants=0,arguments=0,module_size=0;
    const char *module=NULL;
    if (!error_u32(cursor,&key) || !key || !error_u32(cursor,&size) || (value && size!=value_size) ||
        !error_u32(cursor,&tag) || !error_u32(cursor,&variants) || !variants ||
        tag!=(variants==1 ? 0u : variants<=256 ? 1u : variants<=65536 ? 2u : 4u) || tag>size ||
        !error_u32(cursor,&arguments) || !error_name(cursor,&module,&module_size) ||
        !error_name(cursor,&out->name,&out->name_size) || arguments>cursor->remaining/8) return false;
    cursor->next+=(size_t)arguments*8;
    cursor->remaining-=(size_t)arguments*8;
    uint32_t selected=!value ? UINT32_MAX : tag ? (uint32_t)error_scalar_bits(value,tag) : 0;
    if (value && selected>=variants) return false;
    for (uint32_t v=0;v<variants;++v) {
        const char *label=NULL;
        uint32_t label_size=0,count=0;
        if (!error_name(cursor,&label,&label_size) || !error_u32(cursor,&count)) return false;
        if (v==selected) { out->active=*cursor; out->fields=count; out->variant=label; out->variant_size=label_size; }
        for (uint32_t f=0;f<count;++f) {
            XrPodScalar scalar;
            uint32_t offset;
            if (!error_field(cursor,image,size,&scalar,&offset)) return false;
        }
    }
    out->selected=selected;
    out->value=value;
    out->value_size=size;
    return true;
}

/* A record from its header. A union record selects its member by tag,
 * validates every embedded member record and formats the selected member
 * against its own payload bytes, so a report prints the member value. */
static bool error_record(XrtErrorCursor *cursor,const XrtValueImage *image,const uint8_t *value,size_t value_size,
    XrtErrorEnum *out) {
    uint32_t kind=0,key=0,size=0,tag=0,members=0;
    if (!error_header(cursor,&kind)) return false;
    if (kind==XR_ERROR_METADATA_ENUM) return error_enum(cursor,image,value,value_size,out);
    if (kind!=XR_ERROR_METADATA_UNION || !error_u32(cursor,&key) || !key || !error_u32(cursor,&size) ||
        size!=value_size || !error_u32(cursor,&tag) || !error_u32(cursor,&members) || members<2 ||
        tag!=(members<=256 ? 1u : members<=65536 ? 2u : 4u) || tag>size || members>cursor->remaining/8)
        return false;
    uint32_t selected=(uint32_t)error_scalar_bits(value,tag),offset=0;
    size_t member_size=0;
    if (selected>=members) return false;
    for (uint32_t n=0;n<members;++n) {
        uint32_t id=0,at=0;
        if (!error_u32(cursor,&id) || !id || id>image->type_count || !error_u32(cursor,&at) ||
            at>size || image->types[id-1].size>size-at) return false;
        if (n==selected) { offset=at; member_size=image->types[id-1].size; }
    }
    for (uint32_t n=0;n<members;++n) {
        uint32_t inner=0;
        XrtErrorEnum skipped={0};
        if (!error_header(cursor,&inner) || inner!=XR_ERROR_METADATA_ENUM ||
            !error_enum(cursor,image,n==selected ? value+offset : NULL,member_size,n==selected ? out : &skipped))
            return false;
    }
    return true;
}

static XrtManagedStatus error_snapshot_create(XrtValueRoot *root,const XrtSourceLocation *location,
    const XrtValueImage *image,const uint8_t *metadata,size_t metadata_size,const uint8_t *value,size_t value_size,
    XrtErrorSnapshot **output) {
    XrtErrorCursor cursor={metadata,metadata_size};
    XrtErrorEnum chosen={0};
    XRT_PROVEN(image && metadata && value, "an error snapshot reads compiled metadata and a value");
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
        XrPodScalar scalar;
        uint32_t offset;
        bool field=error_field(&scan,image,value_size,&scalar,&offset);
        XRT_PROVEN(field, "compiled error metadata describes each active field");
        (void)field;
        if (scalar!=XR_POD_SCALAR_COUNT) continue;
        const XrtStringBacking *string=error_string(value,offset);
        XRT_PROVEN(string, "a String error field holds a String");
        if (string->length>SIZE_MAX-text_size) return XRT_MANAGED_OVERFLOW;
        text_size+=string->length;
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
    char *text=(char *)copy+metadata_size+path_size;
    for (uint32_t f=0;f<active_fields;++f) {
        XrPodScalar scalar;
        uint32_t offset;
        bool good=error_field(&active,image,value_size,&scalar,&offset);
        if (good && scalar==XR_POD_SCALAR_COUNT) {
            const XrtStringBacking *string=error_string(value,offset);
            if (string->length) memcpy(text,string->bytes,string->length);
            values[f]=(XrtErrorField){.type=scalar,.text=text,.size=string->length};
            text+=string->length;
        } else if (good) {
            XrPodLayout layout={0};
            good=xr_pod_scalar_layout(scalar,&layout);
            uint64_t bits=good ? error_scalar_bits(value+offset,(uint32_t)layout.size) : 0;
            good=good && (scalar!=XR_POD_BOOL || bits<=1);
            values[f]=(XrtErrorField){.bits=bits,.type=scalar};
        }
        XRT_PROVEN(good, "a scalar error field holds a value of its declared type");
    }
    *output=failure;
    return XRT_MANAGED_OK;
}

XRAY_API XrtStatus xrt_fail_try_assert(XrtExec *exec,const XrtValueImage *image,const uint8_t *metadata,
    size_t metadata_size,const void *error,size_t error_size,uint32_t source_id) {
    XrtExecutionBinding *binding=exec_binding(exec);
    XR_CHECK(binding && source_id && source_id<=binding->map.count,
        "Try assertion panic uses the true source location");
    XrtTryAssertFailure *failure=NULL;
    XrtManagedStatus status=error_snapshot_create(binding->strings,&binding->map.locations[source_id-1],
        image,metadata,metadata_size,error,error_size,&failure);
    if (status!=XRT_MANAGED_OK) return xrt_fail_managed(exec,status,source_id);
    return xrt_fail_publish(exec,(XrtExecutionFailure){.kind=XRT_FAILURE_TRY_ASSERT,.detail.assertion=failure});
}
XRAY_API_NORET void xrt_try_assert_panic(const XrtValueImage *image,const uint8_t *metadata,size_t metadata_size,
    const void *error,size_t error_size,uint32_t source_id) {
    XrtExec *exec=xrt_exec_current();
    (void)xrt_fail_try_assert(exec,image,metadata,metadata_size,error,error_size,source_id);
    xrt_exec_raise(exec);
}

XRAY_API XrtStatus xrt_fail_uncaught_error(XrtExec *exec,const XrtValueImage *image,const uint8_t *metadata,
    size_t metadata_size,const void *error,size_t error_size) {
    XrtExecutionBinding *binding=exec_binding(exec);
    XR_CHECK(binding,"Uncaught errors require an active execution root");
    XrtErrorSnapshot *failure=NULL;
    XrtManagedStatus status=error_snapshot_create(binding->strings,NULL,image,metadata,metadata_size,
        error,error_size,&failure);
    if (status!=XRT_MANAGED_OK) return xrt_fail_managed(exec,status,0);
    return xrt_fail_publish(exec,(XrtExecutionFailure){.kind=XRT_FAILURE_UNCAUGHT_ERROR,.detail.error=failure});
}
XRAY_API_NORET void xrt_uncaught_error(const XrtValueImage *image,const uint8_t *metadata,size_t metadata_size,
    const void *error,size_t error_size) {
    XrtExec *exec=xrt_exec_current();
    (void)xrt_fail_uncaught_error(exec,image,metadata,metadata_size,error,error_size);
    xrt_exec_raise(exec);
}

XR_FUNC XR_NORET void xrt_value_failure_publish(XrtValueFailure failure) {
    XrtExec *exec = xrt_exec_current();
    (void)xrt_fail_value(exec, failure);
    xrt_exec_raise(exec);
}
XR_FUNC XR_NORET void xrt_value_failure(XrXirValueStatus status, uint32_t source_id) {
    xrt_value_failure_publish((XrtValueFailure){.status=status,.source_id=source_id});
}
static XR_NORET void native_failure_exit(const XrtSourceMap *map, XrtExecutionFailure *failure);
XR_FUNC bool xrt_execution_failure_copy(const XrtExecutionFailure *source, XrtExecutionFailure *empty) {
    if (!source || !empty || empty == source) return false;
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
    XrtManagedHeader *message = failure->kind == XRT_FAILURE_MESSAGE_PANIC ? failure->detail.message.message : NULL;
    XrtErrorSnapshot *error = NULL;
    if (failure->kind == XRT_FAILURE_TRY_ASSERT) error = failure->detail.assertion;
    if (failure->kind == XRT_FAILURE_UNCAUGHT_ERROR) error = failure->detail.error;
    XrtDeadlockReport *deadlock = failure->kind == XRT_FAILURE_DEADLOCK ? failure->detail.deadlock : NULL;
    *failure = (XrtExecutionFailure){0};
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
    XRT_PROVEN(source_id <= binding->map.count, "a receiving operation names a source of its execution");
    /* A rollback failure on another runner has already claimed the receiver:
     * the execution is ending and nothing more is received. */
    if (temp_receiver_taken(binding)) return (XrtHostTempResult){.managed=XRT_MANAGED_CLOSED};
    return (XrtHostTempResult){0};
}
XR_FUNC XrtHostLinkResult xrt_execution_link_result(const XrtManagedHeader *path, bool follow,
    uint32_t source_id, XrtManagedHeader **empty) {
    XrtHostTempResult admitted = xrt_execution_receiving_admission(source_id);
    if (admitted.managed != XRT_MANAGED_OK)
        return (XrtHostLinkResult){.managed=admitted.managed};
    /* An absent receiving binding has no place to publish a present answer,
     * so the query must not run at all. The caller reports the missing
     * binding rather than the host's empty optional. */
    if (admitted.host != XR_OS_IO_OK) return (XrtHostLinkResult){.host=admitted.host};
    return xrt_host_link_text_publish(path, follow, source_id, empty);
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
XR_FUNC XR_NORET void xrt_execution_temp_failure_take(XrtTempFailure *owned) {
    XrtExec *exec = xrt_exec_current();
    (void)xrt_fail_temp_take(exec, owned);
    xrt_exec_raise(exec);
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
XR_FUNC XR_NORET void xrt_deadlock_failure_take(XrtDeadlockReport **owned) {
    XrtExec *exec = xrt_exec_current();
    (void)xrt_fail_deadlock_take(exec, owned);
    xrt_exec_raise(exec);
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
XR_FUNC XR_NORET void xrt_message_panic_take(XrtManagedHeader **owned, uint32_t code, uint32_t source_id) {
    XrtExec *exec = xrt_exec_current();
    (void)xrt_fail_message_take(exec, owned, code, source_id);
    xrt_exec_raise(exec);
}
XRAY_API XrtStatus xrt_assert_check(XrtExec *exec, uint8_t condition, const XrtStringBacking *message,
    uint32_t source_id) {
    XR_CHECK(condition <= 1 && message, "assertion operands are an evaluated Bool and genuine String borrow");
    if (condition) return XRT_STATUS_OK;
    XrtManagedHeader *owned = (XrtManagedHeader *)&message->managed;
    if (!xrt_managed_retain(owned)) return xrt_fail_managed(exec, XRT_MANAGED_REFCOUNT, source_id);
    return xrt_fail_message_take(exec, &owned, 445, source_id);
}
XRAY_API void xrt_assert_condition(uint8_t condition, const XrtStringBacking *message, uint32_t source_id) {
    if (condition) return;
    XrtExec *exec = xrt_exec_current();
    (void)xrt_assert_check(exec, condition, message, source_id);
    xrt_exec_raise(exec);
}
XRAY_API XrtStatus xrt_fail_bounds(XrtExec *exec, uint32_t source_id) {
    return xrt_fail_value(exec, (XrtValueFailure){.status=XR_XIR_VALUE_BOUNDS,.source_id=source_id});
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
    bool exit_on_blocking_exhaustion;
} XrtExecutionHooks;

static void drop_guarded_result(const XrtExecutionHooks *hooks) {
    if (!hooks->result_guard || !hooks->result_guard->owner) return;
    XrtManagedHeader **owner = hooks->result_guard->owner;
    XrtManagedHeader *owned = *owner;
    *owner = NULL;
    xrt_managed_drop(owned);
}
/* Mutable managed-value state belongs to the caller of this setjmp function. */
static XrtExecutionStatus run_bound_tasks(const XrtSourceMap *map, XrtExecutionFailure *failure,
    XrtSynchronousRoot root, void *context, XrtValueRoot *strings, XrtExecutionHooks hooks, XrtScheduler *tasks) {
    jmp_buf target;
    XrtExecutionBinding binding = {.worker_state=xrt_native_values_worker_state(strings), .map = *map, .previous = current_execution,
        .target = &target, .failure = failure, .strings = strings,
        .host_control = hooks.control, .temp = hooks.temp, .tasks = tasks,
        .result_guard = hooks.result_guard, .root_driver = true};
    bind_execution(&binding);
    const XrtValueBinding previous_strings = xrt_value_root_bind((XrtValueBinding){.root=strings,.sources=map->count});
    XrtExecutionStatus result = XRT_EXECUTION_COMPLETED;
    if (XRT_SETJMP(target) == 0) {
        XrtManagedStatus started = xrt_sched_init(tasks);
        if (started != XRT_MANAGED_OK) (void)xrt_fail_managed(&binding.exec, started, 0);
        else {
            root(context);
            xrt_sched_require_host_uninstalled(tasks);
            if (xrt_sched_has_runnable(tasks)) {
                XrtManagedStatus drained = xrt_sched_drain(tasks);
                if (drained != XRT_MANAGED_OK) (void)xrt_fail_managed(&binding.exec, drained, 0);
            }
            if (binding.exec.status == XRT_STATUS_OK && xrt_sched_live(tasks)) {
                if (xrt_sched_report_shutdown(&binding.exec, tasks) == XRT_STATUS_OK)
                    (void)xrt_sched_require_finished(&binding.exec, tasks);
            }
        }
        if (binding.exec.status != XRT_STATUS_OK) {
            landing_receive(&binding);
            landing_restore(tasks,0);
            result = XRT_EXECUTION_FAILURE;
        }
    } else {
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

static const char *execution_environment(const char *name, char *buffer, size_t capacity) {
#if defined(_MSC_VER)
    size_t length = 0;
    return getenv_s(&length, buffer, capacity, name) == 0 && length ? buffer : NULL;
#else
    (void)buffer;
    (void)capacity;
    return getenv(name);
#endif
}

/* A decimal setting from the environment; zero when absent or malformed. */
static unsigned environment_unsigned(const char *name) {
    char setting[32];
    const char *digits = execution_environment(name, setting, sizeof(setting));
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

static XrtExecutionStatus run_bound(const XrtSourceMap *map, XrtExecutionFailure *failure,
    XrtSynchronousRoot root, void *context, XrtValueRoot *strings, XrtExecutionHooks hooks) {
    char setting[32];
    const char *workers = execution_environment("XRAY_WORKERS", setting, sizeof(setting));
    char *end=NULL;
    long requested=workers ? strtol(workers,&end,10) : 0;
    XrtScheduler tasks = {.values=strings,.sources=map,
        .requested_workers=requested>=2 && end && !*end ? (uint8_t)(requested>XR_MAX_WORKERS ? XR_MAX_WORKERS : requested) : 1,
        .scheduler_seed=environment_unsigned("XRAY_SCHEDULER_SEED"),
        .blocking_limits={.initial=environment_unsigned("XRAY_BLOCKING_THREADS"),
            .maximum=environment_unsigned("XRAY_BLOCKING_THREADS_MAX")},
        .exit_on_blocking_exhaustion=hooks.exit_on_blocking_exhaustion};
    /* Registration mutates state outside the setjmp-owning activation. */
    XrtRootResultGuard result_guard = {0};
    hooks.result_guard = &result_guard;
    return run_bound_tasks(map,failure,root,context,strings,hooks,&tasks);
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

XRAY_API void xrt_run_standalone_receiving_temp(const XrtSourceMap *map, XrtSynchronousRoot root,
    void *context) {
    XR_CHECK(root && source_map_valid(map), "A receiving standalone root requires a valid prepared map");
    xrt_io_standalone_begin();
    XrtValueRoot strings = {0};
    XrtExecutionFailure failure = {0};
    XrtTempFailure receiver = {0};
    const XrtExecutionHooks hooks = {.close_metadata=xr_os_io_file_metadata_close, .temp=&receiver,
        .exit_on_blocking_exhaustion=true};
    if (run_bound(map, &failure, root, context, &strings, hooks) == XRT_EXECUTION_FAILURE)
        native_failure_exit(map, &failure);
    /* A completed run owns no rollback obligation. */
    XR_CHECK(!receiver.owner, "a completed standalone run holds no temporary rollback");
}
XRAY_API void xrt_run_standalone(const XrtSourceMap *map, XrtSynchronousRoot root, void *context) {
    XR_CHECK(root && source_map_valid(map), "A standalone root requires a valid prepared source map");
    xrt_io_standalone_begin();
    XrtValueRoot strings = {0};
    XrtExecutionFailure failure = {0};
    /* A failed drain leaves the handle owned until standalone process exit. */
    const XrtExecutionHooks hooks = {.close_metadata=xr_os_io_file_metadata_close,
        .exit_on_blocking_exhaustion=true};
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
    void *context, const XrtModuleLayoutSpec *spec) {
    XR_CHECK(root && spec && source_map_valid(map), "A state root requires a prepared map and layout");
    xrt_io_standalone_begin();
    XrtValueRoot values = {0};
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
        .exit_on_blocking_exhaustion=true};
    XrtExecutionStatus result = run_bound(map, &failure, state_root_invoke, &invocation, &values, hooks);
    xrt_module_state_drop(&state);
    if (result == XRT_EXECUTION_FAILURE) native_failure_exit(map, &failure);
}

XRAY_API void xrt_run_standalone_state_receiving_temp(const XrtSourceMap *map, XrtSynchronousStateRoot root,
    void *context, const XrtModuleLayoutSpec *spec) {
    XR_CHECK(root && spec && source_map_valid(map), "A receiving state root requires a prepared map and layout");
    xrt_io_standalone_begin();
    XrtValueRoot values = {0};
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
        .exit_on_blocking_exhaustion=true};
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
    XrtSourceMap map = {xrt_locations_get(locations, 1), xrt_locations_count(locations)};
    return run_bound(&map, failure, root, context, strings, hooks);
}

XR_FUNC XrtExecutionStatus xrt_run_process_owned(const XrtLocationOwner *locations,
    XrtExecutionFailure *failure, XrtSynchronousRoot root, void *context, XrtValueRoot *strings,
    XrtTempFailure *receiver) {
    const XrtExecutionHooks hooks = {.close_metadata=xr_os_io_file_metadata_close, .temp=receiver,
        .exit_on_blocking_exhaustion=true};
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
    const XrtHostExecutionControl *control) {
    const XrtExecutionHooks hooks = {.close_metadata=close_metadata, .control=control, .retirement=retirement};
    return run_embedded_owned(locations, failure, root, context, strings, hooks);
}

struct XrtTestSession {
    XrtModuleLayout *layout;
    XrtModuleState *state;
    XrtValueRoot native_root;
    const XrtNativeTestFile *native_file;
    XrtLocationOwner *locations;
    XrtMetadataCloser close_metadata;
    bool active, initialized, initialization_failed;
};

XR_FUNC XrtManagedStatus xrt_test_session_create(const XrtModuleLayoutSpec *spec, XrtManagedLease code,
    XrtTestSession **output) {
    XRT_PROVEN(output && !*output, "a test session is created into an empty output");
    XrtTestSession *session = xr_calloc(1, sizeof(*session));
    if (!session) return XRT_MANAGED_OOM;
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (spec) {
        XrtBillingOwner *billing = NULL;
        status = xrt_billing_owner_new(NULL, SIZE_MAX, &billing);
        if (status == XRT_MANAGED_OK)
            status = xrt_module_layout_new(billing, spec, code, &session->layout);
        if (status == XRT_MANAGED_OK)
            status = xrt_module_state_new(session->layout, billing, &session->state);
        if (billing) xrt_billing_owner_drop(billing);
    }
    if (status != XRT_MANAGED_OK) {
        xrt_test_session_free(&session);
        return status;
    }
    *output = session;
    return XRT_MANAGED_OK;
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
} XrtNativeTestAction;

static XrtExecutionStatus native_test_step(void *context, XrtModuleLayout *layout,
    XrtModuleState *state, bool initialize) {
    (void)layout;
    XrtNativeTestAction *action = context;
    XrtTestSession *session = action->session;
    const XrtNativeTestFile *file = session->native_file;
    XrtValueRoot *root = &session->native_root;
    XrOsIoStatus closed = xrt_value_root_drain_with(root, session->close_metadata);
    if (closed != XR_OS_IO_OK) {
        *action->failure = (XrtExecutionFailure){.kind=XRT_FAILURE_VALUE,
            .detail.value={.status=xrt_host_io_failure(closed)}};
        return XRT_EXECUTION_FAILURE;
    }
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(root, &billing);
    if (status != XRT_MANAGED_OK) {
        *action->failure = (XrtExecutionFailure){.kind=XRT_FAILURE_VALUE,
            .detail.value={.status=xrt_managed_value_status(status)}};
        return XRT_EXECUTION_FAILURE;
    }
    if (state) xrt_native_values_use_state(root, state, file->state->values);
    XrtStateInvocation invocation = {
        initialize ? file->initializer : file->actions[action->action], NULL, state};
    return xrt_run_embedded_test_action(session->locations, action->failure, state_root_invoke,
        &invocation, root, session->close_metadata, initialize ? NULL : action->hook,
        initialize ? NULL : action->control);
}

XR_FUNC XrtManagedStatus xrt_test_session_create_native_with_metadata_close(const XrtNativeTestFile *file,
    XrtMetadataCloser close_metadata, XrtTestSession **output) {
    XRT_PROVEN(file && file->sources && file->initializer && file->actions && file->action_count &&
        close_metadata && output && !*output, "a compiled test file has sources, an initializer and actions");
    XrtTestSession *session = NULL;
    XrtManagedStatus status = xrt_test_session_create(file->state, (XrtManagedLease){0}, &session);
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
    const XrtTestRetirementHook *hook, const XrtHostExecutionControl *control, XrtExecutionFailure *failure) {
    const XrtNativeTestFile *file = session ? session->native_file : NULL;
    if (!file || action >= file->action_count || !file->actions[action] || !failure ||
        (control && !control->current)) return XRT_EXECUTION_INVALID;
    XrtNativeTestAction request = {session, failure, action, hook, control};
    return xrt_test_session_run(session, native_test_step, &request);
}

XR_FUNC XrtExecutionStatus xrt_test_session_run_native(XrtTestSession *session, uint32_t action,
    XrtExecutionFailure *failure) {
    return run_native_test_action(session, action, NULL, NULL, failure);
}

XR_FUNC XrtExecutionStatus xrt_test_session_run_native_controlled(XrtTestSession *session, uint32_t action,
    const XrtHostExecutionControl *control, XrtExecutionFailure *failure) {
    return run_native_test_action(session, action, NULL, control, failure);
}

XR_FUNC XrtExecutionStatus xrt_test_session_run_native_with_retirement_hook(XrtTestSession *session,
    uint32_t action, const XrtTestRetirementHook *hook, XrtExecutionFailure *failure) {
    return run_native_test_action(session, action, hook, NULL, failure);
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
    XrtErrorField scalar=failure->values[node.type-1];
    if (scalar.type==XR_POD_SCALAR_COUNT) {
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
        failure->values[field].type==XR_POD_SCALAR_COUNT) return false;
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
XR_FUNC bool xrt_message_panic_report(uint32_t code, const char *message, size_t length,
    const XrtSourceLocation *source) {
    return xrt_message_panic_format(code, message, length, source, &(XrValueFormatSink){NULL, panic_write});
}
static XR_NORET void native_failure_exit(const XrtSourceMap *map, XrtExecutionFailure *failure) {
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
    if (!xr_value_format_panic(sink, failure->detail.panic.code, 0, 0, 0, 0, NULL, 0, 0)) {
        static const char fallback[] = "XR_RUN_6005: cannot render uncaught typed panic\n";
        (void)xrt_io_write(2, fallback, sizeof(fallback) - 1);
    }
    _Exit(1);
}

XRAY_API XrtStatus xrt_fail_null_unwrap(XrtExec *exec, uint32_t source_id) {
    XrtExecutionBinding *binding = exec_binding(exec);
    XR_CHECK(binding && source_id <= binding->map.count,
        "Null unwrap uses the active execution and its actual source point");
    return xrt_fail_publish(exec, (XrtExecutionFailure){.kind=XRT_FAILURE_NULL_UNWRAP,
        .detail.panic=(XrtArithmeticPanic){413, source_id}});
}
XRAY_API_NORET void xrt_null_unwrap(uint32_t source_id) {
    XrtExec *exec = xrt_exec_current();
    (void)xrt_fail_null_unwrap(exec, source_id);
    xrt_exec_raise(exec);
}

XRAY_API void xrt_range_check(int64_t start, int64_t end, int64_t length, uint32_t source_id) {
    if (!xr_range_valid(start, end, length)) xrt_value_failure(XR_XIR_VALUE_BOUNDS, source_id);
}

XRAY_API XrtStatus xrt_fail_typed(XrtExec *exec, uint32_t code, uint32_t source_id) {
    XrtExecutionBinding *binding = exec_binding(exec);
    XR_CHECK(binding && (code == 420 || code == 421 || code == 422 || code == 431 ||
        code == XR_ERR_STRING_SLICE_RANGE || code == XR_ERR_CORO_CHANNEL_CLOSED || code == XR_ERR_CORO_DEADLOCK ||
        code == XR_ERR_MOD_UNINITIALIZED) && source_id <= binding->map.count,
        "Typed panic requires an active execution, admitted code and source id");
    return xrt_fail_publish(exec, (XrtExecutionFailure){.kind=XRT_FAILURE_TYPED_PANIC,
        .detail.panic=(XrtArithmeticPanic){code, source_id}});
}
XRAY_API_NORET void xrt_typed_panic(uint32_t code, uint32_t source_id) {
    XrtExec *exec = xrt_exec_current();
    (void)xrt_fail_typed(exec, code, source_id);
    xrt_exec_raise(exec);
}
XRAY_API_NORET void xrt_arithmetic_panic(uint32_t code, uint32_t source_id) {
    XR_CHECK(code == 420 || code == 421 || code == 422, "arithmetic operations use their admitted panic codes");
    xrt_typed_panic(code, source_id);
}

static XrtStatus clock_fail(XrtExec *exec, uint32_t kind, uint32_t source_id, XrtHostClockReason reason) {
    return xrt_fail_publish(exec, (XrtExecutionFailure){.kind=XRT_FAILURE_HOST_CLOCK,
        .detail.clock=(XrtHostClockFailure){kind, source_id, reason}});
}
static XR_NORET void clock_failure(uint32_t kind, uint32_t source_id, XrtHostClockReason reason) {
    XrtExec *exec = xrt_exec_current();
    (void)clock_fail(exec, kind, source_id, reason);
    xrt_exec_raise(exec);
}
XR_FUNC XrtStatus xrt_fail_timer_clock(XrtExec *exec, uint32_t source_id) {
    return clock_fail(exec, 3, source_id, XRT_CLOCK_READ_FAILED);
}
XR_FUNC XR_NORET void xrt_execution_timer_clock_failure(uint32_t source_id) {
    clock_failure(3, source_id, XRT_CLOCK_READ_FAILED);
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
static int64_t clock_read_entry(uint32_t kind, uint32_t source_id) {
    XrtExec *exec = xrt_exec_current();
    int64_t reading = clock_read(exec, kind, source_id);
    xrt_exec_bridge(exec);
    return reading;
}
XRAY_API int64_t xrt_clock_realtime_nanos(uint32_t source_id) {
    return clock_read_entry(1, source_id);
}
XRAY_API int64_t xrt_clock_process_cpu_nanos(uint32_t source_id) {
    return clock_read_entry(2, source_id);
}
XRAY_API int64_t xrt_clock_monotonic_nanos(uint32_t source_id) {
    return clock_read_entry(3, source_id);
}
XRAY_API int64_t xrt_clock_utc_offset_at(int64_t seconds, uint32_t source_id) {
    const XrtExecutionBinding *binding = current_execution;
    XR_CHECK(binding && source_id <= binding->map.count,
        "UTC offset queries require an active execution and registered source id");
    int64_t minutes = 0;
    if (xr_time_utc_offset_at(seconds, &minutes)) return minutes;
    clock_failure(4, source_id, XRT_CLOCK_OUT_OF_RANGE);
}
