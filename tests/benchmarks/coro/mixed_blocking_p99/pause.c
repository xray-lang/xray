/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * pause.c - Shared blocking syscall for a paired scheduler benchmark
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <stdint.h>
#include <time.h>

int64_t mixed_wait_micros(int64_t duration) {
    struct timespec wait = {duration / INT64_C(1000000), (duration % INT64_C(1000000)) * 1000};
    struct timespec start, end;
    if (clock_gettime(CLOCK_MONOTONIC, &start) != 0) return -1;
    while (nanosleep(&wait, &wait) != 0) {
        if (errno != EINTR) return -1;
    }
    if (clock_gettime(CLOCK_MONOTONIC, &end) != 0) return -1;
    return (end.tv_sec - start.tv_sec) * INT64_C(1000000) +
        (end.tv_nsec - start.tv_nsec) / 1000;
}
