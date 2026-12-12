/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_task_binding.inc.c - Immutable bindings owned by this scheduler's tasks
 *
 * Only the owning task moves its head. Node counts are atomic, since
 * children spawned on any runner and Context snapshots share the older
 * nodes. A node frees itself into the billing it was charged to, so a
 * snapshot may outlive the task that captured it.
 */
struct XrtTaskBinding {
    XrtTaskBinding *previous;
    /* A spread of an empty snapshot pushes one node with neither. */
    XrtManagedHeader *key, *box;
    _Atomic(size_t) owners;
    XrtTaskHandle task;
    XrtBillingOwner *billing;
    /* The nodes one pop removes: one for a provided key, every node of a
     * spread on the topmost of them. */
    uint32_t span;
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
static void binding_release(XrtTaskBinding *binding) {
    while (binding && atomic_fetch_sub_explicit(&binding->owners,1u,memory_order_acq_rel) == 1u) {
        XrtTaskBinding *previous=binding->previous;
        if (binding->box) xrt_managed_drop(binding->box);
        if (binding->key) xrt_managed_drop(binding->key);
        xrt_managed_metadata_free(binding->billing,binding,sizeof(*binding));
        binding=previous;
    }
}
static void binding_clear(XrtScheduler *scheduler,XrtTaskBinding **head) {
    (void)scheduler;
    XrtTaskBinding *binding=*head;
    *head=NULL;
    binding_release(binding);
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
XR_FUNC void xrt_task_context_retain(int64_t chain) {
    XrtTaskBinding *binding=NULL;
    memcpy(&binding,&(uintptr_t){(uintptr_t)chain},sizeof(binding));
    (void)binding_retain(binding);
}
XR_FUNC void xrt_task_context_release(int64_t chain) {
    XrtTaskBinding *binding=NULL;
    memcpy(&binding,&(uintptr_t){(uintptr_t)chain},sizeof(binding));
    binding_release(binding);
}
XR_FUNC XrtManagedStatus xrt_task_context_owners(int64_t chain,XrtManagedOwnerVisitor visit,void *context) {
    XrtTaskBinding *binding=NULL;
    memcpy(&binding,&(uintptr_t){(uintptr_t)chain},sizeof(binding));
    XrtManagedStatus status=XRT_MANAGED_OK;
    for (;binding && status==XRT_MANAGED_OK;binding=binding->previous) {
        if (binding->key) status=visit(context,&binding->key);
        if (binding->box && status==XRT_MANAGED_OK) status=visit(context,&binding->box);
    }
    return status;
}
/* The current task's chain, borrowed: a Context retains it when made. */
XR_FUNC int64_t xrt_sched_context_capture(XrtScheduler *scheduler) {
    XrtTaskBinding *binding=scheduler?*binding_head(scheduler,xrt_task_current(scheduler)):NULL;
    return (int64_t)(uintptr_t)binding;
}
XR_FUNC XrtManagedHeader *xrt_sched_binding_lookup(XrtScheduler *scheduler,XrtManagedHeader *key) {
    for (XrtTaskBinding *p=scheduler?*binding_head(scheduler,xrt_task_current(scheduler)):NULL;p;p=p->previous)
        if (p->key==key) return p->box;
    return key;
}
XR_FUNC XrtManagedStatus xrt_sched_binding_push(XrtScheduler *scheduler,XrtManagedHeader *key,XrtManagedHeader *box) {
    XRT_PROVEN(key && box && key->ops==box->ops, "a binding boxes a value of its key's type");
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
    *binding=(XrtTaskBinding){*head,key,box,1,binding_owner(task),scheduler->billing,1};
    *head=binding;
    return XRT_MANAGED_OK;
}
/* Pushes the innermost node of each key a snapshot binds, as one group that
 * one pop removes. Keys are told apart by identity, as lookup does. */
XR_FUNC XrtManagedStatus xrt_sched_binding_spread(XrtScheduler *scheduler,int64_t chain) {
    XrtTaskBinding *snapshot=NULL;
    memcpy(&snapshot,&(uintptr_t){(uintptr_t)chain},sizeof(snapshot));
    XrtManagedStatus status=prepare(scheduler);
    if (status!=XRT_MANAGED_OK) return status;
    size_t length=0;
    for (XrtTaskBinding *p=snapshot;p;p=p->previous)
        if (p->key && ++length > UINT32_MAX) return XRT_MANAGED_OVERFLOW;
    /* Picked nodes, then an open-addressed set of their keys twice as wide. */
    size_t width=1;
    while (width < 2u*length) width*=2u;
    size_t slots=length+width,bytes=0;
    void *storage=NULL;
    if (length && (slots < length || slots > SIZE_MAX/sizeof(void *))) return XRT_MANAGED_OVERFLOW;
    if (length) bytes=slots*sizeof(void *);
    if (bytes) {
        status=xrt_managed_metadata_allocate(scheduler->billing,bytes,&storage);
        if (status!=XRT_MANAGED_OK) return status;
        memset(storage,0,bytes);
    }
    XrtTaskBinding **picked=storage;
    XrtManagedHeader **seen=storage ? (XrtManagedHeader **)(picked+length) : NULL;
    size_t count=0;
    for (XrtTaskBinding *p=snapshot;p;p=p->previous) {
        if (!p->key) continue;
        size_t at=((uintptr_t)p->key>>4)&(width-1u);
        while (seen[at] && seen[at]!=p->key) at=(at+1u)&(width-1u);
        if (seen[at]) continue;
        seen[at]=p->key;
        picked[count++]=p;
    }
    /* Every node is made before any is linked, so a failure changes nothing. */
    size_t made=count ? count : 1u;
    XrtTaskBinding *top=NULL;
    for (size_t i=0;i<made && status==XRT_MANAGED_OK;++i) {
        void *node=NULL;
        status=xrt_managed_metadata_allocate(scheduler->billing,sizeof(XrtTaskBinding),&node);
        if (status!=XRT_MANAGED_OK) break;
        XrtTaskBinding *binding=node;
        *binding=(XrtTaskBinding){top,NULL,NULL,1,0,scheduler->billing,0};
        top=binding;
    }
    if (status!=XRT_MANAGED_OK) {
        while (top) {
            XrtTaskBinding *previous=top->previous;
            xrt_managed_metadata_free(scheduler->billing,top,sizeof(*top));
            top=previous;
        }
        if (bytes) xrt_managed_metadata_free(scheduler->billing,storage,bytes);
        return status;
    }
    XrtTask *task=xrt_task_current(scheduler);
    XrtTaskBinding **head=binding_head(scheduler,task),*bottom=top;
    size_t index=0;
    for (XrtTaskBinding *p=top;p;p=p->previous,++index) {
        if (count) {
            /* Nodes of the snapshot hold their key and value: retaining them cannot fail. */
            bool kept=xrt_managed_retain(picked[index]->key);
            kept=xrt_managed_retain(picked[index]->box) && kept;
            XR_CHECK(kept,"a snapshot node keeps its key and value alive");
            p->key=picked[index]->key;
            p->box=picked[index]->box;
        }
        p->task=binding_owner(task);
        bottom=p;
    }
    bottom->previous=*head;
    top->span=(uint32_t)made;
    *head=top;
    if (bytes) xrt_managed_metadata_free(scheduler->billing,storage,bytes);
    return XRT_MANAGED_OK;
}
XR_FUNC XrtManagedStatus xrt_sched_binding_pop(XrtScheduler *scheduler) {
    XRT_PROVEN(scheduler, "bindings pop inside an execution");
    XrtTask *task=xrt_task_current(scheduler);
    XrtTaskBinding **head=binding_head(scheduler,task),*binding=*head,*last=binding;
    XRT_PROVEN(binding && binding->task==binding_owner(task) && binding->span, "a binding pops where it was pushed");
    for (uint32_t i=1;i<binding->span;++i) {
        last=last->previous;
        XRT_PROVEN(last && last->task==binding->task && !last->span, "a binding span covers only its own pushes");
    }
    *head=binding_retain(last->previous);
    binding_release(binding);
    return XRT_MANAGED_OK;
}
