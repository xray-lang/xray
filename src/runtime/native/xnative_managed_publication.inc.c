/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * Prepare owned graphs before making them visible to another task.
 */
static XrtManagedHeader **publication_nodes(XrtManagedPublication *publication) {
    return publication->storage ? publication->storage : publication->local;
}

static XrtManagedHeader **publication_slot(XrtManagedHeader **table, size_t count, XrtManagedHeader *owner) {
    size_t index = (size_t)xr_hash_core_mix_u64((uint64_t)(uintptr_t)owner) & (count - 1);
    while (table[index] && table[index] != owner) index = (index + 1) & (count - 1);
    return &table[index];
}

static XrtManagedStatus publication_grow(XrtManagedPublication *publication, size_t previous) {
    if (previous > SIZE_MAX / (6 * sizeof(XrtManagedHeader *))) return XRT_MANAGED_OVERFLOW;
    size_t capacity = previous * 2;
    void *block = NULL;
    XrtManagedStatus status =
        xrt_managed_metadata_allocate(publication->billing, 3 * capacity * sizeof(XrtManagedHeader *), &block);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader **nodes = block, **table = nodes + capacity;
    memcpy(nodes, publication_nodes(publication), publication->count * sizeof(*nodes));
    for (size_t index = 0; index < 2 * capacity; ++index) table[index] = NULL;
    for (size_t index = 0; index < publication->count; ++index)
        *publication_slot(table, 2 * capacity, nodes[index]) = nodes[index];
    if (publication->storage)
        xrt_managed_metadata_free(publication->billing, publication->storage, 3 * previous * sizeof(*nodes));
    publication->storage = nodes;
    publication->capacity = capacity;
    return XRT_MANAGED_OK;
}

/* Adds an owner once; the node list doubles as the caller's work queue. */
static XrtManagedStatus publication_insert(XrtManagedPublication *publication, XrtManagedHeader *owner) {
    size_t capacity = publication->capacity;
    if (publication->storage) {
        if (*publication_slot(publication->storage + capacity, 2 * capacity, owner)) return XRT_MANAGED_OK;
    } else {
        capacity = sizeof(publication->local) / sizeof(*publication->local);
        for (size_t index = 0; index < publication->count; ++index)
            if (publication->local[index] == owner) return XRT_MANAGED_OK;
    }
    if (publication->count == capacity) {
        XrtManagedStatus status = publication_grow(publication, capacity);
        if (status != XRT_MANAGED_OK) return status;
        capacity = publication->capacity;
    }
    publication_nodes(publication)[publication->count++] = owner;
    if (publication->storage)
        *publication_slot(publication->storage + capacity, 2 * capacity, owner) = owner;
    return XRT_MANAGED_OK;
}
static XrtManagedStatus publication_enqueue(XrtManagedPublication *publication, XrtManagedHeader *owner) {
    if (!owner) return XRT_MANAGED_OK;
    int32_t count = xr_signed_rc_read(&owner->references);
    if (!count) return XRT_MANAGED_REFCOUNT;
    /* Shared owners already published their reachable graph, and immortal
     * owners never count. */
    if (count < 0) return XRT_MANAGED_OK;
    if (!owner->ops) return XRT_MANAGED_ARGUMENT;
    return publication_insert(publication, owner);
}

static XrtManagedStatus publication_enqueue_slot(void *context, XrtManagedHeader **slot) {
    XrtManagedHeader *owner = NULL;
    memcpy(&owner, slot, sizeof(owner));
    return publication_enqueue(context, owner);
}

static XrtManagedStatus publication_expand(XrtManagedPublication *publication, XrtManagedHeader *owner) {
    const XrtRuntimeTypePlan *plan = owner->ops->plan;
    if (plan->synchronized) return XRT_MANAGED_OK;
    /* An unclassified destructor may own additional, undisclosed edges. */
    if (plan->spec.drop_payload && !plan->payload_owners) return XRT_MANAGED_ARGUMENT;
    size_t bytes, children;
    if (!allocation_extent(plan, owner, &bytes) || !allocation_owned_children(owner, bytes, &children))
        return XRT_MANAGED_ARGUMENT;
    for (size_t index = 0; index < children; ++index) {
        XrtManagedStatus status = publication_enqueue(publication, child_read(owner, index));
        if (status != XRT_MANAGED_OK) return status;
    }
    return plan->payload_owners ? plan->payload_owners(owner, plan->spec.code.context,
        publication_enqueue_slot, publication) : XRT_MANAGED_OK;
}

XR_FUNCDEF XrtManagedStatus xrt_managed_publication_add(XrtManagedPublication *publication, XrtManagedHeader *owner) {
    if (!publication || !publication->billing) return XRT_MANAGED_ARGUMENT;
    if (publication->status != XRT_MANAGED_OK) return publication->status;
    size_t index = publication->count;
    XrtManagedStatus status = publication_enqueue(publication, owner);
    while (status == XRT_MANAGED_OK && index < publication->count)
        status = publication_expand(publication, publication_nodes(publication)[index++]);
    publication->status = status;
    return status;
}

XR_FUNCDEF void xrt_managed_publication_discard(XrtManagedPublication *publication) {
    if (!publication) return;
    if (publication->storage)
        xrt_managed_metadata_free(publication->billing, publication->storage,
            3 * publication->capacity * sizeof(*publication->storage));
    *publication = (XrtManagedPublication){0};
}

XR_FUNCDEF XrtManagedStatus xrt_managed_publication_apply(XrtManagedPublication *publication) {
    if (!publication || !publication->billing) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = publication->status;
    if (status == XRT_MANAGED_OK) {
        XrtManagedHeader **nodes = publication_nodes(publication);
        for (size_t index = publication->count; index; --index) {
            XrtManagedHeader *owner = nodes[index - 1];
            const XrtRuntimeTypePlan *plan = owner->ops->plan;
            if (plan->share_payload) plan->share_payload(plan->spec.code.context);
            XR_CHECK(xr_signed_rc_promote(&owner->references),
                "prepared publication keeps each collected object alive");
        }
    }
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_managed_publication_commit(XrtManagedPublication *publication) {
    XrtManagedStatus status = xrt_managed_publication_apply(publication);
    xrt_managed_publication_discard(publication);
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_managed_publish(XrtBillingOwner *billing, XrtManagedHeader *owner) {
    if (!owner) return XRT_MANAGED_OK;
    int32_t count = xr_signed_rc_read(&owner->references);
    if (count <= 0) return count < 0 ? XRT_MANAGED_OK : XRT_MANAGED_REFCOUNT;
    if (!owner->ops) return XRT_MANAGED_ARGUMENT;
    const XrtRuntimeTypePlan *plan = owner->ops->plan;
    if (plan->synchronized || (!plan->spec.drop_payload && !plan->spec.child_count && !plan->spec.tail_child_count)) {
        atomic_store_explicit(&owner->references, -count, memory_order_release);
        return XRT_MANAGED_OK;
    }
    XrtManagedPublication publication = {.billing=billing};
    XrtManagedStatus status = xrt_managed_publication_add(&publication, owner);
    if (status != XRT_MANAGED_OK) {
        xrt_managed_publication_discard(&publication);
        return status;
    }
    return xrt_managed_publication_commit(&publication);
}
