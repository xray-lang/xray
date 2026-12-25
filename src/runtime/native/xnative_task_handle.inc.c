/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_task_handle.inc.c - Task records as counted values
 *
 * KEY CONCEPT:
 *   A task record begins with the header of a managed value, whose count
 *   numbers the handles. Every handle is an ordinary owned reference, so an
 *   Array, a field or a closure keeps one like any other owner.
 *   A handle can outlive its scheduler. The records of a disposed scheduler
 *   therefore stay in their slabs, emptied, until the last handle is gone.
 */

/* What the task handles of one scheduler share. The type of the records
 * holds one reference, the scheduler or the last handle the other. */
typedef struct XrtTaskDomain {
    _Atomic(int32_t) references;
    /* Threads outside the execution that are releasing a last handle, and
     * whether the scheduler has closed the domain to them. */
    _Atomic(uint32_t) uses;
    /* After the close: the records that a handle still names. Whoever brings
     * it to zero frees the domain. The bias keeps it away from zero until the
     * scheduler has counted those records. */
    _Atomic(int64_t) held;
    XrtBillingOwner *billing;
    /* Valid while the domain is open. */
    XrtScheduler *scheduler;
    XrtManagedOps *ops;
    /* The slabs of a disposed scheduler. */
    XrtTaskSlab *slabs;
} XrtTaskDomain;
#define TASK_DOMAIN_CLOSED (UINT32_C(1) << 31)
#define TASK_DOMAIN_HELD_BIAS (INT64_C(1) << 62)

/* Only the address matters: it names the type of every task record. */
static unsigned char task_record_key;

static bool task_domain_retain(void *context) {
    XrtTaskDomain *domain = context;
    return xr_signed_rc_retain(&domain->references);
}
static void task_domain_drop(void *context) {
    XrtTaskDomain *domain = context;
    if (xr_signed_rc_release(&domain->references) != XR_SIGNED_RC_LAST) return;
    XrtBillingOwner *billing = domain->billing;
    xrt_managed_metadata_free(billing, domain, sizeof(*domain));
    xrt_billing_owner_drop(billing);
}

/* A counted use keeps the scheduler from closing the domain, and so from
 * going away, until the use ends. */
static XrtScheduler *task_domain_enter(XrtTaskDomain *domain) {
    uint32_t uses = atomic_load_explicit(&domain->uses, memory_order_relaxed);
    do {
        if (uses & TASK_DOMAIN_CLOSED) return NULL;
        XR_CHECK(uses < TASK_DOMAIN_CLOSED - 1u, "the uses of a task domain fit the open count");
    } while (!atomic_compare_exchange_weak_explicit(&domain->uses, &uses, uses + 1u,
        memory_order_acquire, memory_order_relaxed));
    return domain->scheduler;
}
static void task_domain_leave(XrtTaskDomain *domain) {
    uint32_t uses = atomic_fetch_sub_explicit(&domain->uses, 1u, memory_order_release);
    XR_CHECK(uses & (TASK_DOMAIN_CLOSED - 1u), "a use of a task domain ends once");
}
/* COUNT records of a disposed scheduler lost their last handle, or the
 * scheduler adds the number of those that still have one. */
static void task_domain_settle(XrtTaskDomain *domain, int64_t change) {
    if (atomic_fetch_add_explicit(&domain->held, change, memory_order_acq_rel) + change) return;
    for (XrtTaskSlab *slab = domain->slabs; slab;) {
        XrtTaskSlab *next = slab->next;
        xrt_metadata_parked_free_aligned(domain->billing, slab, XRT_TASK_SLAB_BYTES, _Alignof(XrtTaskSlab));
        slab = next;
    }
    xrt_managed_ops_drop(domain->ops);
    task_domain_drop(domain);
}

/* The last handles that this thread has still to retire. */
typedef struct TaskRetirement {
    XrtScheduler *scheduler;
    XrtTask *first, *last;
} TaskRetirement;
static XR_THREAD_LOCAL TaskRetirement *task_retirement;

/* Nobody can resolve a promise any more, so it ends cancelled; then the
 * handles' reference goes. */
static void handles_gone_one(XrtScheduler *s, XrtTask *t) {
    t->handles_gone = true;
    if (atomic_load_explicit(&t->state, memory_order_acquire) == TASK_PROMISE) {
        xrt_sched_lock(s);
        if (t->state == TASK_PROMISE) {
            if (t->promise.revoke == race_cancel_observation ||
                t->promise.revoke == all_cancel_observation ||
                t->promise.revoke == timeout_abandon)
                t->promise.revoke(t->promise.context);
            t->step.result = (XrtTaskResult){.kind = XRT_TASK_CANCELLED};
            finish(s, t);
        }
        xrt_sched_unlock(s);
    }
    xrt_sched_unpin(s, t);
}
/* A result can hold the last handle of another task, whose result holds the
 * next: what retiring one task releases waits until that task is done, so a
 * chain of any length takes one frame. */
static void handles_gone(XrtScheduler *s, XrtTask *t) {
    TaskRetirement *outer = task_retirement;
    if (outer && outer->scheduler == s) {
        if (outer->last) outer->last->release_next = t;
        else outer->first = t;
        outer->last = t;
        return;
    }
    TaskRetirement own = {.scheduler = s};
    task_retirement = &own;
    while (t) {
        handles_gone_one(s, t);
        t = own.first;
        if (!t) break;
        own.first = t->release_next;
        if (!own.first) own.last = NULL;
        t->release_next = NULL;
    }
    task_retirement = outer;
}

/* The drop_payload of a task record: its last handle is gone. A thread of the
 * execution retires the task itself. Another one passes the record on to the
 * entry thread, because the result may hold owners that only the execution
 * counts. After the scheduler, the record is empty and only its storage is left. */
static void task_handles_dropped(XrtManagedHeader *value, void *context) {
    XrtTaskDomain *domain = context;
    XrtTask *t = (XrtTask *)value;
    XrtScheduler *s = xrt_execution_tasks();
    if (XR_LIKELY(s && s->task_domain == domain && !s->disposing)) {
        handles_gone(s, t);
        return;
    }
    s = task_domain_enter(domain);
    if (!s) {
        task_domain_settle(domain, -1);
        return;
    }
    XrtTask *next = atomic_load_explicit(&s->foreign_releases, memory_order_relaxed);
    do t->release_next = next;
    while (!atomic_compare_exchange_weak_explicit(&s->foreign_releases, &next, t,
        memory_order_seq_cst, memory_order_relaxed));
    /* While the core is solo the entry never sleeps on work of others, and it
     * looks at the list before it sleeps for a timer. */
    if (atomic_load_explicit(&s->core->threaded, memory_order_seq_cst)) {
        xrt_sched_lock(s);
        xrt_sched_wake_root(s);
        xrt_sched_unlock(s);
    }
    task_domain_leave(domain);
}

/* Retires the tasks that other threads released, oldest first. */
static void drain_foreign_releases(XrtScheduler *s) {
    XrtTask *newest = atomic_exchange_explicit(&s->foreign_releases, NULL, memory_order_acquire), *oldest = NULL;
    while (newest) {
        XrtTask *next = newest->release_next;
        newest->release_next = oldest;
        oldest = newest;
        newest = next;
    }
    while (oldest) {
        XrtTask *next = oldest->release_next;
        oldest->release_next = NULL;
        handles_gone(s, oldest);
        oldest = next;
    }
}

/* Before the first record: no task runs yet, so only the entry gets here. */
static XrtManagedStatus task_domain_create(XrtScheduler *s) {
    if (!xrt_billing_owner_retain(s->billing)) return XRT_MANAGED_REFCOUNT;
    void *block = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(s->billing, sizeof(XrtTaskDomain), &block);
    if (status != XRT_MANAGED_OK) {
        xrt_billing_owner_drop(s->billing);
        return status;
    }
    XrtTaskDomain *domain = block;
    *domain = (XrtTaskDomain){.billing = s->billing, .scheduler = s};
    atomic_init(&domain->references, -1);
    atomic_init(&domain->uses, 0u);
    atomic_init(&domain->held, TASK_DOMAIN_HELD_BIAS);
    const XrtRuntimeTypeSpec spec = {
        .fixed_size = sizeof(XrtTask), .alignment = _Alignof(XrtTask), .capacity_offset = SIZE_MAX,
        .code = {domain, task_domain_retain, task_domain_drop}, .drop_payload = task_handles_dropped
    };
    XrtRuntimeTypePlan *plan = NULL;
    status = xrt_runtime_type_plan_new_resident(s->billing, &spec, &task_record_key, &plan);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(s->billing, plan, &domain->ops);
    if (plan) xrt_runtime_type_plan_drop(plan);
    if (status == XRT_MANAGED_OK) s->task_domain = domain;
    else task_domain_drop(domain);
    return status;
}
/* After the last thread of the scheduler has left: no other thread reaches
 * the scheduler through a handle from here on. */
static void task_domain_close(XrtScheduler *s) {
    XrtTaskDomain *domain = s->task_domain;
    if (!domain) return;
    uint32_t uses = atomic_fetch_or_explicit(&domain->uses, TASK_DOMAIN_CLOSED, memory_order_acq_rel);
    XR_CHECK(!(uses & TASK_DOMAIN_CLOSED), "a scheduler closes its task domain once");
    while (atomic_load_explicit(&domain->uses, memory_order_acquire) != TASK_DOMAIN_CLOSED) xr_thread_yield();
}
static void task_domain_count(XrtScheduler *s, XrtTask *t, void *context) {
    (void)s;
    if (!t->handles_gone) ++*(int64_t *)context;
}

XRAY_API bool xrt_native_task_matches(const XrtManagedHeader *owner) {
    return xrt_managed_synchronized_matches(owner, &task_record_key);
}
