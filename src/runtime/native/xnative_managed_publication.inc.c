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
    return publication_insert(publication, owner);
}

static XrtManagedStatus publication_enqueue_slot(void *context, XrtManagedHeader **slot) {
    XrtManagedHeader *owner = NULL;
    memcpy(&owner, slot, sizeof(owner));
    return publication_enqueue(context, owner);
}

/* The object that OWNER names without owning it. Its last owner may drop it at
 * any time, unless it is still local to this task. */
static XrtManagedHeader *weak_target(const XrtManagedHeader *owner) {
    const size_t offset = owner->ops->plan->weak_offset;
    XrtManagedHeader *target = NULL;
    if (offset) memcpy(&target, (const unsigned char *)owner + offset, sizeof(target));
    return target;
}
static XrtManagedStatus publication_expand(XrtManagedPublication *publication, XrtManagedHeader *owner) {
    const XrtRuntimeTypePlan *plan = owner->ops->plan;
    if (plan->synchronized) return XRT_MANAGED_OK;
    /* An unclassified destructor may own additional, undisclosed edges; the
     * compiler sends no value whose type has one. */
    XRT_PROVEN(!plan->spec.drop_payload || plan->payload_owners, "a published type discloses every owned edge");
    size_t children = owned_children(owner, NULL);
    for (size_t index = 0; index < children; ++index) {
        XrtManagedStatus status = publication_enqueue(publication, child_read(owner, index));
        if (status != XRT_MANAGED_OK) return status;
    }
    XrtManagedHeader *named = weak_target(owner);
    if (named && xr_signed_rc_read(&named->references) > 0) return publication_insert(publication, named);
    return plan->payload_owners ? plan->payload_owners(owner, plan->spec.code.context,
        publication_enqueue_slot, publication) : XRT_MANAGED_OK;
}

XR_FUNCDEF XrtManagedStatus xrt_managed_publication_add(XrtManagedPublication *publication, XrtManagedHeader *owner) {
    XRT_PROVEN(publication && publication->billing, "a publication names its billing owner");
    if (publication->status != XRT_MANAGED_OK) return publication->status;
    size_t index = publication->count;
    XrtManagedStatus status = publication_enqueue(publication, owner);
    while (status == XRT_MANAGED_OK && index < publication->count)
        status = publication_expand(publication, publication_nodes(publication)[index++]);
    publication->status = status;
    return status;
}

static XrtManagedStatus reach_enqueue(void *context, XrtManagedHeader **slot) {
    XrtManagedHeader *owner = NULL;
    memcpy(&owner, slot, sizeof(owner));
    return owner ? publication_insert(context, owner) : XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_managed_reach_slot(void *publication, XrtManagedHeader **slot) {
    XrtManagedPublication *walk = publication;
    size_t index = walk->count;
    XrtManagedStatus status = reach_enqueue(walk, slot);
    while (status == XRT_MANAGED_OK && index < walk->count) {
        XrtManagedHeader *owner = publication_nodes(walk)[index++];
        const XrtRuntimeTypePlan *plan = owner->ops->plan;
        if (plan->synchronized) continue;
        const size_t children = owned_children(owner, NULL);
        for (size_t child = 0; status == XRT_MANAGED_OK && child < children; ++child) {
            XrtManagedHeader *held = child_read(owner, child);
            status = reach_enqueue(walk, &held);
        }
        if (status == XRT_MANAGED_OK && plan->payload_owners)
            status = plan->payload_owners(owner, plan->spec.code.context, reach_enqueue, walk);
    }
    return status;
}
XR_FUNCDEF XrtManagedHeader **xrt_managed_reach_nodes(XrtManagedPublication *publication) {
    return publication_nodes(publication);
}

XR_FUNCDEF void xrt_managed_publication_discard(XrtManagedPublication *publication) {
    if (!publication) return;
    if (publication->storage)
        xrt_managed_metadata_free(publication->billing, publication->storage,
            3 * publication->capacity * sizeof(*publication->storage));
    *publication = (XrtManagedPublication){0};
}

XR_FUNCDEF XrtManagedStatus xrt_managed_publication_apply(XrtManagedPublication *publication) {
    XRT_PROVEN(publication && publication->billing, "a publication names its billing owner");
    XrtManagedStatus status = publication->status;
    if (status == XRT_MANAGED_OK) {
        XrtManagedHeader **nodes = publication_nodes(publication);
        for (size_t index = publication->count; index; --index) {
            XrtManagedHeader *owner = nodes[index - 1];
            const XrtRuntimeTypePlan *plan = owner->ops->plan;
            if (!plan->synchronized && plan->publication.share_payload)
                plan->publication.share_payload(plan->spec.code.context);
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

/* Whether publishing an object with PLAN reaches only the object itself. */
static bool publication_flat(const XrtRuntimeTypePlan *plan) {
    return plan->synchronized || (!plan->spec.drop_payload && !plan->spec.child_count && !plan->spec.tail_child_count);
}
XR_FUNCDEF XrtManagedStatus xrt_managed_publish(XrtBillingOwner *billing, XrtManagedHeader *owner) {
    if (!owner) return XRT_MANAGED_OK;
    int32_t count = xr_signed_rc_read(&owner->references);
    if (count <= 0) return count < 0 ? XRT_MANAGED_OK : XRT_MANAGED_REFCOUNT;
    const XrtRuntimeTypePlan *plan = owner->ops->plan;
    if (publication_flat(plan)) {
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

/* How many guarded fields the code on this thread has taken the value out of.
 * It returns all of them before it suspends. */
static XR_THREAD_LOCAL uint32_t guard_depth;
XR_FUNCDEF bool xrt_managed_guard_idle(void) {
    return !guard_depth;
}
XR_FUNCDEF bool xrt_managed_guarded(const XrtManagedHeader *owner) {
    return guard_depth && xr_signed_rc_read(&owner->references) == -1 && !publication_flat(owner->ops->plan);
}
XR_FUNCDEF bool xrt_managed_sole_shared(XrtManagedHeader *owner) {
    if (!xrt_managed_guarded(owner)) return xr_signed_rc_unique(&owner->references);
    /* Pairs with the release of the last other holder. */
    return atomic_load_explicit(&owner->references, memory_order_acquire) == -1;
}
XR_FUNCDEF void xrt_managed_guard_enter(void) {
    ++guard_depth;
}
/* Whether another task may use everything that OBJECT reaches. */
XR_UNUSED static bool publication_complete(XrtManagedHeader *object) {
    XrtManagedPublication walk = {.billing=object->ops->billing};
    bool complete = xrt_managed_reach_slot(&walk, &object) == XRT_MANAGED_OK;
    for (size_t index = 0; complete && index < walk.count; ++index)
        complete = xr_signed_rc_read(&publication_nodes(&walk)[index]->references) < 0;
    complete = complete || walk.status != XRT_MANAGED_OK;
    xrt_managed_publication_discard(&walk);
    return complete;
}
XR_FUNCDEF XrtManagedStatus xrt_managed_guard_leave(XrtManagedHeader *object) {
    XRT_PROVEN(guard_depth, "a guarded field gets a value back on the thread that took one out");
    --guard_depth;
    /* An object that no other task has seen publishes its fields with itself. */
    if (xr_signed_rc_read(&object->references) > 0) return XRT_MANAGED_OK;
    XrtManagedPublication publication = {.billing=object->ops->billing};
    publication.status = publication_expand(&publication, object);
    for (size_t index = 0; publication.status == XRT_MANAGED_OK && index < publication.count; ++index)
        publication.status = publication_expand(&publication, publication_nodes(&publication)[index]);
    const XrtManagedStatus status = xrt_managed_publication_commit(&publication);
    XRT_PROVEN(status != XRT_MANAGED_OK || publication_complete(object), "whoever locks the object next may use all of it");
    return status;
}
