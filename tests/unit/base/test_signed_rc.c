/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_signed_rc.c - Published counts and last-owner handoff ordering
 */
#include "base/xsigned_rc.h"
#include "os/os_thread.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "%d: %s\n", __LINE__, #condition); abort(); \
} } while (0)

enum { THREAD_COUNT = 8, REFERENCE_ROUNDS = 100000, OWNER_HANDOFFS = 2000 };
static _Atomic(int32_t) shared;
static _Atomic(bool) started;

static void counter_boundaries(void) {
    _Atomic(int32_t) references;
    xr_signed_rc_initialize(&references);
    CHECK(xr_signed_rc_retain(&references) && xr_signed_rc_read(&references) == 2);
    CHECK(xr_signed_rc_release(&references) == XR_SIGNED_RC_ALIVE);
    CHECK(xr_signed_rc_release(&references) == XR_SIGNED_RC_LAST);
    CHECK(xr_signed_rc_read(&references) == 0 && !xr_signed_rc_retain(&references));
    CHECK(xr_signed_rc_release(&references) == XR_SIGNED_RC_INVALID);
    const int32_t limits[] = {INT32_MAX, -INT32_MAX};
    for (size_t i = 0; i < sizeof(limits) / sizeof(*limits); ++i) {
        atomic_store_explicit(&references, limits[i], memory_order_relaxed);
        CHECK(!xr_signed_rc_retain(&references));
        CHECK(xr_signed_rc_read(&references) == limits[i]);
    }
    /* Counting stops one short of the immortal value and never reaches it. */
    xr_signed_rc_make_immortal(&references);
    CHECK(xr_signed_rc_retain(&references) && xr_signed_rc_immortal(&references));
    CHECK(xr_signed_rc_release(&references) == XR_SIGNED_RC_ALIVE && !xr_signed_rc_unique(&references));
    CHECK(xr_signed_rc_read(&references) == INT32_MIN);
    atomic_store_explicit(&references, 0, memory_order_relaxed);
    CHECK(xr_signed_rc_release(&references) == XR_SIGNED_RC_INVALID);
    atomic_store_explicit(&references, -2, memory_order_release);
    CHECK(!xr_signed_rc_unique(&references));
    CHECK(xr_signed_rc_release(&references) == XR_SIGNED_RC_ALIVE);
    CHECK(xr_signed_rc_unique(&references) && xr_signed_rc_read(&references) == 1);
    CHECK(xr_signed_rc_release(&references) == XR_SIGNED_RC_LAST);
}

static void *count_worker(void *unused) {
    (void)unused;
    while (!atomic_load_explicit(&started, memory_order_acquire)) xr_thread_yield();
    for (uint32_t round = 0; round < REFERENCE_ROUNDS; ++round) {
        if (!xr_signed_rc_retain(&shared)) return (void *)(uintptr_t)1;
        if (xr_signed_rc_release(&shared) != XR_SIGNED_RC_ALIVE) return (void *)(uintptr_t)2;
    }
    return NULL;
}

typedef struct ReferenceHandoff {
    _Atomic(int32_t) references;
    uint32_t payload, observed;
} ReferenceHandoff;

static void *handoff_reader(void *opaque) {
    ReferenceHandoff *handoff = opaque;
    handoff->observed = handoff->payload;
    if (xr_signed_rc_release(&handoff->references) != XR_SIGNED_RC_ALIVE) return (void *)(uintptr_t)3;
    return NULL;
}

int main(void) {
    counter_boundaries();
    xr_thread_t threads[THREAD_COUNT];
    xr_signed_rc_initialize(&shared);
    CHECK(xr_signed_rc_promote(&shared));
    atomic_init(&started, false);
    for (uint32_t thread = 0; thread < THREAD_COUNT; ++thread)
        CHECK(xr_thread_create(&threads[thread], count_worker, NULL));
    atomic_store_explicit(&started, true, memory_order_release);
    for (uint32_t thread = 0; thread < THREAD_COUNT; ++thread) {
        void *result = NULL;
        CHECK(xr_thread_join(threads[thread], &result) == 0 && !result);
    }
    CHECK(xr_signed_rc_read(&shared) == -1);
    CHECK(xr_signed_rc_unique(&shared) && xr_signed_rc_read(&shared) == 1);
    CHECK(xr_signed_rc_release(&shared) == XR_SIGNED_RC_LAST);

    for (uint32_t round = 0; round < OWNER_HANDOFFS; ++round) {
        ReferenceHandoff handoff = {.payload=round};
        xr_signed_rc_initialize(&handoff.references);
        CHECK(xr_signed_rc_retain(&handoff.references) && xr_signed_rc_promote(&handoff.references));
        xr_thread_t reader;
        CHECK(xr_thread_create(&reader, handoff_reader, &handoff));
        /* The reader's final release and this acquire are the only ordering
         * between its payload read and the following write, before join. */
        while (!xr_signed_rc_unique(&handoff.references)) xr_thread_yield();
        handoff.payload = UINT32_MAX;
        void *result = NULL;
        CHECK(xr_thread_join(reader, &result) == 0 && !result);
        CHECK(handoff.observed == round && xr_signed_rc_read(&handoff.references) == 1);
        CHECK(xr_signed_rc_release(&handoff.references) == XR_SIGNED_RC_LAST);
    }
    puts("signed RC: 8x100000 concurrent references and 2000 last-owner handoffs passed");
    return 0;
}
