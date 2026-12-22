/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_overflow.c - Reports of a build that checks integer overflow
 *
 * KEY CONCEPT:
 *   A program can overflow at one operator millions of times. The report names
 *   that operator once, so the record of reported positions is process-wide
 *   and a repeated overflow only reads it.
 */
#include "xray_native_overflow.h"
#include "xnative_execution.h"
#include "base/xmalloc.h"
#include "os/os_native_output.h"
#include "shared/xerror_codes.h"
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

/* An entry never moves and is never freed. A panic keeps reading its text. */
typedef struct OverflowSite {
    struct OverflowSite *next;
    uint32_t operation, line, column, end_line, end_column;
    size_t path_length;
    const char *text; /* The complete line, in the same allocation; the path comes first. */
} OverflowSite;

enum { OVERFLOW_BUCKETS = 256, OVERFLOW_DETAIL = 160 };
static _Atomic(OverflowSite *) overflow_sites[OVERFLOW_BUCKETS];

static const OverflowSite *overflow_find(const OverflowSite *from, uint32_t operation, const XrtSourceLocation *at) {
    for (; from; from = from->next)
        if (from->operation == operation && from->line == at->line && from->column == at->column &&
            from->end_line == at->end_line && from->end_column == at->end_column &&
            from->path_length == at->path_length && !memcmp(from->text, at->path, at->path_length)) return from;
    return NULL;
}

static const char *const overflow_types[] = {"i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64"};

static size_t overflow_number(char *out, size_t size, uint32_t type, int64_t value) {
    int written = type == XRT_OVERFLOW_U64 ? snprintf(out, size, "%" PRIu64, (uint64_t)value) :
        snprintf(out, size, "%" PRId64, value);
    XR_CHECK(written > 0 && (size_t)written < size, "a 64-bit number fits its text");
    return (size_t)written;
}

static int64_t overflow_result(int64_t code, int64_t left, int64_t right) {
    uint32_t type = xrt_overflow_type(code);
    uint64_t a = (uint64_t)left, b = (uint64_t)right, bits = a;
    switch (xrt_overflow_operation(code)) {
    case XRT_OVERFLOW_ADD: bits = a + b; break;
    case XRT_OVERFLOW_SUB: case XRT_OVERFLOW_NEGATE: bits = a - b; break;
    case XRT_OVERFLOW_MUL: bits = a * b; break;
    case XRT_OVERFLOW_SHL: bits = a << (b & 63u); break;
    case XRT_OVERFLOW_SHR:
        bits = type < XRT_OVERFLOW_U8 && left < 0 ? ~(~a >> (b & 63u)) : a >> (b & 63u);
        break;
    default: break; /* MIN / -1 and a cast keep the bits. */
    }
    return xrt_overflow_wrap(type, bits);
}

/* "integer overflow (i32): 2147483647 + 1 -> -2147483648", with a line end for a report. */
static size_t overflow_describe(char out[OVERFLOW_DETAIL], int64_t code, int64_t left, int64_t right) {
    static const char *const symbols[] = {"+", "-", "*", "/", "<<", ">>", "as", "-"};
    uint32_t operation = xrt_overflow_operation(code), type = xrt_overflow_type(code);
    bool cast = operation == XRT_OVERFLOW_CAST;
    bool shift = operation == XRT_OVERFLOW_SHL || operation == XRT_OVERFLOW_SHR;
    const char *end = code & XRT_OVERFLOW_PANIC ? "" : "\n";
    char first[24], second[24], result[24];
    overflow_number(first, sizeof(first), cast ? xrt_overflow_other(code) : type, left);
    overflow_number(second, sizeof(second), shift ? xrt_overflow_other(code) : type, right);
    overflow_number(result, sizeof(result), type, overflow_result(code, left, right));
    int written = operation == XRT_OVERFLOW_NEGATE ?
        snprintf(out, OVERFLOW_DETAIL, "integer overflow (%s): -(%s) -> %s%s", overflow_types[type], second, result, end) :
        snprintf(out, OVERFLOW_DETAIL, "integer overflow (%s): %s %s %s -> %s%s", overflow_types[type], first,
            symbols[operation], cast ? overflow_types[type] : second, result, end);
    XR_CHECK(written > 0 && written < OVERFLOW_DETAIL, "an overflow report fits its line");
    return (size_t)written;
}

static OverflowSite *overflow_site(int64_t code, int64_t left, int64_t right, const XrtSourceLocation *at) {
    char detail[OVERFLOW_DETAIL], position[32] = "";
    size_t length = overflow_describe(detail, code, left, right);
    int written = at->path_length ?
        snprintf(position, sizeof(position), ":%" PRIu32 ":%" PRIu32 ": ", at->line, at->column) : 0;
    XR_CHECK(written >= 0 && (size_t)written < sizeof(position), "a source position fits its text");
    OverflowSite *site = xr_malloc(sizeof(*site) + at->path_length + (size_t)written + length + 1);
    if (!site) return NULL;
    char *text = (char *)(site + 1);
    *site = (OverflowSite){.operation = xrt_overflow_operation(code), .line = at->line, .column = at->column,
        .end_line = at->end_line, .end_column = at->end_column, .path_length = at->path_length, .text = text};
    if (at->path_length) memcpy(text, at->path, at->path_length);
    memcpy(text + at->path_length, position, (size_t)written);
    memcpy(text + at->path_length + (size_t)written, detail, length + 1);
    return site;
}

XRAY_API void xrt_overflow_report(int64_t code, int64_t left, int64_t right, uint32_t source_id) {
    static const XrtSourceLocation unknown = {.path = ""};
    const XrtSourceLocation *at = xrt_execution_location(source_id);
    if (!at) at = &unknown;
    bool panics = (code & XRT_OVERFLOW_PANIC) != 0;
    _Atomic(OverflowSite *) *bucket =
        &overflow_sites[(at->line * 31u + at->column * 7u + at->end_column) % OVERFLOW_BUCKETS];
    OverflowSite *head = atomic_load_explicit(bucket, memory_order_acquire), *site = NULL;
    do {
        if (!panics && overflow_find(head, xrt_overflow_operation(code), at)) {
            xr_free(site);
            return;
        }
        if (!site) site = overflow_site(code, left, right, at);
        if (!site) break;
        site->next = head;
    } while (!atomic_compare_exchange_weak_explicit(bucket, &head, site,
        memory_order_release, memory_order_acquire));
    if (panics) xrt_fatal_static(xrt_exec_current(), XR_ERR_OVERFLOW, site ? site->text : NULL, source_id);
    if (!site) return;
    /* One write keeps the line whole beside other threads' lines. */
    (void)xrt_io_write(2, site->text, strlen(site->text));
}
