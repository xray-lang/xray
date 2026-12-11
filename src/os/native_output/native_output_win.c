/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * native_output_win.c - Raw Windows output without CRT newline translation
 *
 * KEY CONCEPT:
 *   WriteFile preserves LF bytes and captures its own Win32 error domain.
 */
#include "os/os_native_output.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static bool broken_pipe(DWORD code) {
    return code == ERROR_BROKEN_PIPE || code == ERROR_NO_DATA ||
        code == ERROR_PIPE_NOT_CONNECTED;
}

/* Windows has no SIGPIPE: a write to a closed pipe already fails. */
XR_FUNCDEF void xrt_io_standalone_begin(void) {}

XR_FUNCDEF XrtIoResult xrt_io_flush_stdout(void) {
    // UCRT maps a broken-pipe flush to EINVAL, so preserve its original code.
    (void)_set_doserrno(0);
    errno = 0;
    if (fflush(stdout) == 0) return (XrtIoResult){0};
    int code = errno;
    unsigned long windows_code = 0;
    if (_get_doserrno(&windows_code) == 0 && windows_code)
        return (XrtIoResult){true, broken_pipe(windows_code), XRT_IO_WINDOWS, windows_code};
    return (XrtIoResult){true, code == EPIPE,
        code ? XRT_IO_ERRNO : XRT_IO_NONE, (uint32_t)code};
}

XR_FUNCDEF XrtIoResult xrt_io_write(unsigned stream, const char *bytes, size_t length) {
    HANDLE handle = GetStdHandle(stream == 1 ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE);
    while (length) {
        DWORD written = 0;
        DWORD amount = length > MAXDWORD ? MAXDWORD : (DWORD)length;
        if (!WriteFile(handle, bytes, amount, &written, NULL)) {
            DWORD code = GetLastError();
            return (XrtIoResult){true, broken_pipe(code), XRT_IO_WINDOWS, code};
        }
        if (!written) return (XrtIoResult){true, false, XRT_IO_NONE, 0};
        bytes += written;
        length -= written;
    }
    return (XrtIoResult){0};
}

/* One WriteFile per buffer keeps a short line in a single write. */
XR_FUNCDEF XrtIoResult xrt_io_write_spans(unsigned stream, XrtIoSpan *spans, size_t count) {
    char buffer[4096];
    size_t used = 0;
    for (size_t i = 0; i < count; ++i) {
        const XrtIoSpan span = spans[i];
        if (!span.length) continue;
        if (span.length > sizeof buffer - used) {
            if (used) {
                XrtIoResult result = xrt_io_write(stream, buffer, used);
                if (result.failed) return result;
                used = 0;
            }
            if (span.length > sizeof buffer) {
                XrtIoResult result = xrt_io_write(stream, span.bytes, span.length);
                if (result.failed) return result;
                continue;
            }
        }
        memcpy(buffer + used, span.bytes, span.length);
        used += span.length;
    }
    return used ? xrt_io_write(stream, buffer, used) : (XrtIoResult){0};
}
