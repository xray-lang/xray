/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * os_native_output.h - Unbuffered standalone output with captured failures
 *
 * KEY CONCEPT:
 *   A result captures the error before another operation can overwrite it.
 */
#ifndef OS_NATIVE_OUTPUT_H
#define OS_NATIVE_OUTPUT_H
#include "base/xdefs.h"

typedef enum XrtIoDomain { XRT_IO_NONE, XRT_IO_ERRNO, XRT_IO_WINDOWS } XrtIoDomain;
typedef struct XrtIoResult {
    bool failed, broken_pipe;
    XrtIoDomain domain;
    uint32_t code;
} XrtIoResult;

/* A standalone program owns its process, so a write to a closed pipe fails with
 * EPIPE on every thread instead of raising SIGPIPE. Embedded runtimes leave the
 * host's signal handling alone and rely on the per-call containment. */
XR_FUNC void xrt_io_standalone_begin(void);
XR_FUNC XrtIoResult xrt_io_flush_stdout(void);
XR_FUNC XrtIoResult xrt_io_write(unsigned stream, const char *bytes, size_t length);

/* One contiguous run of bytes in a gathered write. */
typedef struct XrtIoSpan {
    const char *bytes;
    size_t length;
} XrtIoSpan;

/* Drops `written` bytes from the front of spans, including every empty span
 * they reach, and returns the index of the first span with bytes left; that
 * span is narrowed to its unwritten tail. */
static inline size_t xrt_io_spans_skip(XrtIoSpan *spans, size_t count, size_t written) {
    size_t at = 0;
    while (at < count && written >= spans[at].length) written -= spans[at++].length;
    if (at < count) {
        spans[at].bytes += written;
        spans[at].length -= written;
    }
    return at;
}

/* Writes the spans in order. POSIX hosts gather up to 64 spans into each
 * writev; Windows copies spans into one 4 KiB buffer per WriteFile, and
 * writes a longer span on its own. Partial writes resume where they stopped.
 * The spans are consumed in place. */
XR_FUNC XrtIoResult xrt_io_write_spans(unsigned stream, XrtIoSpan *spans, size_t count);
#endif // OS_NATIVE_OUTPUT_H
