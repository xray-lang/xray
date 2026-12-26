/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "os/os_file_metadata.h"
#include "os/os_net_resolve.h"
#include "os/os_thread.h"
#include "runtime/native/xnative_array_backing.h"
#include "runtime/native/xnative_connect.h"
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_task_record.h"
#include "xray_native_values.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "slot_support.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)

typedef struct ResolverProbe {
    xr_mutex_t lock;
    xr_cond_t changed;
    XrtTaskHandle waiter, peer;
    XrtNativeWait lookup;
    XrtManagedRoot *root;
    XrtManagedFrame *frame;
    bool cancel, entered, proceed, returned, retired;
} ResolverProbe;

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
        CHECK(xr_cond_wait_for_ns(&probe->changed, &probe->lock, UINT64_C(10000000000)));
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
    CHECK(probe->entered && !probe->proceed && !probe->returned);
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
        CHECK(xr_cond_wait_for_ns(&probe->changed, &probe->lock, UINT64_C(10000000000)));
    xr_mutex_unlock(&probe->lock);
    if (probe->cancel)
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
    if (probe->cancel) {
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

static XrtTaskStep resolver_start(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    ResolverProbe *probe = context;
    XrtScheduler *s = xrt_execution_tasks();
    CHECK(!count);
    probe->root = xrt_native_managed_root(1);
    CHECK(xrt_managed_frame_enter(probe->root, 2, &probe->frame) == XRT_MANAGED_OK);
    slot_keep(probe->frame, 0, xrt_native_string_create("localhost", sizeof("localhost") - 1, 1));
    XrtManagedHeader *host = NULL;
    CHECK(xrt_managed_slot_borrow(probe->frame, 0, &host) == XRT_MANAGED_OK && host);
    CHECK(SLOT_INTO(probe->frame, 1, xrt_resolve_begin(&probe->lookup, (const XrtStringBacking *)host,
        &slot_out)) == XRT_MANAGED_OK);
    CHECK(probe->lookup.request && probe->lookup.ready == XRT_TASK_PARKED);
    CHECK(xrt_sched_spawn(s, resolver_peer, probe, 0, NULL, 0, &probe->peer) == XRT_MANAGED_OK);
    return (XrtTaskStep){.wait_for=probe->lookup.ready,.resume=resolver_resume,.frame=probe,
        .drop_frame=resolver_drop,.wait_source=1};
}

static void resolver_run(void *context) {
    ResolverProbe *probe = context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    CHECK(xrt_sched_spawn(s, resolver_start, probe, 0, NULL, 0, &probe->waiter) == XRT_MANAGED_OK);
    XrtTaskResult ready = {0};
    CHECK(xrt_sched_await(s, probe->waiter, &ready) == XRT_MANAGED_OK);
    CHECK(ready.kind == (probe->cancel ? XRT_TASK_CANCELLED : XRT_TASK_VALUE));
    CHECK(!probe->lookup.request && !probe->frame);
    CHECK(xrt_sched_release(s, probe->waiter) == XRT_MANAGED_OK);
    CHECK(xrt_sched_release(s, probe->peer) == XRT_MANAGED_OK);
    if (probe->cancel) release_provider(probe);
}

static void resolver_retired(void *context) {
    ResolverProbe *probe = context;
    CHECK(xrt_execution_tasks() && !xrt_execution_tasks()->core);
    xr_mutex_lock(&probe->lock);
    CHECK(probe->returned);
    xr_mutex_unlock(&probe->lock);
    probe->retired = true;
}

void test_sched_resolver(const XrtSourceLocation *location) {
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(location, 1, &locations) == XRT_LOCATION_OK);
    for (unsigned cancel = 0; cancel < 2; ++cancel) {
        ResolverProbe probe = {.cancel=cancel != 0};
        XrtValueRoot values = {0};
        XrtExecutionFailure failure = {0};
        xr_mutex_init(&probe.lock);
        xr_cond_init(&probe.changed);
        atomic_store_explicit(&active_probe, &probe, memory_order_release);
        const XrtTestRetirementHook retirement = {.retiring=resolver_retired,.context=&probe};
        CHECK(xrt_run_embedded_test_action(locations, &failure, resolver_run, &probe, &values,
            xr_os_io_file_metadata_close, &retirement, NULL, (XrtTestActionOptions){0}) == XRT_EXECUTION_COMPLETED);
        CHECK(probe.retired && xrt_value_root_empty(&values));
        atomic_store_explicit(&active_probe, NULL, memory_order_release);
        xr_cond_destroy(&probe.changed);
        xr_mutex_destroy(&probe.lock);
    }
    xrt_locations_release(locations);
}
