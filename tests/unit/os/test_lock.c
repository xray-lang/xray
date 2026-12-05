/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lock.c - Unit tests for the short-section lock
 *
 * KEY CONCEPT:
 *   Zeroed storage is an unlocked lock; try fails while it is held; under
 *   contention every increment of a plain counter survives, including the
 *   ones whose waiters slept until a release woke them.
 */

#include "../test_framework.h"
#include "os/os_lock.h"
#include "os/os_thread.h"
#include <string.h>

enum { CONTENDERS = 8, ROUNDS = 200000 };

typedef struct Shared {
    xr_lock_t lock;
    uint64_t counter;
} Shared;

static void *contend(void *argument) {
    Shared *shared = argument;
    for (int i = 0; i < ROUNDS; ++i) {
        xr_lock_acquire(&shared->lock);
        uint64_t seen = shared->counter;
        /* Widen the section now and then, so that waiters reach the sleep. */
        if (!(i & 1023)) xr_thread_yield();
        shared->counter = seen + 1;
        xr_lock_release(&shared->lock);
    }
    return NULL;
}

TEST(lock_zeroed_is_unlocked) {
    xr_lock_t lock;
    memset(&lock, 0, sizeof(lock));
    ASSERT_TRUE(xr_lock_try_acquire(&lock));
    xr_lock_release(&lock);
}

TEST(lock_try_fails_while_held) {
    xr_lock_t lock;
    xr_lock_init(&lock);
    xr_lock_acquire(&lock);
    ASSERT_FALSE(xr_lock_try_acquire(&lock));
    xr_lock_release(&lock);
    ASSERT_TRUE(xr_lock_try_acquire(&lock));
    xr_lock_release(&lock);
}

TEST(lock_repeated) {
    xr_lock_t lock;
    xr_lock_init(&lock);
    for (int i = 0; i < 10000; ++i) {
        xr_lock_acquire(&lock);
        xr_lock_release(&lock);
    }
    ASSERT_TRUE(xr_lock_try_acquire(&lock));
    xr_lock_release(&lock);
}

TEST(lock_contended_counter) {
    static Shared shared;
    xr_lock_init(&shared.lock);
    shared.counter = 0;
    xr_thread_t threads[CONTENDERS];
    for (int i = 0; i < CONTENDERS; ++i) ASSERT_TRUE(xr_thread_create(&threads[i], contend, &shared));
    for (int i = 0; i < CONTENDERS; ++i) ASSERT_EQ_INT(xr_thread_join(threads[i], NULL), 0);
    ASSERT_EQ_UINT(shared.counter, (uint64_t)CONTENDERS * ROUNDS);
    ASSERT_TRUE(xr_lock_try_acquire(&shared.lock));
    xr_lock_release(&shared.lock);
}

TEST_MAIN_BEGIN()

RUN_TEST_SUITE("Lock - Single thread");
RUN_TEST(lock_zeroed_is_unlocked);
RUN_TEST(lock_try_fails_while_held);
RUN_TEST(lock_repeated);

RUN_TEST_SUITE("Lock - Contention");
RUN_TEST(lock_contended_counter);

TEST_MAIN_END()
