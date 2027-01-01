/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * os_file_owned.h - Owned files and borrowed CRT streams with cancellable workers
 */
#ifndef XR_OS_FILE_OWNED_H
#define XR_OS_FILE_OWNED_H
#include "os_file_mutation.h"
#include <stdbool.h>

typedef struct XrOsFileOwner {
    void *state;
    bool busy;
} XrOsFileOwner;
typedef enum XrOsFileAction {
    XR_OS_FILE_OPEN_READ,
    XR_OS_FILE_OPEN_WRITE
} XrOsFileAction;
/* What a potentially blocking native call waits for. A peer wait is on a
 * stream that is not ready, or a FIFO with no other end yet: it lasts until
 * another program acts, possibly forever. A storage wait lasts only as long
 * as the device takes. The kind is a hint read just before the call. */
typedef enum XrOsBlockingWait {
    XR_OS_WAIT_STORAGE,
    XR_OS_WAIT_PEER
} XrOsBlockingWait;
/* A synchronous observer brackets a potentially blocking native call on the
 * calling thread. It must return normally from both callbacks. Its context is
 * borrowed for the call and is never stored in the resulting owner. */
typedef struct XrOsBlockingObserver {
    void *context;
    void (*begin)(void *, XrOsBlockingWait);
    void (*end)(void *);
} XrOsBlockingObserver;
/* Only OPEN_READ and OPEN_WRITE are supported. A non-null observer requires
 * both callbacks. They bracket the native open after its allocation and path
 * conversion, and before ownership publication and cleanup. */
XR_FUNC XrOsIoStatus xr_os_io_file_open_observed(const XrOsIoPolicy *memory,
    XrOsPathSpan path, XrOsFileAction action, bool append, XrOsFileOwner *owner, bool *opened,
    const XrOsBlockingObserver *observer);
/* Checks positive-length read authority without allocating or entering the OS. */
XR_FUNC bool xr_os_io_file_readable_sync(const XrOsFileOwner *owner);
/* The observer brackets only the native transfer. Zero-length requests and
 * requests rejected before any OS call do not invoke it. */
XR_FUNC XrOsIoStatus xr_os_io_file_read_observed(XrOsFileOwner *owner, uint8_t *bytes,
    size_t capacity, size_t *received, const XrOsBlockingObserver *observer);
XR_FUNC XrOsIoStatus xr_os_io_file_write_observed(XrOsFileOwner *owner, const uint8_t *bytes,
    size_t length, size_t *written, const XrOsBlockingObserver *observer);
/* Standard stream numbers borrow process stdin (0), stdout (1), stderr (2).
 * One synchronous raw transfer preserves bytes, including CRLF and NUL, and
 * follows the observed count/error rules above. Zero lengths need no access.
 * A wrapper never closes, redirects, reconfigures or owns a process stream.
 * As for native print, hosts keep standard descriptors (Win32 standard
 * handles on Windows) aligned with the CRT, drain prior buffered output and
 * avoid competing buffered input. Flush drains CRT output, never stdin. */
XR_FUNC XrOsIoStatus xr_os_io_stream_read_observed(int stream, uint8_t *bytes,
    size_t capacity, size_t *received, const XrOsBlockingObserver *observer);
XR_FUNC XrOsIoStatus xr_os_io_stream_write_observed(int stream, const uint8_t *bytes,
    size_t length, size_t *written, const XrOsBlockingObserver *observer);
XR_FUNC XrOsIoStatus xr_os_io_stream_flush_observed(int stream, const XrOsBlockingObserver *observer);

/* Retires a synchronous owner when the OS consumes its handle. Windows close
 * failures retain a live handle for another close-only attempt. Unix close
 * errors can consume the descriptor and must never replay close. */
XR_FUNC XrOsIoStatus xr_os_io_file_close_sync(XrOsFileOwner *owner, bool *closed);

#endif  // XR_OS_FILE_OWNED_H
