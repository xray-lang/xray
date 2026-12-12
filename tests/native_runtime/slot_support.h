/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * slot_support.h - Sequence a checked producer and its slot replacement
 *
 * KEY CONCEPT:
 *   Runtime producers return their owner. Tests that keep values in a Frame
 *   run the producer and then move its result into one slot, retiring the
 *   slot's previous owner. A rejected producer leaves the slot unchanged.
 */
#ifndef XRAY_TEST_SLOT_SUPPORT_H
#define XRAY_TEST_SLOT_SUPPORT_H
#include "slot_store.h"

static _Thread_local XrtManagedHeader *slot_out;
static _Thread_local XrtManagedStatus slot_made;

/* CALL names slot_out as its true-empty output. The comma operators order the
 * reset, the producer and the store. */
#define SLOT_INTO(frame, slot, call) \
    (slot_out = NULL, slot_made = (call), slot_store((frame), (slot), slot_made, slot_out))
#endif
