/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_deadline_output.h - What both backends report of a test that ran out of time
 */
#ifndef TEST_DEADLINE_OUTPUT_H
#define TEST_DEADLINE_OUTPUT_H
#include "runtime/native/xnative_execution.h"
#include "os/os_time.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)

typedef struct OutputProbe {
    unsigned calls;
    bool delay_first;
} OutputProbe;

static void count_output(void *context, bool acquire) {
    OutputProbe *probe = context;
    if (!acquire || ++probe->calls != 1 || !probe->delay_first) return;
    /* Let the budget expire on a real host monotonic clock before the
     * acyclic body reaches its return and the cleanup in front of it. */
    uint64_t start = xr_time_monotonic_ns(), now = start;
    CHECK(start != 0);
    while (now - start < UINT64_C(100000000)) {
        xr_time_sleep_ms(100);
        now = xr_time_monotonic_ns();
        CHECK(now >= start);
    }
}

static void record_timeout(const XrtSourceLocation *at) {
    CHECK(at && at->line && at->column);
    fputs("timeout ", stderr);
    CHECK(fwrite(at->path, 1, at->path_length, stderr) == at->path_length);
    fprintf(stderr, ":%" PRIu32 ":%" PRIu32 "-%" PRIu32 ":%" PRIu32 "\n",
        at->line, at->column, at->end_line, at->end_column);
}
#endif // TEST_DEADLINE_OUTPUT_H
