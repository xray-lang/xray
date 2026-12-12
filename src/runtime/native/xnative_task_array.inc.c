/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_array_backing.h"
#include "xnative_place.h"
#include "xray_native_task_array.h"

/* Array owners can survive the scheduler when an execution root is drained
 * last. The backing Ops leases this domain; detach clears its weak scheduler
 * before shutdown destroys any task records. */
typedef struct XrtTaskArrayDomain {
    _Atomic(int32_t) references;
    _Atomic(uint32_t) uses;
    XrtBillingOwner *billing;
    XrtScheduler *scheduler;
    XrtManagedOps *ops;
    XrtValueKind kind;
} XrtTaskArrayDomain;

#define TASK_ARRAY_DOMAIN_CLOSED (UINT32_C(1) << 31)

/* A shared backing may release its final scheduler pins at any runner. A
 * counted use keeps the weak scheduler link valid until that release ends. */
static XrtScheduler *task_array_domain_enter(XrtTaskArrayDomain *domain) {
    uint32_t uses = atomic_load_explicit(&domain->uses, memory_order_relaxed);
    do {
        if (uses & TASK_ARRAY_DOMAIN_CLOSED) return NULL;
        XR_CHECK(uses < TASK_ARRAY_DOMAIN_CLOSED - 1, "Task Array domain users fit the open count");
    } while (!atomic_compare_exchange_weak_explicit(&domain->uses, &uses, uses + 1,
        memory_order_acquire, memory_order_relaxed));
    return domain->scheduler;
}

static void task_array_domain_leave(XrtTaskArrayDomain *domain) {
    uint32_t uses = atomic_fetch_sub_explicit(&domain->uses, 1, memory_order_release);
    XR_CHECK(uses & (TASK_ARRAY_DOMAIN_CLOSED - 1), "a Task Array domain use ends once");
}

static bool task_array_domain_retain(void *context) {
    XrtTaskArrayDomain *domain = context;
    return xr_signed_rc_retain(&domain->references);
}
static void task_array_domain_drop(void *context) {
    XrtTaskArrayDomain *domain = context;
    if (xr_signed_rc_release(&domain->references) != XR_SIGNED_RC_LAST) return;
    XrtBillingOwner *billing = domain->billing;
    xrt_managed_metadata_free(billing,domain,sizeof(*domain));
    xrt_billing_owner_drop(billing);
}
static XrtTaskHandle task_array_row(const XrtArrayBacking *array, size_t i) {
    XrtTaskHandle id;
    memcpy(&id,array->elements + i * sizeof(id),sizeof(id));
    return id;
}
static void task_array_drop_rows(XrtManagedHeader *owner, void *context) {
    XrtTaskArrayDomain *domain = context;
    XrtArrayBacking *array = (XrtArrayBacking *)owner;
    XrtScheduler *s = task_array_domain_enter(domain);
    if (!s) return;
    /* Managed finalizers must return normally. Retiring the final handle pins
     * an unobserved failure until the next ordinary scheduler boundary. */
    while (array->length) {
        XrtTaskHandle id = task_array_row(array,--array->length);
        XR_CHECK(release_shared_task_owner(s,id) == XRT_MANAGED_OK,"each initialized task row owns one handle");
    }
    task_array_domain_leave(domain);
}
/* An aggregate keeps its input array until a row finishes or the wait is
 * cancelled, and either can happen on another runner. Its reference is
 * therefore shared: a local count belongs to the thread that holds it. The
 * rows are handles, so the array is a leaf and needs no graph publication. */
static void task_array_share_scheduler(XrtScheduler *s) {
    XrtSchedCore *core = s->core;
    if (!core->hold.solo) return;
    xrt_core_lock(core);
    sched_leave_solo(core);
    xrt_core_unlock(core);
}

static bool task_array_retain_shared(XrtScheduler *s, XrtManagedHeader *owner) {
    task_array_share_scheduler(s);
    return xr_signed_rc_retain_published_leaf(&owner->references);
}
static unsigned task_array_family(XrtValueKind kind) {
    return kind == XRT_VALUE_ARRAY_TASK_STRING ? 2 : (unsigned)(kind == XRT_VALUE_ARRAY_TASK_UNIT);
}

/* An Array owns scheduler pins, not managed links to their results. Only
 * that scheduler can publish a new local backing into its shared count band. */
static XrtManagedStatus task_array_publication_owners(XrtManagedHeader *owner, void *context,
    XrtManagedOwnerVisitor visit, void *visitor) {
    (void)owner;
    (void)visit;
    (void)visitor;
    const XrtTaskArrayDomain *domain = context;
    const XrtScheduler *s = xrt_execution_tasks();
    XRT_PROVEN(s && domain == atomic_load_explicit(&s->task_arrays[task_array_family(domain->kind)],
        memory_order_acquire), "only the origin execution publishes its own Task Array");
    return XRT_MANAGED_OK;
}
static void task_array_share_payload(void *context) {
    const XrtTaskArrayDomain *domain = context;
    XrtScheduler *s = xrt_execution_tasks();
    XR_CHECK(s && s == domain->scheduler, "the origin execution commits its own Task Array publication");
    task_array_share_scheduler(s);
}

static XrtManagedStatus task_array_create(XrtScheduler *, XrtValueKind, unsigned, XrtTaskArrayDomain **);
static XrtManagedStatus task_array_setup(XrtScheduler *s, XrtValueKind kind, XrtTaskArrayDomain **out) {
    XRT_PROVEN(xrt_value_kind_is_task_array(kind), "a Task Array names a Task element kind");
    unsigned index = task_array_family(kind);
    XrtManagedStatus status = prepare(s);
    if (status != XRT_MANAGED_OK) return status;
    if ((*out = atomic_load_explicit(&s->task_arrays[index], memory_order_acquire))) return XRT_MANAGED_OK;
    xrt_sched_lock(s);
    status = task_array_create(s,kind,index,out);
    xrt_sched_unlock(s);
    return status;
}
/* Under the lock. A domain is published once; readers that find it skip the
 * lock. */
static XrtManagedStatus task_array_create(XrtScheduler *s, XrtValueKind kind, unsigned index,
    XrtTaskArrayDomain **out) {
    if ((*out = atomic_load_explicit(&s->task_arrays[index], memory_order_relaxed))) return XRT_MANAGED_OK;
    if (!xrt_billing_owner_retain(s->billing)) return XRT_MANAGED_REFCOUNT;
    void *block = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(s->billing,sizeof(XrtTaskArrayDomain),&block);
    if (status != XRT_MANAGED_OK) {
        xrt_billing_owner_drop(s->billing);
        return status;
    }
    XrtTaskArrayDomain *domain = block;
    *domain = (XrtTaskArrayDomain){.billing=s->billing,.scheduler=s,.kind=kind};
    atomic_init(&domain->references, -1);
    atomic_init(&domain->uses, 0);
    const XrtRuntimeTypeSpec spec = {
        .fixed_size=sizeof(XrtArrayBacking),.alignment=_Alignof(XrtArrayBacking),
        .capacity_offset=offsetof(XrtArrayBacking,capacity),.stride=sizeof(XrtTaskHandle),
        .code={domain,task_array_domain_retain,task_array_domain_drop},.drop_payload=task_array_drop_rows
    };
    XrtRuntimeTypePlan *plan = NULL;
    status = xrt_runtime_type_plan_new_shared_payload(s->billing, &spec,
        task_array_publication_owners, task_array_share_payload, &plan);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(s->billing,plan,&domain->ops);
    if (plan) xrt_runtime_type_plan_drop(plan);
    /* Stored and returned apart: MSVC gives an assignment to an atomic object
     * the value the object held before. */
    if (status == XRT_MANAGED_OK) {
        atomic_store_explicit(&s->task_arrays[index], domain, memory_order_release);
        *out = domain;
    } else task_array_domain_drop(domain);
    return status;
}
/* After the last scheduler producer has left, close every weak link before
 * the core returns to its single-threaded retirement state. */
static void task_array_detach(XrtScheduler *s) {
    for (size_t i = 0; i < sizeof(s->task_arrays) / sizeof(s->task_arrays[0]); ++i) {
        XrtTaskArrayDomain *domain = atomic_load_explicit(&s->task_arrays[i], memory_order_acquire);
        if (!domain) continue;
        uint32_t previous = atomic_fetch_or_explicit(&domain->uses, TASK_ARRAY_DOMAIN_CLOSED, memory_order_acq_rel);
        XR_CHECK(!(previous & TASK_ARRAY_DOMAIN_CLOSED), "each Task Array domain closes once");
        if (previous) {
            while (atomic_load_explicit(&domain->uses, memory_order_acquire) != TASK_ARRAY_DOMAIN_CLOSED)
                xr_thread_yield();
        }
        domain->scheduler = NULL;
        atomic_store_explicit(&s->task_arrays[i], NULL, memory_order_relaxed);
        xrt_managed_ops_drop(domain->ops);
        domain->ops=NULL;
        task_array_domain_drop(domain);
    }
}
static XrtManagedStatus task_array_append_row(XrtScheduler *s, XrtArrayBacking *array, XrtTaskHandle id) {
    XRT_PROVEN(id && id != XRT_TASK_PARKED && id != XRT_TASK_YIELD && id->scheduler == s,
        "a Task Array row is a task handle of its own scheduler");
    XrtManagedStatus status = xrt_sched_retain(s,id);
    if (status == XRT_MANAGED_OK) {
        memcpy(array->elements + array->length * sizeof(id), &id, sizeof(id));
        ++array->length;
    }
    return status;
}
static XrtTaskArrayDomain *task_array_domain(const XrtManagedHeader *owner) {
    const XrtRuntimeTypeSpec *spec = xrt_managed_producer_spec(owner,task_array_domain_retain,task_array_domain_drop);
    return spec ? spec->code.context : NULL;
}
XRAY_API bool xrt_task_array_matches(const XrtManagedHeader *owner, XrtValueKind kind) {
    XrtTaskArrayDomain *domain = task_array_domain(owner);
    return domain && domain->kind==kind;
}
static const XrtArrayBacking *task_array_backing(XrtScheduler *s, const XrtManagedHeader *owner) {
    if (!s || !owner) return NULL;
    for (size_t i=0; i<sizeof(s->task_arrays)/sizeof(s->task_arrays[0]); ++i) {
        const XrtTaskArrayDomain *domain = atomic_load_explicit(&s->task_arrays[i], memory_order_acquire);
        if (domain && owner->ops==domain->ops) return (const XrtArrayBacking *)owner;
    }
    return NULL;
}
XRAY_API XrtManagedStatus xrt_native_task_array_create_checked(
    XrtValueKind kind, const XrtTaskHandle *items, size_t count, XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty && (!count || items), "a Task Array literal passes its rows and an empty output");
    size_t capacity;
    XrtManagedStatus status = xrt_array_backing_growth_capacity(sizeof(XrtArrayBacking),0,count,sizeof(XrtTaskHandle),&capacity);
    if (status != XRT_MANAGED_OK) return status;
    XrtScheduler *s = xrt_execution_tasks();
    XrtTaskArrayDomain *domain=NULL;
    status = task_array_setup(s,kind,&domain);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedPending pending = {0};
    size_t bytes = sizeof(XrtArrayBacking) + capacity * sizeof(XrtTaskHandle);
    status = xrt_managed_prepare(domain->ops,bytes,&pending);
    if (status != XRT_MANAGED_OK) return status;
    for (size_t i=0; i<count && status==XRT_MANAGED_OK; ++i)
        status=task_array_append_row(s,(XrtArrayBacking *)pending.value,items[i]);
    if (status == XRT_MANAGED_OK) status = xrt_managed_commit(&pending,empty);
    /* Abort retires the committed row prefix of a failed construction. */
    if (status != XRT_MANAGED_OK) xrt_managed_abort(&pending);
    return status;
}
XRAY_API XrtManagedHeader *xrt_native_task_array_create(
    XrtValueKind kind, const XrtTaskHandle *items, size_t count, uint32_t source) {
    XrtManagedHeader *made=NULL;
    XrtManagedStatus status=xrt_native_task_array_create_checked(kind,items,count,&made);
    if (status!=XRT_MANAGED_OK) xrt_native_managed_failure(status,source);
    return made;
}
XRAY_API XrtManagedStatus xrt_native_task_array_aggregate_checked(XrtValueKind kind, bool first,
    const XrtTaskHandle *items, size_t count, uint32_t source, XrtTaskHandle *empty) {
    XRT_PROVEN(empty && !*empty && xrt_value_kind_is_task_array(kind) && (!count || items) &&
        (first || kind == XRT_VALUE_ARRAY_TASK_I64), "a Task aggregate names its rows, kind and an empty output");
    XrtManagedHeader *owner = NULL;
    XrtManagedStatus status = xrt_native_task_array_create_checked(kind, items, count, &owner);
    if (status == XRT_MANAGED_OK) {
        status = first ? xrt_native_task_first_checked(owner, source, empty) :
            xrt_native_task_all_i64_checked(owner, source, empty);
    }
    xrt_managed_drop(owner);
    return status;
}
typedef struct TaskArrayEdit {
    XrtScheduler *scheduler;
    const XrtArrayBacking *source;
    XrtTaskHandle item;
    bool applied;
} TaskArrayEdit;
static XrtManagedStatus task_array_try_append(XrtManagedHeader *owner, void *context) {
    TaskArrayEdit *edit=context;
    edit->source=task_array_backing(edit->scheduler,owner);
    XRT_PROVEN(edit->source, "an edited Task Array belongs to its scheduler");
    if (edit->source->length==edit->source->capacity || !xr_signed_rc_unique(&owner->references)) return XRT_MANAGED_OK;
    XrtManagedStatus status=task_array_append_row(edit->scheduler,(XrtArrayBacking *)owner,edit->item);
    edit->applied=status==XRT_MANAGED_OK;
    return status;
}
/* The update holds the binding's domain until the grown backing is
 * published. A unique source's rows move instead of gaining owners: the new
 * item is owned first, and the rows move only after commit, when nothing can
 * fail before publication. */
static XrtManagedStatus task_array_grow_append(XrtPlaceUpdate *update, TaskArrayEdit *edit) {
    const XrtArrayBacking *source=edit->source;
    size_t capacity;
    XrtManagedStatus status=xrt_array_backing_growth_capacity(sizeof(*source),source->capacity,
        source->length+1,sizeof(XrtTaskHandle),&capacity);
    if (status!=XRT_MANAGED_OK) return status;
    XrtManagedPending pending={0};
    status=xrt_managed_prepare(task_array_domain(&source->managed)->ops,
        sizeof(*source)+capacity*sizeof(XrtTaskHandle),&pending);
    if (status!=XRT_MANAGED_OK) return status;
    XrtArrayBacking *destination=(XrtArrayBacking *)pending.value;
    XrtArrayBacking *old=(XrtArrayBacking *)source;
    bool move=source->length && xr_signed_rc_unique(&old->managed.references);
    for (size_t i=0; !move && i<source->length && status==XRT_MANAGED_OK; ++i)
        status=task_array_append_row(edit->scheduler,destination,task_array_row(source,i));
    if (status==XRT_MANAGED_OK) status=task_array_append_row(edit->scheduler,destination,edit->item);
    XrtManagedHeader *made=NULL;
    if (status==XRT_MANAGED_OK) status=xrt_managed_commit(&pending,&made);
    if (status!=XRT_MANAGED_OK) {
        /* Abort retires the rows this call added. */
        xrt_managed_abort(&pending);
        return status;
    }
    if (move) {
        size_t count=source->length;
        memcpy(destination->elements+count*sizeof(XrtTaskHandle),&edit->item,sizeof(XrtTaskHandle));
        memcpy(destination->elements,source->elements,count*sizeof(XrtTaskHandle));
        destination->length=count+1;
        old->length=0;
    }
    xrt_place_update_publish(update,made);
    return XRT_MANAGED_OK;
}
XRAY_API XrtManagedStatus xrt_native_task_array_push_checked(XrtPlace binding, XrtTaskHandle item) {
    XrtPlaceUpdate update={0};
    XrtManagedStatus status=xrt_place_update_begin(binding,&update);
    if (status!=XRT_MANAGED_OK) return status;
    TaskArrayEdit edit={.scheduler=xrt_execution_tasks(),.item=item};
    status=task_array_try_append(xrt_place_update_owner(&update),&edit);
    if (status==XRT_MANAGED_OK && !edit.applied) status=task_array_grow_append(&update,&edit);
    xrt_place_update_end(&update);
    return status;
}
XRAY_API void xrt_native_task_array_push(XrtPlace binding, XrtTaskHandle item, uint32_t source) {
    XrtManagedStatus status=xrt_native_task_array_push_checked(binding,item);
    if (status!=XRT_MANAGED_OK) xrt_native_managed_failure(status,source);
}
XRAY_API XrtManagedStatus xrt_native_task_array_get_checked(const XrtManagedHeader *owner, int64_t index,
    XrtTaskHandle *empty) {
    XRT_PROVEN(empty && !*empty, "a task Array read fills an empty output");
    XrtScheduler *s=xrt_execution_tasks();
    const XrtArrayBacking *array=task_array_backing(s,owner);
    XRT_PROVEN(array, "a task Array read names a task Array of this execution");
    if (index<0 || (uint64_t)index>=array->length) return XRT_MANAGED_BOUNDS;
    XrtTaskHandle id=task_array_row(array,(size_t)index);
    XrtManagedStatus status=xrt_sched_retain(s,id);
    if (status==XRT_MANAGED_OK) *empty=id;
    return status;
}
XRAY_API XrtTaskHandle xrt_native_task_array_get(const XrtManagedHeader *owner, int64_t index, uint32_t source) {
    XrtTaskHandle id=0;
    XrtManagedStatus status=xrt_native_task_array_get_checked(owner,index,&id);
    if (status!=XRT_MANAGED_OK) xrt_native_managed_failure(status,source);
    return id;
}
XRAY_API int64_t xrt_native_task_array_length(const XrtManagedHeader *owner, uint32_t source) {
    const XrtArrayBacking *array=task_array_backing(xrt_execution_tasks(),owner);
    XRT_PROVEN(array, "a task Array read names a task Array of this execution");
    (void)source;
    return (int64_t)array->length;
}
