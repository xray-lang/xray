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
typedef struct XrOsFileOperation {
    void *state;
    bool busy;
} XrOsFileOperation;
typedef struct XrOsFileQuery {
    void *context;
    bool (*current)(void *);
} XrOsFileQuery;
typedef enum XrOsFileAction {
    XR_OS_FILE_OPEN_READ,
    XR_OS_FILE_OPEN_WRITE,
    XR_OS_FILE_READ,
    XR_OS_FILE_WRITE,
    XR_OS_FILE_FLUSH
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
typedef struct XrOsFileRequest {
    XrOsFileAction action;
    const char *path;
    size_t path_length;
    bool append;
    int standard_stream;
    const uint8_t *bytes;
    size_t length;
} XrOsFileRequest;
/* Count always retains actual transferred bytes, including a typed failure.
 * OK/success accepts a nonempty partial transfer even if CRT ferror is set;
 * zero-byte ordinary failure is OK/false, while EOF is OK/true with count zero.
 * Typed cancellation/resource failures take precedence and never request replay. */
typedef struct XrOsFileProgress {
    bool terminal, success;
    XrOsIoStatus status;
    size_t count;
    uint32_t native_error;
    const uint8_t *bytes;
} XrOsFileProgress;

/* Synchronous opens publish an address-stable owner only after a
 * successful open. The path is borrowed and the allocation policy outlives
 * the owner. A refusal publishes opened=false and no owner, and
 * xr_io_refusal names its reason; a directory is refused as IS_DIRECTORY on
 * every host. */
XR_FUNC XrOsIoStatus xr_os_io_file_open_read_sync(const XrOsIoPolicy *memory,
    XrOsPathSpan path, XrOsFileOwner *owner, bool *opened);
XR_FUNC XrOsIoStatus xr_os_io_file_open_write_sync(const XrOsIoPolicy *memory,
    XrOsPathSpan path, bool append, XrOsFileOwner *owner, bool *opened);
/* Only OPEN_READ and OPEN_WRITE are supported. A non-null observer requires
 * both callbacks. They bracket the native open after its allocation and path
 * conversion, and before ownership publication and cleanup. */
XR_FUNC XrOsIoStatus xr_os_io_file_open_observed(const XrOsIoPolicy *memory,
    XrOsPathSpan path, XrOsFileAction action, bool append, XrOsFileOwner *owner, bool *opened,
    const XrOsBlockingObserver *observer);
/* Checks positive-length read authority without allocating or entering the OS. */
XR_FUNC bool xr_os_io_file_readable_sync(const XrOsFileOwner *owner);
/* Performs one read at the owner's current position. Short reads return the
 * actual initialized prefix. EOF and a zero-capacity request on an open owner
 * return OK with count zero. Positive reads on write owners return IO. Count
 * is published only on OK. The provider borrows the buffer until return. */
XR_FUNC XrOsIoStatus xr_os_io_file_read_sync(XrOsFileOwner *owner, uint8_t *bytes,
    size_t capacity, size_t *received);
/* The observer brackets only the native transfer. Zero-length requests and
 * requests rejected before any OS call do not invoke it. */
XR_FUNC XrOsIoStatus xr_os_io_file_read_observed(XrOsFileOwner *owner, uint8_t *bytes,
    size_t capacity, size_t *received, const XrOsBlockingObserver *observer);
/* Writes once at the owner's current position, or appends on an append owner.
 * The span is borrowed until return. OK reports actual progress, including a
 * short write. A zero-length span needs no transfer. Positive writes on read
 * owners return IO. Errors preserve written. */
XR_FUNC XrOsIoStatus xr_os_io_file_write_sync(XrOsFileOwner *owner, const uint8_t *bytes,
    size_t length, size_t *written);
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

/* Owners and operations are zero-initialized, address-stable and externally
 * serialized. Copies acquire no ownership. Memory policy/context outlive every
 * owner and operation. Queries are borrowed synchronously by begin only; no
 * worker invokes an allocator callback or retains a query, guest value or frame.
 * Failed begin can retain cleanup duties. A cancellation already observed by
 * begin remains its result; a subsequent cancellation-request failure is
 * reported by the next poll/operation_close without releasing the operation.
 * Outputs change only on OK.
 * Unix entry points return UNSUPPORTED without altering owners or outputs. */
XR_FUNC XrOsIoStatus xr_os_io_file_open_begin(const XrOsIoPolicy *memory,
                                              const XrOsFileQuery *query,
                                              const XrOsFileRequest *request, XrOsFileOwner *owner,
                                              XrOsFileOperation *operation);
/* An owned operation requires owner and standard_stream==-1. A borrowed stream
 * requires owner==NULL and stream 0/1/2, and uses the caller's actual CRT FILE.
 * A pending opener cannot be used by file_begin; poll must first observe its
 * real terminal result. operation_close also acquires an unpublished open
 * handle before releasing that operation, so late cancellation retains ownership.
 * Path and write spans are borrowed only during begin. Write input is
 * snapshotted before thread creation. Read bytes remain owned by the operation
 * until operation_close succeeds. A zero-byte operation does not read or write
 * the OS. */
XR_FUNC XrOsIoStatus xr_os_io_file_begin(const XrOsIoPolicy *memory, const XrOsFileQuery *query,
                                         const XrOsFileRequest *request, XrOsFileOwner *owner,
                                         XrOsFileOperation *operation);
XR_FUNC XrOsIoStatus xr_os_io_file_poll(XrOsFileOperation *operation, XrOsFileProgress *output);
XR_FUNC XrOsIoStatus xr_os_io_file_cancel(XrOsFileOperation *operation);
/* Pending close only requests cancellation and returns OK/false. Release
 * happens after actual thread termination; every failed close retains its
 * exact handle stage for another close-only attempt. Cancellation does not
 * promise rollback of bytes already consumed or written. */
XR_FUNC XrOsIoStatus xr_os_io_file_operation_close(XrOsFileOperation *operation, bool *closed);
/* Active operations return OK/false without closing the file. A successful
 * native close clears ownership; failure preserves it. Borrowed streams are
 * never closed here. Owned flush has no durable-storage guarantee. */
XR_FUNC XrOsIoStatus xr_os_io_file_close(XrOsFileOwner *owner, bool *closed);
#endif  // XR_OS_FILE_OWNED_H
