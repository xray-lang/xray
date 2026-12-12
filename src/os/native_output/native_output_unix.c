/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * native_output_unix.c - POSIX output with local SIGPIPE containment
 *
 * KEY CONCEPT:
 *   Block SIGPIPE only on the calling thread and consume only a newly raised
 *   pending pipe signal before restoring the original mask.
 */
#include "os/os_native_output.h"
#include "os/unix/xpipe_guard.inc.h"
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/uio.h>
#include <unistd.h>

static XrtIoResult io_error(int code) {
    return (XrtIoResult){true, code == EPIPE,
        code ? XRT_IO_ERRNO : XRT_IO_NONE, (uint32_t)code};
}

static XrtIoResult pipe_end(XrOsPipeGuard *guard, XrtIoResult result) {
    int code = xr_os_pipe_guard_end(guard, result.broken_pipe);
    return code && !result.failed ? io_error(code) : result;
}

/* Darwin sends a write's SIGPIPE to any thread that leaves it unblocked, so
 * per-call blocking cannot contain it once the program has a second thread.
 * Children reset the disposition before exec. */
XR_FUNCDEF void xrt_io_standalone_begin(void) {
    struct sigaction ignore;
    memset(&ignore, 0, sizeof(ignore));
    ignore.sa_handler = SIG_IGN;
    sigemptyset(&ignore.sa_mask);
    (void)sigaction(SIGPIPE, &ignore, NULL);
}

XR_FUNCDEF XrtIoResult xrt_io_flush_stdout(void) {
    XrOsPipeGuard guard;
    int code = xr_os_pipe_guard_begin(&guard);
    if (code) return io_error(code);
    errno = 0;
    XrtIoResult result = fflush(stdout) == 0 ? (XrtIoResult){0} : io_error(errno);
    return pipe_end(&guard, result);
}

XR_FUNCDEF XrtIoResult xrt_io_write(unsigned stream, const char *bytes, size_t length) {
    XrOsPipeGuard guard;
    int code = xr_os_pipe_guard_begin(&guard);
    if (code) return io_error(code);
    XrtIoResult result = {0};
    while (length) {
        ssize_t written = write(stream == 1 ? STDOUT_FILENO : STDERR_FILENO, bytes, length);
        if (written < 0) {
            if (errno == EINTR) continue;
            result = io_error(errno);
            break;
        }
        if (!written) { result = io_error(0); break; }
        bytes += (size_t)written;
        length -= (size_t)written;
    }
    return pipe_end(&guard, result);
}

enum { IO_SPAN_BATCH = 64 };

XR_FUNCDEF XrtIoResult xrt_io_write_spans(unsigned stream, XrtIoSpan *spans, size_t count) {
    XrOsPipeGuard guard;
    int code = xr_os_pipe_guard_begin(&guard);
    if (code) return io_error(code);
    XrtIoResult result = {0};
    size_t at = xrt_io_spans_skip(spans, count, 0);
    while (at < count) {
        struct iovec vectors[IO_SPAN_BATCH];
        size_t batch = count - at < IO_SPAN_BATCH ? count - at : IO_SPAN_BATCH;
        for (size_t i = 0; i < batch; ++i)
            vectors[i] = (struct iovec){(void *)(uintptr_t)spans[at + i].bytes, spans[at + i].length};
        ssize_t written = writev(stream == 1 ? STDOUT_FILENO : STDERR_FILENO, vectors, (int)batch);
        if (written < 0) {
            if (errno == EINTR) continue;
            result = io_error(errno);
            break;
        }
        /* The first span of every batch has bytes left, so no progress is a failure. */
        if (!written) { result = io_error(0); break; }
        at += xrt_io_spans_skip(spans + at, count - at, (size_t)written);
    }
    return pipe_end(&guard, result);
}
