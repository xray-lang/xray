/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * fault_points.h - Which allocations and cancellation polls a test makes fail
 *
 * KEY CONCEPT:
 *   Each point costs one more run of the code under test, often a compilation,
 *   and one program has thousands of them. A run therefore takes the first
 *   points, the last ones and an even spread of those between. With
 *   XRAY_EVERY_ALLOCATION=1 in the environment it takes them all; only of a
 *   program with library modules, which has up to 100,000, about a thousand.
 */
#ifndef XR_TEST_FAULT_POINTS_H
#define XR_TEST_FAULT_POINTS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

enum {
    FAULT_POINTS_FIRST = 32,
    FAULT_POINTS_SPREAD = 64,
    FAULT_POINTS_LAST = 8,
    FAULT_POINTS_MOST = 4096,
    FAULT_POINTS_MANY = 1024
};

static inline bool fault_points_every(void) {
    static int every = -1;
    if (every < 0) {
        const char *setting = getenv("XRAY_EVERY_ALLOCATION");
        every = setting && !strcmp(setting, "1");
    }
    return every;
}

/* The point to visit after `point`, of the points below `count`. The odd step
 * keeps the spread from meeting only one of two alternating kinds of point. */
static inline size_t fault_point_next(size_t point, size_t count) {
    if (point + 1 < FAULT_POINTS_FIRST || count < FAULT_POINTS_LAST ||
        point + 1 >= count - FAULT_POINTS_LAST || (fault_points_every() && count <= FAULT_POINTS_MOST))
        return point + 1;
    const size_t spread = fault_points_every() ? FAULT_POINTS_MANY : FAULT_POINTS_SPREAD;
    const size_t step = (count / spread) | 1, last = count - FAULT_POINTS_LAST;
    return last - point > step ? point + step : last;
}

/* The byte of a stored packet to damage after `byte`. The step meets each byte
 * of the words that a packet consists of. */
static inline size_t fault_byte_next(size_t byte) {
    return byte + (fault_points_every() ? 1 : 7);
}

#endif  // XR_TEST_FAULT_POINTS_H
