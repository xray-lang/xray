/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * slot_store.h - Test scaffolding that keeps produced owners in Frame slots
 *
 * KEY CONCEPT:
 *   Runtime producers return their owner. Tests that keep values in a Frame
 *   run the producer and then move its result into one slot, retiring the
 *   slot's previous owner. A rejected producer leaves the slot unchanged.
 */
#ifndef XRAY_TEST_SLOT_STORE_H
#define XRAY_TEST_SLOT_STORE_H
#include "runtime/native/xnative_managed_root.h"
#include <stdlib.h>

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
#endif
