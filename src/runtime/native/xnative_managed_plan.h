/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_managed_plan.h - Private layout for inline producer checks
 */
#ifndef XNATIVE_MANAGED_PLAN_H
#define XNATIVE_MANAGED_PLAN_H
#include "xnative_managed.h"

struct XrtRuntimeTypePlan {
    _Atomic(int32_t) references;
    XrtBillingOwner *billing;
    XrtRuntimeTypeSpec spec;
    XrtManagedPayloadOwners payload_owners;
    /* Synchronized payloads publish their own edges and cannot have a
     * share callback. Their producer key is immutable for the plan's life. */
    union {
        XrtManagedSharePayload share_payload;
        const void *producer;
    } publication;
    XrtManagedChildActive child_active;
    size_t owned_tail_length_offset;
    /* Where an object names another one without owning it, or zero. */
    uint32_t weak_offset;
    bool synchronized;
    /* Objects of a value plan change only through a unique owner, so one that
     * several holders share is never written and may become immortal. */
    bool value;
    /* The producer keeps the storage of its objects. The last release hands
     * the object to drop_payload and does not touch it or its Ops again. */
    bool resident;
};

/* Only the producer holds the private address of its static key. It must
 * use that key for one synchronized layout only. The plan never owns it. */
XR_FUNC XrtManagedStatus xrt_runtime_type_plan_new_identified(XrtBillingOwner *,
    const XrtRuntimeTypeSpec *, const void *producer, XrtRuntimeTypePlan **);
/* An identified type whose objects live in storage of the producer. The
 * producer writes each header itself, with a shared count, and keeps the Ops
 * until its last object is gone; its drop_payload says when that is. */
XR_FUNC XrtManagedStatus xrt_runtime_type_plan_new_resident(XrtBillingOwner *,
    const XrtRuntimeTypeSpec *, const void *producer, XrtRuntimeTypePlan **);
static inline bool xrt_managed_synchronized_matches(const XrtManagedHeader *owner, const void *producer) {
    if (!owner || !owner->ops || !producer) return false;
    const XrtRuntimeTypePlan *plan = owner->ops->plan;
    return plan->synchronized && plan->publication.producer == producer;
}
#endif // XNATIVE_MANAGED_PLAN_H
