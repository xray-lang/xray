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

#include "os/os_native_output.h"
#include "os/os_thread.h"
#include "os/os_time.h"
#include "xray_native_runtime.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct LirHostLoopFixture {
    atomic_bool pending;
    uint64_t thread;
    bool quit;
} LirHostLoopFixture;

static void host_loop_require(bool condition, const char *message) {
    if (condition) return;
    fprintf(stderr, "host loop: %s\n", message);
    exit(2);
}

static void host_loop_post(void *context) {
    LirHostLoopFixture *host = context;
    atomic_store_explicit(&host->pending, true, memory_order_release);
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
    return (XrtHostLoop){host_loop_post, host_loop_quit, host};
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
        if (atomic_exchange_explicit(&host->pending, false, memory_order_acquire)) {
            (void)xrt_main_drain(0);
            ++turns;
        } else {
            xr_time_sleep_ms(1);
        }
        const uint64_t now = xr_time_monotonic_ns();
        host_loop_require(start && now >= start && now - start < UINT64_C(5000000000),
            "timed out waiting for a guest completion or quit");
    }
    host_loop_require(turns >= 2, "guest must start and resume in separate host turns");
    const char end[] = "host return\n";
    host_loop_require(!xrt_io_write(1, end, sizeof(end) - 1).failed, "cannot report loop return");
}

#endif /* LIR_HOST_LOOP_FIXTURE_H */
