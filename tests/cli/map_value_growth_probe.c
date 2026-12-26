/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * Reads the allocations of one unmodified generated program at each line that
 * it prints. What a Map holds has one owner while it is edited, so only growth
 * allocates: 128 additions double a capacity twice more than 32 do, and a copy
 * on every edit would add 96 allocations.
 */
#include "runtime/native/xnative_values.h"
#include <stdio.h>

enum { LINES = 13 };
static size_t made[LINES];
static unsigned lines;

static void measured_line(const XrtPrintPiece *pieces, uint32_t count, uint32_t source) {
    XrtBillingOwner *billing = NULL;
    if (lines < LINES && xrt_native_values_prepare(xrt_value_root_current(source), &billing) == XRT_MANAGED_OK)
        made[lines] = xrt_billing_owner_stats(billing).allocations;
    ++lines;
    xrt_print_line(pieces, count, source);
}

#define xrt_print_line measured_line
#define main map_program_main
#include "task_program.inc"
#undef main

int main(void) {
    int status = map_program_main();
    if (status || lines != LINES) {
        fprintf(stderr, "status=%d lines=%u\n", status, lines);
        return 1;
    }
    for (unsigned n = 2; n < LINES; n += 2) {
        size_t few = made[n - 1] - made[n - 2], many = made[n] - made[n - 1];
        printf("place %u: %zu/%zu allocations\n", n / 2, few, many);
        if (!few || many > few + 2) status = 1;
    }
    return status;
}
