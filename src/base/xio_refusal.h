/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xio_refusal.h - Why a file request was not done
 *
 * KEY CONCEPT:
 *   Running out of memory, cancellation and misuse stay XrOsIoStatus values.
 *   Every other reason a file request was not done is a refusal: the caller
 *   reports it, and the program goes on.
 */
#ifndef XIO_REFUSAL_H
#define XIO_REFUSAL_H

#include "xdefs.h"
#include <stdint.h>

/* The numbers are shared with the io module, which turns them into its error
 * values and phrases. They name the same cause on every platform. */
typedef enum XrIoRefusal {
    XR_IO_DONE = 0,
    XR_IO_NOT_FOUND = 1,
    XR_IO_PERMISSION_DENIED = 2,
    XR_IO_IS_DIRECTORY = 3,
    XR_IO_NOT_DIRECTORY = 4,
    XR_IO_INVALID_UTF8 = 5,
    XR_IO_ALREADY_EXISTS = 6,
    XR_IO_DIRECTORY_NOT_EMPTY = 7,
    XR_IO_NO_SPACE = 8,
    XR_IO_QUOTA_EXCEEDED = 9,
    XR_IO_TOO_MANY_OPEN_FILES = 10,
    XR_IO_READ_ONLY_FILE_SYSTEM = 11,
    XR_IO_DIFFERENT_FILE_SYSTEMS = 12,
    XR_IO_IN_USE = 13,
    XR_IO_TOO_MANY_LINKS = 14,
    XR_IO_NAME_TOO_LONG = 15,
    XR_IO_BROKEN_PIPE = 16,
    XR_IO_DEVICE_ERROR = 17,
    XR_IO_NUL_IN_PATH = 18,
    XR_IO_INVALID_ARGUMENT = 19,
    XR_IO_FILE_CLOSED = 20,
    XR_IO_NOT_SUPPORTED = 21,
    XR_IO_NOT_READABLE = 22,
    XR_IO_NOT_WRITABLE = 23,
    XR_IO_FILE_TOO_LARGE = 24,
    XR_IO_NOT_A_LINK = 25,
    XR_IO_WITHDRAWN = 26
} XrIoRefusal;

/* Added to the system's own number for a cause with no name above. */
#define XR_IO_SYSTEM_ERROR INT64_C(0x100000000)

/* The last refusal on this thread, like errno. Only a request that reports a
 * refusal sets it; a caller clears it first with XR_IO_DONE and reads it
 * before the next request. */
XR_FUNC void xr_io_refuse(int64_t reason);
XR_FUNC int64_t xr_io_refusal(void);

#endif /* XIO_REFUSAL_H */
