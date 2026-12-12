/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * slot_support.h - Test scaffolding that keeps produced owners in Frame slots
 *
 * KEY CONCEPT:
 *   Runtime producers return their owner. Tests that keep values in a Frame
 *   run the producer and then move its result into one slot, retiring the
 *   slot's previous owner. A rejected producer leaves the slot unchanged.
 */
#ifndef XRAY_TEST_SLOT_SUPPORT_H
#define XRAY_TEST_SLOT_SUPPORT_H
#include "runtime/native/xnative_managed_root.h"
#include <stdlib.h>

static _Thread_local XrtManagedHeader *slot_out;
static _Thread_local XrtManagedStatus slot_made;

static inline XrtManagedStatus slot_store(XrtManagedFrame *frame, size_t slot, XrtManagedStatus status,
    XrtManagedHeader *made) {
    /* A producer that parked or produced None returns no owner; the slot is unchanged. */
    if (status == XRT_MANAGED_OK && made) status = xrt_managed_slot_replace(frame, slot, &made);
    xrt_managed_drop(made);
    return status;
}
/* A public producer returns its owner, or NULL after recording a failure on
 * the execution. A returned owner replaces the slot's committed owner. */
static inline void slot_keep(XrtManagedFrame *frame, size_t slot, XrtManagedHeader *made) {
    if (made && slot_store(frame, slot, XRT_MANAGED_OK, made) != XRT_MANAGED_OK) abort();
}
/* CALL names slot_out as its true-empty output. The comma operators order the
 * reset, the producer and the store. */
#define SLOT_INTO(frame, slot, call) \
    (slot_out = NULL, slot_made = (call), slot_store((frame), (slot), slot_made, slot_out))
#endif
