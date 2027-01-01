/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "os/os_file_metadata.h"
#include "os/os_net_readiness.h"
#include "os/os_net_resolve.h"
#include "os/os_thread.h"
#include "os/os_time.h"
#include "runtime/native/xnative_array_backing.h"
#include "runtime/native/xnative_connect.h"
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_net_ready.h"
#include "runtime/native/xnative_task_record.h"
#include "xray_native_values.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "slot_support.h"
#include "runtime_entries.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)

/* How a lookup ends: with the addresses of the gated provider, by the peer's
 * cancellation or by its deadline while the provider is held, or without any
 * gate. */
typedef enum ResolverEnd { RESOLVER_ANSWER, RESOLVER_CANCEL, RESOLVER_EXPIRE, RESOLVER_PLAIN } ResolverEnd;

typedef struct ResolverProbe {
    xr_mutex_t lock;
    xr_cond_t changed;
    XrtTaskHandle waiter, peer;
    XrtNativeWait lookup;
    XrtManagedRoot *root;
    XrtManagedFrame *frame;
    ResolverEnd end;
    bool entered, proceed, returned, retired;
} ResolverProbe;

/* The thread starts of this executable, and how many the system refuses next. */
extern atomic_uint refuse_threads, thread_starts;
static _Atomic(ResolverProbe *) active_probe;
XR_FUNC XrOsResolveStatus xr_test_os_resolve_hostname(const char *, XrOsResolveRows *);
void test_sched_resolver(const XrtSourceLocation *);

/* Test link uses the same OS source with this entry point renamed. Gate its
 * call only after the production worker has claimed the actual job. */
XR_FUNC XrOsResolveStatus xr_os_resolve_hostname(const char *name, XrOsResolveRows *rows) {
    ResolverProbe *probe = atomic_load_explicit(&active_probe, memory_order_acquire);
    if (!probe) return xr_test_os_resolve_hostname(name, rows);
    CHECK(!xrt_execution_tasks() && !strcmp(name, "localhost"));
    xr_mutex_lock(&probe->lock);
    CHECK(!probe->entered);
    probe->entered = true;
    xr_cond_broadcast(&probe->changed);
    while (!probe->proceed)
        CHECK(xr_cond_wait_for_ns(&probe->changed, &probe->lock, UINT64_C(60000000000)));
    xr_mutex_unlock(&probe->lock);

    XrOsResolveStatus status = xr_test_os_resolve_hostname(name, rows);
    CHECK(status == XR_OS_RESOLVE_DONE && rows->count);
    xr_mutex_lock(&probe->lock);
    probe->returned = true;
    xr_mutex_unlock(&probe->lock);
    return status;
}

static void release_provider(ResolverProbe *probe) {
    xr_mutex_lock(&probe->lock);
    /* A deadline may come before the provider got the name. */
    CHECK((probe->entered || probe->end == RESOLVER_EXPIRE) && !probe->proceed && !probe->returned);
    probe->proceed = true;
    xr_cond_broadcast(&probe->changed);
    xr_mutex_unlock(&probe->lock);
}

static XrtTaskStep resolver_peer(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    ResolverProbe *probe = context;
    XrtScheduler *s = xrt_execution_tasks();
    CHECK(!count && probe->waiter && xrt_sched_suspensions(s) == 1);
    CHECK(xrt_park_phase(atomic_load_explicit(&((const XrtTask *)probe->waiter)->park, memory_order_acquire)) == XRT_PARK_PARKED);
    xr_mutex_lock(&probe->lock);
    while (!probe->entered)
        CHECK(xr_cond_wait_for_ns(&probe->changed, &probe->lock, UINT64_C(60000000000)));
    xr_mutex_unlock(&probe->lock);
    if (probe->end == RESOLVER_CANCEL)
        CHECK(xrt_sched_cancel(s, probe->waiter, 1) == XRT_MANAGED_OK);
    else
        release_provider(probe);
    return (XrtTaskStep){0};
}

static void resolver_drop(void *context) {
    ResolverProbe *probe = context;
    xrt_native_wait_drop(&probe->lookup);
    CHECK(xrt_managed_frame_leave(probe->root, probe->frame) == XRT_MANAGED_OK);
    probe->frame = NULL;
}

static XrtTaskStep resolver_resume(void *context, XrtTaskResult ready) {
    ResolverProbe *probe = context;
    XrtManagedHeader *owner = NULL;
    if (probe->end == RESOLVER_EXPIRE) {
        CHECK(ready.kind == XRT_TASK_VALUE);
        CHECK(SLOT_INTO(probe->frame, 1, xrt_resolve_finish(&probe->lookup, &slot_out)) == XRT_MANAGED_OK);
        CHECK(xrt_managed_slot_borrow(probe->frame, 1, &owner) == XRT_MANAGED_OK && !owner);
    } else if (probe->end == RESOLVER_CANCEL) {
        CHECK(ready.kind == XRT_TASK_CANCELLED && probe->lookup.request);
        CHECK(xrt_managed_slot_borrow(probe->frame, 1, &owner) == XRT_MANAGED_OK && !owner);
    } else {
        CHECK(ready.kind == XRT_TASK_VALUE);
        CHECK(SLOT_INTO(probe->frame, 1, xrt_resolve_finish(&probe->lookup, &slot_out)) == XRT_MANAGED_OK);
        CHECK(xrt_managed_slot_borrow(probe->frame, 1, &owner) == XRT_MANAGED_OK);
        CHECK(xrt_backing_array_matches(owner, XRT_BACKING_ARRAY_STRING));
        const XrtArrayBacking *rows = (const XrtArrayBacking *)owner;
        bool loopback = false;
        for (size_t i = 0; i < rows->length; ++i) {
            const XrtStringBacking *row = NULL;
            CHECK(xrt_array_backing_string_at(rows, i, &row) == XRT_MANAGED_OK);
            loopback |= !strcmp(row->bytes, "127.0.0.1") || !strcmp(row->bytes, "::1");
        }
        CHECK(loopback);
    }
    return (XrtTaskStep){.result=ready};
}

/* Cancels a lookup that no thread can take. */
static XrtTaskStep resolver_waits(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args; (void)count;
    const ResolverProbe *probe = context;
    CHECK(probe->lookup.request);
    CHECK(xrt_sched_cancel(xrt_execution_tasks(), probe->waiter, 1) == XRT_MANAGED_OK);
    return (XrtTaskStep){0};
}

static XrtTaskStep resolver_start(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    ResolverProbe *probe = context;
    XrtScheduler *s = xrt_execution_tasks();
    CHECK(!count);
    probe->root = xrt_native_managed_root(1);
    CHECK(frame_enter(probe->root, 2, &probe->frame) == XRT_MANAGED_OK);
    slot_keep(probe->frame, 0, xrt_native_string_create("localhost", sizeof("localhost") - 1, 1));
    XrtManagedHeader *host = NULL;
    CHECK(xrt_managed_slot_borrow(probe->frame, 0, &host) == XRT_MANAGED_OK && host);
    const uint64_t deadline = probe->end == RESOLVER_EXPIRE ? xr_time_monotonic_ms() + 5 : 0;
    CHECK(SLOT_INTO(probe->frame, 1, xrt_resolve_begin(&probe->lookup, (const XrtStringBacking *)host, deadline,
        &slot_out)) == XRT_MANAGED_OK);
    CHECK(probe->lookup.request && probe->lookup.ready == XRT_TASK_PARKED);
    if (probe->end == RESOLVER_ANSWER || probe->end == RESOLVER_CANCEL)
        CHECK(sched_spawn(s, atomic_load(&refuse_threads) ? resolver_waits : resolver_peer, probe, 0, NULL, 0,
            &probe->peer) == XRT_MANAGED_OK);
    return (XrtTaskStep){.wait_for=probe->lookup.ready,.resume=resolver_resume,.frame=probe,
        .drop_frame=resolver_drop,.wait_source=1};
}

static void resolver_run(void *context) {
    ResolverProbe *probe = context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    CHECK(sched_spawn(s, resolver_start, probe, 0, NULL, 0, &probe->waiter) == XRT_MANAGED_OK);
    XrtTaskResult ready = {0};
    CHECK(xrt_sched_await(s, probe->waiter, &ready) == XRT_MANAGED_OK);
    CHECK(ready.kind == (probe->end == RESOLVER_CANCEL ? XRT_TASK_CANCELLED : XRT_TASK_VALUE));
    CHECK(!probe->lookup.request && !probe->frame);
    CHECK(xrt_sched_release(s, probe->waiter) == XRT_MANAGED_OK);
    if (probe->end != RESOLVER_EXPIRE) CHECK(xrt_sched_release(s, probe->peer) == XRT_MANAGED_OK);
    if (probe->end != RESOLVER_ANSWER) release_provider(probe);
}

static void lookup(XrtScheduler *s) {
    ResolverProbe probe = {.end=RESOLVER_PLAIN};
    XrtTaskResult ready = {0};
    CHECK(sched_spawn(s, resolver_start, &probe, 0, NULL, 0, &probe.waiter) == XRT_MANAGED_OK);
    CHECK(xrt_sched_await(s, probe.waiter, &ready) == XRT_MANAGED_OK && ready.kind == XRT_TASK_VALUE);
    CHECK(xrt_sched_release(s, probe.waiter) == XRT_MANAGED_OK);
}

/* One thread looks up names that follow each other. */
static void resolver_reuses_its_thread(void *context) {
    (void)context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    lookup(s);
    const unsigned starts = atomic_load(&thread_starts);
    for (unsigned i = 0; i < 4; ++i) lookup(s);
    CHECK(atomic_load(&thread_starts) == starts);
}

/* A thread without work ends, and the next name gets a new one. */
static void resolver_ends_idle_threads(void *context) {
    (void)context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    s->lookup_idle_ns = 1;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    lookup(s);
    const unsigned starts = atomic_load(&thread_starts);
    /* A system may round the idle time up to some milliseconds, so the pause
     * between two names grows until it is longer. */
    for (unsigned pause = 0; atomic_load(&thread_starts) < starts + 3; ++pause) {
        xr_time_sleep_ms(pause);
        lookup(s);
    }
}

/* A host keeps its process, however long the attempts to start a thread fail. */
static void resolver_gets_its_thread_late(void *context) {
    (void)context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    s->blocking_limits.exhausted_ns = UINT64_C(10000000);
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    atomic_store(&refuse_threads, 5u);
    lookup(s);
    CHECK(!atomic_load(&refuse_threads));
}

/* The thread never starts, and the retirement has none to join. */
static void resolver_without_a_thread(void *context) {
    (void)context;
    ResolverProbe probe = {.end=RESOLVER_CANCEL};
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    atomic_store(&refuse_threads, UINT_MAX);
    XrtTaskResult ready = {0};
    CHECK(sched_spawn(s, resolver_start, &probe, 0, NULL, 0, &probe.waiter) == XRT_MANAGED_OK);
    CHECK(xrt_sched_await(s, probe.waiter, &ready) == XRT_MANAGED_OK && ready.kind == XRT_TASK_CANCELLED);
    CHECK(xrt_sched_release(s, probe.waiter) == XRT_MANAGED_OK);
    CHECK(xrt_sched_release(s, probe.peer) == XRT_MANAGED_OK);
}

/* Two waits for a socket that nobody waits for any more. The poller has to
 * give up their leases, or the retirement if its thread never starts. */
typedef struct ReadyProbe {
    XrOsNetWake pipe;
    unsigned refused, leases;
} ReadyProbe;

static bool ready_lease(void *context) {
    ++((ReadyProbe *)context)->leases;
    return true;
}

static void ready_unlease(void *context) { --((ReadyProbe *)context)->leases; }

static void poller_without_its_thread(void *context) {
    ReadyProbe *probe = context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    atomic_store(&refuse_threads, probe->refused);
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(xrt_value_root_active(), &billing) == XRT_MANAGED_OK);
    XrtNetPoller *poller = NULL;
    CHECK(xrt_net_poller_for_execution(s, billing, &poller) == XRT_MANAGED_OK);
    const XrtNetReadyOwner owner = {billing, probe, ready_lease, ready_unlease};
    for (unsigned i = 0; i < 2; ++i) {
        XrtNetReadiness *ready = NULL;
        CHECK(xrt_net_ready_arm(poller, owner, probe->pipe.reader, false, UINT64_MAX, &ready) == XRT_MANAGED_OK);
        xrt_net_ready_abandon(&ready);
    }
    if (probe->refused != UINT_MAX) return;
    CHECK(probe->leases == 2);
    /* A failed execution retires what it has without waiting for its tasks. */
    XrtNativeWait none = {0};
    CHECK(xrt_native_wait_cancelled(&none, (XrtTaskResult){.kind=XRT_TASK_CANCELLED}, 0));
}

static void run_action(XrtLocationOwner *locations, void (*body)(void *), void *context,
    XrtExecutionStatus expected) {
    XrtValueRoot values = {0};
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded_test_action(locations, &failure, body, context, &values,
        NULL, (XrtTestActionOptions){0}) == expected);
    if (expected == XRT_EXECUTION_FAILURE) xrt_execution_failure_drop(&failure);
    CHECK(xrt_value_root_empty(&values));
    atomic_store(&refuse_threads, 0);
}

static void resolver_retired(void *context) {
    ResolverProbe *probe = context;
    CHECK(xrt_execution_tasks() && !xrt_execution_tasks()->core);
    xr_mutex_lock(&probe->lock);
    CHECK(probe->returned == probe->entered);
    xr_mutex_unlock(&probe->lock);
    probe->retired = true;
}

void test_sched_resolver(const XrtSourceLocation *location) {
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(location, 1, &locations) == XRT_LOCATION_OK);
    for (ResolverEnd end = RESOLVER_ANSWER; end <= RESOLVER_EXPIRE; ++end) {
        ResolverProbe probe = {.end=end};
        XrtValueRoot values = {0};
        XrtExecutionFailure failure = {0};
        xr_mutex_init(&probe.lock);
        xr_cond_init(&probe.changed);
        atomic_store_explicit(&active_probe, &probe, memory_order_release);
        const XrtTestRetirementHook retirement = {.retiring=resolver_retired,.context=&probe};
        CHECK(xrt_run_embedded_test_action(locations, &failure, resolver_run, &probe, &values,
            &retirement, (XrtTestActionOptions){0}) == XRT_EXECUTION_COMPLETED);
        CHECK(probe.retired && xrt_value_root_empty(&values));
        atomic_store_explicit(&active_probe, NULL, memory_order_release);
        xr_cond_destroy(&probe.changed);
        xr_mutex_destroy(&probe.lock);
    }
    run_action(locations, resolver_reuses_its_thread, NULL, XRT_EXECUTION_COMPLETED);
    run_action(locations, resolver_ends_idle_threads, NULL, XRT_EXECUTION_COMPLETED);
    run_action(locations, resolver_gets_its_thread_late, NULL, XRT_EXECUTION_COMPLETED);
    run_action(locations, resolver_without_a_thread, NULL, XRT_EXECUTION_COMPLETED);
    ReadyProbe ready = {.pipe=XR_OS_NET_WAKE_EMPTY, .refused=5};
    CHECK(xr_os_net_wake_open(&ready.pipe));
    run_action(locations, poller_without_its_thread, &ready, XRT_EXECUTION_COMPLETED);
    CHECK(!ready.leases);
    ready.refused = UINT_MAX;
    run_action(locations, poller_without_its_thread, &ready, XRT_EXECUTION_FAILURE);
    CHECK(!ready.leases);
    xr_os_net_wake_close(&ready.pipe);
    xrt_locations_release(locations);
}
