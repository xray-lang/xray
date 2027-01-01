/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_managed_root.h - Internal support for the public stable-owner ABI
 *
 * KEY CONCEPT:
 *   Slots own real references, never guest counts.
 */
#ifndef XNATIVE_MANAGED_ROOT_H
#define XNATIVE_MANAGED_ROOT_H
#include "xnative_managed.h"
#include "xray_native_managed_root.h"

/* Publish an independently owned reference before dropping the old committed
 * owner. No allocation occurs. Equal pointers still represent two real references. */
XR_FUNC XrtManagedStatus xrt_managed_slot_replace(XrtManagedFrame *, size_t,
    XrtManagedHeader **owned);
/* Move one real committed reference to an empty external owner. The value may
 * have other owners. No allocation or reference-count change occurs. */
XR_FUNC XrtManagedStatus xrt_managed_slot_take(XrtManagedFrame *, size_t,
    XrtManagedHeader **empty_owned);
XR_FUNC XrtManagedStatus xrt_managed_slot_borrow(XrtManagedFrame *, size_t,
    XrtManagedHeader **borrowed);
XR_FUNC XrtManagedStatus xrt_managed_slot_drop(XrtManagedFrame *, size_t);

/* Internal location resolution for a bounded ownership transaction. The caller
 * borrows an active frame, acquires the returned domain before inspecting
 * owner state, and releases it only after retirement callbacks finish.
 * A location selects at most one bool busy or actual Cell Header domain. A
 * Frame slot selects neither: only the Root's single executor reaches it.
 * LEFT runs once a busy domain is free again.
 * These addresses never grant guest borrowing or mutation permissions. */
typedef struct XrtManagedSlotLocation {
    XrtManagedHeader **owner;
    bool *busy;
    XrtManagedHeader *cell_domain;
    void (*left)(void *);
    void *left_context;
} XrtManagedSlotLocation;
XR_FUNC XrtManagedStatus xrt_managed_slot_location(XrtManagedFrame *, size_t,
    XrtManagedSlotLocation *);

/* Borrow a frame-chain boundary while the current stack owns the Root.
 * A callback can retire the frames above it after a caught failure. */
XR_FUNC XrtManagedFrame *xrt_managed_frame_boundary(XrtManagedRoot *);
XR_FUNC XrtManagedStatus xrt_managed_frame_unwind(XrtManagedRoot *, XrtManagedFrame *boundary);

/* One factory fills a local pending allocation. Finish retires its input pins
 * after commit or abort. Neither callback may leave nonlocally or use
 * Root/Place operations; finish runs once whenever initialize was reached.
 * The new owner is returned through the true-empty output, and a rejected
 * construction publishes nothing. */
typedef struct XrtManagedSlotConstruction {
    XrtManagedStatus (*initialize)(XrtManagedHeader *, void *);
    void (*finish)(void *);
    void *context;
} XrtManagedSlotConstruction;
XR_FUNC XrtManagedStatus xrt_managed_construct(XrtManagedOps *, size_t bytes,
    const XrtManagedSlotConstruction *, XrtManagedHeader **empty);
/* Borrow the actual Root of a live frame for a nested ordinary temporary
 * frame. This neither extends its lifetime nor authorizes a guest operation. */
XR_FUNC XrtManagedRoot *xrt_managed_frame_root(XrtManagedFrame *);
XR_FUNC bool xrt_managed_frame_uses_billing(const XrtManagedFrame *, const XrtBillingOwner *);

/* A Cell domain pins its real owner before entering its atomic Header guard.
 * A bool domain belongs to one executor. An unguarded domain is a Frame slot
 * of the single executor or a frozen external field that is never replaced;
 * entering it does nothing and it is always held. The descriptor stays borrowed and
 * unchanged until leave; entering confers no guest mutation permission. */
XR_FUNC bool xrt_managed_domain_unguarded(XrtManagedSlotLocation);
XR_FUNC bool xrt_managed_domain_valid(XrtManagedSlotLocation);
XR_FUNC bool xrt_managed_domain_same(XrtManagedSlotLocation, XrtManagedSlotLocation);
XR_FUNC XrtManagedStatus xrt_managed_domain_enter(XrtManagedSlotLocation);
XR_FUNC bool xrt_managed_domain_held(XrtManagedSlotLocation);
XR_FUNC void xrt_managed_domain_leave(XrtManagedSlotLocation);
typedef XrtManagedStatus (*XrtManagedPayloadEdit)(XrtManagedHeader *, void *);
/* Edit the live payload of an admitted local binding. A miss leaves the
 * context and slots untouched. The caller supplies the write authority and
 * retains the allocation path. The callback returns normally and cannot replace
 * owners or mutate the Root or any Place. */
XR_FUNC XrtManagedStatus xrt_managed_slot_edit_local(XrtManagedFrame *, size_t binding,
    XrtManagedPayloadEdit, void *);
#endif // XNATIVE_MANAGED_ROOT_H
