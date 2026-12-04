/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdint.h>
#include <sys/resource.h>
#include <time.h>

int64_t mixed_wait_micros(int64_t duration) {
    struct timespec before, after;
    if (duration < 0 || clock_gettime(CLOCK_MONOTONIC, &before)) return -1;
    struct timespec remaining = {(time_t)(duration / 1000000), (long)(duration % 1000000 * 1000)};
    while (nanosleep(&remaining, &remaining)) {
        if (errno != EINTR) return -1;
    }
    if (clock_gettime(CLOCK_MONOTONIC, &after)) return -1;
    return (after.tv_sec - before.tv_sec) * INT64_C(1000000) +
        (after.tv_nsec - before.tv_nsec) / INT64_C(1000);
}

int64_t mixed_cpu_millis(void) {
    struct rusage usage;
    if (getrusage(RUSAGE_SELF, &usage)) return -1;
    return (usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) * INT64_C(1000) +
        (usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) / INT64_C(1000);
}
