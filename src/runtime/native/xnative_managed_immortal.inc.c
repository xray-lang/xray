/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * Execution-lifetime objects: marking, bulk release and thawing escapes.
 *
 * KEY CONCEPT:
 *   Only value objects become immortal; anything whose identity matters keeps
 *   ordinary shared counts. Bulk release drops every counted edge before it
 *   frees any storage, so no immortal object is read after it is freed.
 */
static bool immortal_object(const XrtManagedHeader *owner) {
    return xr_signed_rc_immortal(&owner->references);
}
/* Value objects join the marked half; any other object starts a shared walk,
 * which never marks what it reaches. Shared and immortal objects stay as they
 * are: their reachable graphs were settled when they changed band. */
static XrtManagedStatus immortal_classify(XrtManagedImmortal *marking, XrtManagedHeader *owner) {
    if (!owner) return XRT_MANAGED_OK;
    int32_t count = xr_signed_rc_read(&owner->references);
    if (!count) return XRT_MANAGED_REFCOUNT;
    if (count < 0) return XRT_MANAGED_OK;
    if (!owner->ops) return XRT_MANAGED_ARGUMENT;
    if (!owner->ops->plan->value) return xrt_managed_publication_add(&marking->shared, owner);
    return publication_insert(&marking->marked, owner);
}
XR_FUNCDEF XrtManagedStatus xrt_managed_immortal_add(XrtManagedImmortal *marking, XrtManagedHeader *owner) {
    if (!marking || !marking->marked.billing || marking->shared.billing != marking->marked.billing)
        return XRT_MANAGED_ARGUMENT;
    if (marking->marked.status != XRT_MANAGED_OK) return marking->marked.status;
    if (marking->shared.status != XRT_MANAGED_OK) return marking->shared.status;
    size_t index = marking->marked.count;
    XrtManagedStatus status = immortal_classify(marking, owner);
    while (status == XRT_MANAGED_OK && index < marking->marked.count) {
        XrtManagedHeader *value = publication_nodes(&marking->marked)[index++];
        size_t bytes, children;
        if (!allocation_extent(value->ops->plan, value, &bytes) ||
            !allocation_owned_children(value, bytes, &children)) {
            status = XRT_MANAGED_ARGUMENT;
            break;
        }
        for (size_t child = 0; status == XRT_MANAGED_OK && child < children; ++child)
            status = immortal_classify(marking, child_read(value, child));
    }
    if (marking->marked.status == XRT_MANAGED_OK) marking->marked.status = status;
    return status;
}
XR_FUNCDEF void xrt_managed_immortal_discard(XrtManagedImmortal *marking) {
    if (!marking) return;
    xrt_managed_publication_discard(&marking->marked);
    xrt_managed_publication_discard(&marking->shared);
}
XR_FUNCDEF XrtManagedStatus xrt_managed_immortal_commit(XrtManagedImmortal *marking, XrtManagedHeader **room) {
    if (!marking) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = marking->marked.status;
    if (status == XRT_MANAGED_OK) status = marking->shared.status;
    if (status == XRT_MANAGED_OK && marking->marked.count && !room) status = XRT_MANAGED_ARGUMENT;
    /* The shared half may reach a marked object through an identity object;
     * it is promoted first and then marked, which no holder can observe. */
    if (status == XRT_MANAGED_OK && marking->shared.billing) status = xrt_managed_publication_apply(&marking->shared);
    if (status == XRT_MANAGED_OK) {
        XrtManagedHeader **nodes = publication_nodes(&marking->marked);
        for (size_t index = 0; index < marking->marked.count; ++index) {
            xr_signed_rc_make_immortal(&nodes[index]->references);
            room[index] = nodes[index];
        }
    }
    xrt_managed_immortal_discard(marking);
    return status;
}

XR_FUNCDEF void xrt_managed_immortal_release(XrtManagedHeader *const *nodes, size_t count) {
    for (size_t index = 0; index < count; ++index) {
        XrtManagedHeader *value = nodes[index];
        size_t bytes, children;
        XR_CHECK(immortal_object(value) && allocation_extent(value->ops->plan, value, &bytes) &&
            allocation_owned_children(value, bytes, &children), "bulk release receives marked value objects");
        /* A dropped edge may retire objects that refer back to marked ones;
         * every marked object is still allocated while that happens. */
        for (size_t child = 0; child < children; ++child) {
            XrtManagedHeader *owner = child_read(value, child);
            if (owner && !immortal_object(owner)) xrt_managed_drop(child_take(value, child));
        }
    }
    for (size_t index = 0; index < count; ++index) {
        XrtManagedHeader *value = nodes[index];
        XrtManagedOps *ops = (XrtManagedOps *)value->ops;
        XrtBillingOwner *owner = ops->billing;
        size_t bytes;
        XR_CHECK(allocation_extent(ops->plan, value, &bytes), "a marked extent stays representable");
        live_value_retire(value, bytes);
        billing_free_aligned(owner, value, bytes, ops->plan->spec.alignment);
        object_refs_drop(ops);
    }
}

/* An ordinary copy of an immortal value object. Children are shared with
 * the original, which keeps them immortal or counts them as usual. */
static XrtManagedStatus thaw_copy(XrtManagedHeader *value, XrtManagedHeader **output) {
    XrtManagedOps *ops = (XrtManagedOps *)value->ops;
    size_t bytes, children;
    if (!allocation_extent(ops->plan, value, &bytes) || !allocation_owned_children(value, bytes, &children))
        return XRT_MANAGED_ARGUMENT;
    XrtManagedPending pending = {0};
    XrtManagedStatus status = managed_prepare(ops, bytes, true, &pending);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader *copy = pending.value;
    memcpy((unsigned char *)copy + sizeof(XrtManagedHeader), (const unsigned char *)value + sizeof(XrtManagedHeader),
        bytes - sizeof(XrtManagedHeader));
    for (size_t child = 0; child < children; ++child) {
        XrtManagedHeader *owner = child_read(copy, child);
        if (owner && !xrt_managed_retain(owner)) {
            /* Abort releases the children retained so far and nothing else. */
            for (size_t rest = child; rest < children; ++rest) child_store(copy, rest, NULL);
            xrt_managed_abort(&pending);
            return XRT_MANAGED_REFCOUNT;
        }
    }
    return xrt_managed_commit(&pending, output);
}
/* Each immortal original gets one copy, so values that shared it still
 * share its replacement. Entries are original, copy pairs. */
typedef struct ThawCopies {
    XrtBillingOwner *billing;
    XrtManagedHeader **entries;
    size_t count, capacity;
} ThawCopies;
static XrtManagedHeader **thaw_copies_entry(XrtManagedHeader **entries, size_t capacity,
    const XrtManagedHeader *original) {
    size_t index = (size_t)xr_hash_core_mix_u64((uint64_t)(uintptr_t)original) & (capacity - 1);
    while (entries[2 * index] && entries[2 * index] != original) index = (index + 1) & (capacity - 1);
    return &entries[2 * index];
}
static XrtManagedStatus thaw_copies_reserve(ThawCopies *copies) {
    if (2 * (copies->count + 1) <= copies->capacity) return XRT_MANAGED_OK;
    size_t capacity = copies->capacity ? copies->capacity : 8;
    if (capacity > SIZE_MAX / (4 * sizeof(XrtManagedHeader *))) return XRT_MANAGED_OVERFLOW;
    capacity *= 2;
    void *block = NULL;
    XrtManagedStatus status =
        xrt_managed_metadata_allocate(copies->billing, 2 * capacity * sizeof(XrtManagedHeader *), &block);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader **entries = block;
    for (size_t index = 0; index < 2 * capacity; ++index) entries[index] = NULL;
    for (size_t index = 0; index < copies->capacity; ++index) {
        if (!copies->entries[2 * index]) continue;
        XrtManagedHeader **entry = thaw_copies_entry(entries, capacity, copies->entries[2 * index]);
        entry[0] = copies->entries[2 * index];
        entry[1] = copies->entries[2 * index + 1];
    }
    if (copies->entries)
        xrt_managed_metadata_free(copies->billing, copies->entries, 2 * copies->capacity * sizeof(*entries));
    copies->entries = entries;
    copies->capacity = capacity;
    return XRT_MANAGED_OK;
}
static void thaw_copies_discard(ThawCopies *copies) {
    if (copies->entries)
        xrt_managed_metadata_free(copies->billing, copies->entries,
            2 * copies->capacity * sizeof(*copies->entries));
    *copies = (ThawCopies){0};
}
static XrtManagedStatus thaw_slot(XrtManagedPublication *seen, ThawCopies *copies, XrtManagedHeader **slot) {
    XrtManagedHeader *owner;
    memcpy(&owner, slot, sizeof(owner));
    if (!owner) return XRT_MANAGED_OK;
    if (!immortal_object(owner)) return publication_insert(seen, owner);
    XrtManagedHeader **entry = copies->capacity ? thaw_copies_entry(copies->entries, copies->capacity, owner) : NULL;
    if (entry && entry[0]) {
        if (!xrt_managed_retain(entry[1])) return XRT_MANAGED_REFCOUNT;
        memcpy(slot, &entry[1], sizeof(entry[1]));
        return XRT_MANAGED_OK;
    }
    XrtManagedStatus status = thaw_copies_reserve(copies);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader *copy = NULL;
    status = thaw_copy(owner, &copy);
    if (status != XRT_MANAGED_OK) return status;
    /* The immortal original needs no release. */
    memcpy(slot, &copy, sizeof(copy));
    entry = thaw_copies_entry(copies->entries, copies->capacity, owner);
    entry[0] = owner;
    entry[1] = copy;
    ++copies->count;
    return publication_insert(seen, copy);
}
typedef struct ThawPayloadOwners {
    XrtManagedPublication *seen;
    ThawCopies *copies;
} ThawPayloadOwners;
static XrtManagedStatus thaw_payload_slot(void *context, XrtManagedHeader **slot) {
    ThawPayloadOwners *thaw = context;
    return thaw_slot(thaw->seen, thaw->copies, slot);
}
/* Shared objects are rewritten in place: every other thread of the execution
 * has finished, and each replaced child is an equal copy. */
static XrtManagedStatus thaw_expand(XrtManagedPublication *seen, ThawCopies *copies, XrtManagedHeader *value) {
    const XrtRuntimeTypePlan *plan = value->ops->plan;
    const XrtRuntimeTypeSpec *spec = &plan->spec;
    size_t bytes, children;
    if (!allocation_extent(value->ops->plan, value, &bytes) || !allocation_owned_children(value, bytes, &children))
        return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = XRT_MANAGED_OK;
    for (size_t child = 0; status == XRT_MANAGED_OK && child < children; ++child) {
        void *field = live_child_field(value, child);
        if (field) status = thaw_slot(seen, copies, field);
    }
    if (status == XRT_MANAGED_OK && plan->payload_owners) {
        ThawPayloadOwners thaw = {seen, copies};
        status = plan->payload_owners(value, spec->code.context, thaw_payload_slot, &thaw);
    }
    /* Values a destructor owns are known only to the type itself. */
    if (status == XRT_MANAGED_OK && spec->thaw_payload) status = spec->thaw_payload(value, spec->code.context);
    return status;
}
static XrtManagedStatus managed_thaw(XrtManagedHeader **slot, bool shared) {
    if (!slot) return XRT_MANAGED_ARGUMENT;
    if (!*slot) return XRT_MANAGED_OK;
    if (!(*slot)->ops) return XRT_MANAGED_ARGUMENT;
    XrtBillingOwner *billing = ((XrtManagedOps *)(*slot)->ops)->billing;
    XrtManagedPublication seen = {.billing=billing};
    ThawCopies copies = {.billing=billing};
    XrtManagedStatus status = thaw_slot(&seen, &copies, slot);
    for (size_t index = 0; status == XRT_MANAGED_OK && index < seen.count; ++index)
        status = thaw_expand(&seen, &copies, publication_nodes(&seen)[index]);
    if (status == XRT_MANAGED_OK && shared) status = xrt_managed_publication_apply(&seen);
    thaw_copies_discard(&copies);
    xrt_managed_publication_discard(&seen);
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_managed_thaw(XrtManagedHeader **slot) {
    return managed_thaw(slot, false);
}
XR_FUNCDEF XrtManagedStatus xrt_managed_thaw_shared(XrtManagedHeader **slot) {
    return managed_thaw(slot, true);
}
