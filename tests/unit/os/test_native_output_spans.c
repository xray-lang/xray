/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_native_output_spans.c - Unit tests for resuming gathered writes
 *
 * KEY CONCEPT:
 *   A gathered write may stop anywhere: inside a span, at a span boundary or
 *   before a run of empty spans. Skipping the written bytes must leave the
 *   unwritten tail, so a writer that takes any number of bytes per call still
 *   produces the spans' bytes exactly once and in order.
 */

#include "../test_framework.h"
#include "os/os_native_output.h"
#include <stdint.h>
#include <string.h>
#ifndef XR_OS_WINDOWS
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

enum { LINE_MAX_BYTES = 64 };

static const XrtIoSpan line[] = {
    {"", 0}, {"alpha", 5}, {" ", 1}, {NULL, 0}, {"", 0}, {" ", 1}, {"be", 2}, {" ", 1}, {"c", 1}, {"\n", 1}, {"", 0},
};
static const char joined[] = "alpha  be c\n";

/* Drives the spans through a writer that takes at most `budget` bytes;
 * returns SIZE_MAX if a resumed write would start at an empty span. */
static size_t drain(size_t budget, char *out) {
    XrtIoSpan spans[sizeof line / sizeof line[0]];
    memcpy(spans, line, sizeof spans);
    size_t count = sizeof spans / sizeof spans[0], length = 0;
    size_t at = xrt_io_spans_skip(spans, count, 0);
    while (at < count) {
        if (!spans[at].length) return SIZE_MAX;
        size_t written = 0;
        for (size_t i = at; i < count && written < budget; ++i) {
            size_t take = spans[i].length < budget - written ? spans[i].length : budget - written;
            if (take) memcpy(out + length + written, spans[i].bytes, take);
            written += take;
        }
        length += written;
        at += xrt_io_spans_skip(spans + at, count - at, written);
    }
    return length;
}

TEST(spans_every_write_size) {
    for (size_t budget = 1; budget <= sizeof joined; ++budget) {
        char out[LINE_MAX_BYTES] = {0};
        ASSERT_EQ_UINT(drain(budget, out), sizeof joined - 1);
        ASSERT_TRUE(memcmp(out, joined, sizeof joined - 1) == 0);
    }
}

TEST(spans_skip_reports_first_unwritten_span) {
    XrtIoSpan spans[sizeof line / sizeof line[0]];
    size_t count = sizeof spans / sizeof spans[0];
    memcpy(spans, line, sizeof spans);
    ASSERT_EQ_UINT(xrt_io_spans_skip(spans, count, 0), 1);
    memcpy(spans, line, sizeof spans);
    ASSERT_EQ_UINT(xrt_io_spans_skip(spans, count, 3), 1);
    ASSERT_EQ_UINT(spans[1].length, 2);
    ASSERT_TRUE(memcmp(spans[1].bytes, "ha", 2) == 0);
    memcpy(spans, line, sizeof spans);
    /* A write that ends at a boundary passes the empty spans after it. */
    ASSERT_EQ_UINT(xrt_io_spans_skip(spans, count, 6), 5);
    memcpy(spans, line, sizeof spans);
    ASSERT_EQ_UINT(xrt_io_spans_skip(spans, count, sizeof joined - 1), count);
}

TEST(spans_all_empty) {
    XrtIoSpan spans[] = {{"", 0}, {NULL, 0}};
    ASSERT_EQ_UINT(xrt_io_spans_skip(spans, 2, 0), 2);
    ASSERT_EQ_UINT(xrt_io_spans_skip(spans, 0, 0), 0);
}

#ifndef XR_OS_WINDOWS
/* Darwin fails a single write or gathered write of more than INT_MAX bytes,
 * so such an output needs several. The pages are never touched. */
TEST(output_longer_than_one_write) {
    const size_t length = ((size_t)1 << 31) + 4096;
    void *pages = mmap(NULL, length, PROT_READ, MAP_PRIVATE | MAP_ANON, -1, 0);
    ASSERT_TRUE(pages != MAP_FAILED);
    ASSERT_EQ_INT(fflush(stdout), 0);
    int saved = dup(STDOUT_FILENO), null = open("/dev/null", O_WRONLY);
    ASSERT_TRUE(saved >= 0 && null >= 0 && dup2(null, STDOUT_FILENO) == STDOUT_FILENO);
    XrtIoResult whole = xrt_io_write(1, pages, length);
    XrtIoSpan spans[] = {{"", 0}, {pages, length - 1}, {pages, 1}, {pages, length}};
    XrtIoResult gathered = xrt_io_write_spans(1, spans, 4);
    (void)dup2(saved, STDOUT_FILENO);
    close(saved);
    close(null);
    (void)munmap(pages, length);
    ASSERT_FALSE(whole.failed || whole.broken_pipe);
    ASSERT_EQ_UINT(whole.code, 0);
    ASSERT_FALSE(gathered.failed || gathered.broken_pipe);
    ASSERT_EQ_UINT(gathered.code, 0);
}
#endif

TEST_MAIN_BEGIN()

RUN_TEST_SUITE("Native output - gathered write resumption");
RUN_TEST(spans_every_write_size);
RUN_TEST(spans_skip_reports_first_unwritten_span);
RUN_TEST(spans_all_empty);
#ifndef XR_OS_WINDOWS
RUN_TEST(output_longer_than_one_write);
#endif

TEST_MAIN_END()
