/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_host_loop_fixture.h - A headless event loop for hosted source programs
 */
#ifndef LIR_HOST_LOOP_FIXTURE_H
#define LIR_HOST_LOOP_FIXTURE_H

#if defined(XR_LIR_APPKIT_LOOP)
#include "lir_appkit_loop.h"
#else

#include "os/os_native_output.h"
#include "os/os_thread.h"
#include "os/os_time.h"
#include "xray_native_runtime.h"
#include <stdio.h>
#include <stdlib.h>

typedef struct LirHostLoopFixture {
    xr_mutex_t lock;
    xr_cond_t posted;
    uint64_t thread;
    bool pending, quit;
} LirHostLoopFixture;

static void host_loop_require(bool condition, const char *message) {
    if (condition) return;
    fprintf(stderr, "host loop: %s\n", message);
    exit(2);
}

static void host_loop_post(void *context) {
    LirHostLoopFixture *host = context;
    xr_mutex_lock(&host->lock);
    host->pending = true;
    xr_cond_signal(&host->posted);
    xr_mutex_unlock(&host->lock);
}

static void host_loop_quit(void *context) {
    LirHostLoopFixture *host = context;
    host_loop_require(xr_thread_current_id() == host->thread && !host->quit,
        "quit must run once on the owning thread");
    host->quit = true;
    const char text[] = "host quit\n";
    host_loop_require(!xrt_io_write(1, text, sizeof(text) - 1).failed, "cannot report quit");
}

static XrtHostLoop host_loop_fixture(LirHostLoopFixture *host) {
    host->thread = xr_thread_current_id();
    host_loop_require(host->thread != 0, "cannot identify the owning thread");
    xr_mutex_init(&host->lock);
    xr_cond_init(&host->posted);
    return (XrtHostLoop){host_loop_post, host_loop_quit, host};
}

static void host_loop_destroy(LirHostLoopFixture *host) {
    xr_cond_destroy(&host->posted);
    xr_mutex_destroy(&host->lock);
}

static void host_loop_wait_for_post(LirHostLoopFixture *host, uint64_t start) {
    const uint64_t limit = UINT64_C(60000000000);
    xr_mutex_lock(&host->lock);
    while (!host->pending) {
        uint64_t now = xr_time_monotonic_ns();
        host_loop_require(start && now >= start && now - start < limit,
            "timed out waiting for a guest completion or quit");
        (void)xr_cond_wait_for_ns(&host->posted, &host->lock, limit - (now - start));
    }
    host->pending = false;
    xr_mutex_unlock(&host->lock);
}

static bool host_loop_finished(void) {
    FILE *marker = NULL;
#if defined(XR_OS_WINDOWS)
    if (fopen_s(&marker, "host.done", "rb") != 0) return false;
#else
    marker = fopen("host.done", "rb");
    if (!marker) return false;
#endif
    host_loop_require(fclose(marker) == 0, "cannot close the completion marker");
    return true;
}

static void host_loop_run(void *context) {
    LirHostLoopFixture *host = context;
    host_loop_require(xr_thread_current_id() == host->thread, "run must use the owning thread");
    const char begin[] = "host enter\n";
    host_loop_require(!xrt_io_write(1, begin, sizeof(begin) - 1).failed, "cannot report loop entry");
    const uint64_t start = xr_time_monotonic_ns();
    unsigned turns = 0;
    while (!host->quit && !host_loop_finished()) {
        host_loop_wait_for_post(host, start);
        (void)xrt_main_drain(0);
        ++turns;
        const uint64_t now = xr_time_monotonic_ns();
        host_loop_require(start && now >= start && now - start < UINT64_C(60000000000),
            "timed out waiting for a guest completion or quit");
    }
    host_loop_require(turns >= 2, "guest must start and resume in separate host turns");
    const char end[] = "host return\n";
    host_loop_require(!xrt_io_write(1, end, sizeof(end) - 1).failed, "cannot report loop return");
}

#endif // XR_LIR_APPKIT_LOOP

#endif /* LIR_HOST_LOOP_FIXTURE_H */
