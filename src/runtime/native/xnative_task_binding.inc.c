/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_task_binding.inc.c - Immutable bindings owned by this scheduler's tasks
 *
 * Only the owning task moves its head. Node counts are atomic, since
 * children spawned on any runner share the older nodes.
 */
struct XrtTaskBinding {
    XrtTaskBinding *previous;
    XrtManagedHeader *key, *box;
    _Atomic(size_t) owners;
    XrtTaskHandle task;
};
static XrtTaskBinding **binding_head(XrtScheduler *scheduler, XrtTask *task) {
    return task ? &task->bindings : &scheduler->root_bindings;
}
/* The task that may pop a node it pushed. The root continuation pops what
 * the root pushed before its first wait, so both push as the root. */
static XrtTask *binding_owner(XrtTask *task) {
    return task && !task->root_continuation ? task : NULL;
}
static XrtTaskBinding *binding_retain(XrtTaskBinding *binding) {
    /* Every owner occupies a distinct pointer slot in the scheduler or in a live node. */
    if (binding) atomic_fetch_add_explicit(&binding->owners,1u,memory_order_relaxed);
    return binding;
}
static void binding_release(XrtScheduler *scheduler,XrtTaskBinding *binding) {
    while (binding && atomic_fetch_sub_explicit(&binding->owners,1u,memory_order_acq_rel) == 1u) {
        XrtTaskBinding *previous=binding->previous;
        xrt_managed_drop(binding->box);
        xrt_managed_drop(binding->key);
        xrt_managed_metadata_free(scheduler->billing,binding,sizeof(*binding));
        binding=previous;
    }
}
static void binding_clear(XrtScheduler *scheduler,XrtTaskBinding **head) {
    XrtTaskBinding *binding=*head;
    *head=NULL;
    binding_release(scheduler,binding);
}
/* Shares every key and value of a chain before a child on another OS thread
 * may read or drop them. With several workers each push already did. */
static XrtManagedStatus binding_publish(XrtScheduler *scheduler,XrtTaskBinding *binding) {
    if (!binding || scheduler->requested_workers > 1) return XRT_MANAGED_OK;
    XrtManagedPublication publication={.billing=scheduler->billing};
    for (;binding;binding=binding->previous) {
        (void)xrt_managed_publication_add(&publication,binding->key);
        (void)xrt_managed_publication_add(&publication,binding->box);
    }
    return xrt_managed_publication_commit(&publication);
}
XR_FUNC XrtManagedHeader *xrt_sched_binding_lookup(XrtScheduler *scheduler,XrtManagedHeader *key) {
    for (XrtTaskBinding *p=scheduler?*binding_head(scheduler,xrt_task_current(scheduler)):NULL;p;p=p->previous)
        if (p->key==key) return p->box;
    return key;
}
XR_FUNC XrtManagedStatus xrt_sched_binding_push(XrtScheduler *scheduler,XrtManagedHeader *key,XrtManagedHeader *box) {
    if (!key || !box || key->ops!=box->ops) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status=prepare(scheduler);
    if (status!=XRT_MANAGED_OK) return status;
    void *storage=NULL;
    status=xrt_managed_metadata_allocate(scheduler->billing,sizeof(XrtTaskBinding),&storage);
    if (status!=XRT_MANAGED_OK) return status;
    if (!xrt_managed_retain(key)) status=XRT_MANAGED_REFCOUNT;
    else if (!xrt_managed_retain(box)) {
        xrt_managed_drop(key);
        status=XRT_MANAGED_REFCOUNT;
    }
    if (status!=XRT_MANAGED_OK) {
        xrt_managed_metadata_free(scheduler->billing,storage,sizeof(XrtTaskBinding));
        return status;
    }
    if (scheduler->requested_workers > 1) {
        XrtManagedPublication publication = {.billing=scheduler->billing};
        (void)xrt_managed_publication_add(&publication,key);
        (void)xrt_managed_publication_add(&publication,box);
        status = xrt_managed_publication_commit(&publication);
        if (status != XRT_MANAGED_OK) {
            xrt_managed_drop(box);
            xrt_managed_drop(key);
            xrt_managed_metadata_free(scheduler->billing,storage,sizeof(XrtTaskBinding));
            return status;
        }
    }
    XrtTask *task=xrt_task_current(scheduler);
    XrtTaskBinding **head=binding_head(scheduler,task);
    XrtTaskBinding *binding=storage;
    *binding=(XrtTaskBinding){*head,key,box,1,binding_owner(task)};
    *head=binding;
    return XRT_MANAGED_OK;
}
XR_FUNC XrtManagedStatus xrt_sched_binding_pop(XrtScheduler *scheduler) {
    if (!scheduler) return XRT_MANAGED_ARGUMENT;
    XrtTask *task=xrt_task_current(scheduler);
    XrtTaskBinding **head=binding_head(scheduler,task),*binding=*head;
    if (!binding || binding->task!=binding_owner(task)) return XRT_MANAGED_ARGUMENT;
    *head=binding_retain(binding->previous);
    binding_release(scheduler,binding);
    return XRT_MANAGED_OK;
}
