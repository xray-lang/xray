/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * file_owned_win.c - Stable file owners and isolated synchronous I/O workers
 */
#include "../os_file_owned.h"
#include "../file_metadata_path.inc.h"
#include "../../base/xwindows_utf8.h"
#include <errno.h>
#include <process.h>
#include <stdatomic.h>
#include <stdio.h>

typedef struct OwnedFileState OwnedFileState;
typedef struct OwnedFileOp {
    XrOsFileOperation *anchor;
    struct OwnedFileOp *next;
    OwnedFileState *file;
    XrOsIoPolicy memory;
    XrOsFileAction action;
    HANDLE thread, duplicate, opened;
    FILE *stream;
    wchar_t *path;
    uint8_t *buffer;
    DWORD requested;
    bool append, terminal;
    _Atomic(bool) cancelled, complete;
    XrOsFileProgress result;
    XrOsIoStatus cancellation_error;
} OwnedFileOp;
struct OwnedFileState {
    XrOsFileOwner *anchor;
    XrOsIoPolicy memory;
    HANDLE handle;
    XrOsFileAction action;
    bool opening, synchronous;
    /* The handle's file type, for the blocking hint of a synchronous read. */
    DWORD type;
    OwnedFileOp *operations;
};
typedef struct OwnedFileConversion {
    const XrOsIoPolicy *memory;
    const XrOsFileQuery *query;
} OwnedFileConversion;

static XrOsIoStatus owned_file_error(DWORD error) {
    if (error == ERROR_NOT_ENOUGH_MEMORY || error == ERROR_OUTOFMEMORY)
        return XR_OS_IO_OUT_OF_MEMORY;
    if (error == ERROR_NOT_ENOUGH_QUOTA || error == ERROR_MAX_THRDS_REACHED)
        return XR_OS_IO_MEMORY_LIMIT;
    if (error == ERROR_ARITHMETIC_OVERFLOW)
        return XR_OS_IO_OVERFLOW;
    if (error == ERROR_OPERATION_ABORTED)
        return XR_OS_IO_CANCELLED;
    return XR_OS_IO_IO;
}
static bool owned_file_memory_valid(const XrOsIoPolicy *memory) {
    return memory && memory->context && memory->alloc && memory->free;
}
static bool owned_file_current(const XrOsFileQuery *query) {
    return !query || query->current(query->context);
}
static OwnedFileState *owned_file_state(const XrOsFileOwner *owner) {
    OwnedFileState *state = owner ? owner->state : NULL;
    return state && state->anchor == owner ? state : NULL;
}
static OwnedFileState *owned_file_sync_state(const XrOsFileOwner *owner) {
    OwnedFileState *file = owned_file_state(owner);
    return file && !owner->busy && file->synchronous && !file->opening && !file->operations &&
        file->handle && file->handle != INVALID_HANDLE_VALUE &&
        (file->action == XR_OS_FILE_OPEN_READ || file->action == XR_OS_FILE_OPEN_WRITE) ? file : NULL;
}
static OwnedFileOp *owned_file_operation(XrOsFileOperation *operation) {
    OwnedFileOp *op = operation ? operation->state : NULL;
    return op && op->anchor == operation ? op : NULL;
}
static XrOsIoStatus owned_file_allocate(const XrOsIoPolicy *memory, size_t size, size_t alignment,
                                        void **output) {
    void *block = NULL;
    XrOsIoStatus status = memory->alloc(memory->context, size, &block);
    if (status != XR_OS_IO_OK) {
        if (block)
            memory->free(memory->context, block);
        return status;
    }
    if (!block)
        return XR_OS_IO_BAD_ARGUMENT;
    if ((uintptr_t) block % alignment) {
        memory->free(memory->context, block);
        return XR_OS_IO_BAD_ARGUMENT;
    }
    memset(block, 0, size);
    *output = block;
    return XR_OS_IO_OK;
}
static XrOsIoStatus owned_file_conversion_allocate(void *context, size_t size, void **output) {
    OwnedFileConversion *conversion = context;
    return conversion->memory->alloc(conversion->memory->context, size, output);
}
static void owned_file_conversion_free(void *context, void *block) {
    OwnedFileConversion *conversion = context;
    conversion->memory->free(conversion->memory->context, block);
}
static bool owned_file_conversion_current(void *context) {
    return owned_file_current(((OwnedFileConversion *) context)->query);
}
static XrOsIoStatus owned_file_path(const XrOsIoPolicy *memory, const XrOsFileQuery *query,
                                    const XrOsFileRequest *request, wchar_t **output,
                                    bool *refused) {
    OwnedFileConversion conversion = {memory, query};
    XrOsIoPolicy policy = {&conversion, owned_file_conversion_allocate, owned_file_conversion_free};
    char *text = NULL;
    XrOsIoStatus status = metadata_path_owned(&policy, request->path, request->path_length,
                                              owned_file_conversion_current, &text);
    if (status == XR_OS_IO_OK && request->path_length > (size_t) 32767 * 3)
        xr_win_path_refuse(refused, XR_IO_NAME_TOO_LONG);
    if (status == XR_OS_IO_OK && !*refused) {
        status = xr_win_utf8_path_owned_classified(&policy, text, output, refused);
        if (*refused)
            status = XR_OS_IO_OK;
    }
    if (text)
        memory->free(memory->context, text);
    if (status == XR_OS_IO_OK && !owned_file_current(query))
        status = XR_OS_IO_CANCELLED;
    return status;
}
static void owned_file_result_error(XrOsFileProgress *result, DWORD error, bool opening) {
    result->native_error = error;
    if (error == ERROR_NOT_ENOUGH_MEMORY || error == ERROR_OUTOFMEMORY ||
        error == ERROR_NOT_ENOUGH_QUOTA || error == ERROR_MAX_THRDS_REACHED ||
        error == ERROR_ARITHMETIC_OVERFLOW || error == ERROR_OPERATION_ABORTED ||
        error == ERROR_INVALID_HANDLE)
        result->status = owned_file_error(error);
    else if (opening && !xr_win_path_error_refused(error) && error != ERROR_CANT_ACCESS_FILE)
        result->status = owned_file_error(error);
    else
        result->status = XR_OS_IO_OK;
}

static XrOsFileProgress owned_file_handle_result(BOOL okay, DWORD count, DWORD error, bool reading) {
    XrOsFileProgress result = {.count=count};
    if (okay || (reading && (error == ERROR_HANDLE_EOF || error == ERROR_BROKEN_PIPE))) {
        result.success = true;
    } else {
        owned_file_result_error(&result, error, false);
        result.success = result.status == XR_OS_IO_OK && count != 0;
    }
    return result;
}

static HANDLE owned_file_open(const wchar_t *path, XrOsFileAction action, bool append) {
    DWORD access = action == XR_OS_FILE_OPEN_READ ? GENERIC_READ : (append ? FILE_APPEND_DATA : GENERIC_WRITE);
    DWORD creation = action == XR_OS_FILE_OPEN_READ ? OPEN_EXISTING : (append ? OPEN_ALWAYS : CREATE_ALWAYS);
    return CreateFileW(path, access, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
        creation, FILE_ATTRIBUTE_NORMAL, NULL);
}
static DWORD owned_file_transfer_length(size_t length) {
    return length > MAXDWORD ? MAXDWORD : (DWORD)length;
}
static XrOsIoStatus owned_file_refused(int64_t reason) {
    xr_io_refuse(reason);
    return XR_OS_IO_IO;
}
static XrOsIoStatus owned_file_transfer_error(DWORD error) {
    XrOsIoStatus status = io_windows_refused(error);
    return status == XR_OS_IO_OK ? XR_OS_IO_IO : status;
}
/* Windows reports a directory as access denied. */
static XrOsIoStatus owned_file_open_refused(const wchar_t *path, DWORD error) {
    DWORD attributes = error == ERROR_ACCESS_DENIED ? GetFileAttributesW(path) : INVALID_FILE_ATTRIBUTES;
    if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY))
        return io_windows_refused(error);
    xr_io_refuse(XR_IO_IS_DIRECTORY);
    return XR_OS_IO_OK;
}

/* A console read waits for input. A pipe read waits for a peer unless bytes
 * are already there. Opening a pipe never waits: a busy pipe refuses. */
static XrOsBlockingWait owned_file_read_wait(HANDLE handle, DWORD type) {
    if (type == FILE_TYPE_CHAR) return XR_OS_WAIT_PEER;
    if (type != FILE_TYPE_PIPE) return XR_OS_WAIT_STORAGE;
    DWORD available = 0;
    return PeekNamedPipe(handle, NULL, 0, NULL, &available, NULL) && available ?
        XR_OS_WAIT_STORAGE : XR_OS_WAIT_PEER;
}

XR_FUNC XrOsIoStatus xr_os_io_file_open_observed(const XrOsIoPolicy *memory, XrOsPathSpan path,
    XrOsFileAction action, bool append, XrOsFileOwner *owner, bool *opened,
    const XrOsBlockingObserver *observer) {
    if (!owned_file_memory_valid(memory) || !path.text || !owner || owner->state || owner->busy || !opened ||
        (action != XR_OS_FILE_OPEN_READ && action != XR_OS_FILE_OPEN_WRITE) ||
        (observer && (!observer->begin || !observer->end)))
        return XR_OS_IO_BAD_ARGUMENT;
    owner->busy = true;
    XrOsFileRequest request = {.path=path.text,.path_length=path.length};
    wchar_t *wide = NULL;
    bool refused = false;
    XrOsIoStatus status = owned_file_path(memory, NULL, &request, &wide, &refused);
    OwnedFileState *file = NULL;
    if (status == XR_OS_IO_OK && !refused)
        status = owned_file_allocate(memory, sizeof(*file), _Alignof(OwnedFileState), (void **)&file);
    if (file) {
        if (observer) observer->begin(observer->context, XR_OS_WAIT_STORAGE);
        HANDLE handle = owned_file_open(wide, action, append);
        DWORD error = handle == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
        if (observer) observer->end(observer->context);
        if (handle != INVALID_HANDLE_VALUE) {
            file->anchor = owner;
            file->memory = *memory;
            file->handle = handle;
            file->action = action;
            file->synchronous = true;
            file->type = GetFileType(handle);
            owner->state = file;
        } else {
            status = owned_file_open_refused(wide, error);
            memory->free(memory->context, file);
        }
    }
    if (wide) memory->free(memory->context, wide);
    owner->busy = false;
    if (status == XR_OS_IO_OK) *opened = owner->state != NULL;
    return status;
}

XR_FUNC XrOsIoStatus xr_os_io_file_open_read_sync(const XrOsIoPolicy *memory,
    XrOsPathSpan path, XrOsFileOwner *owner, bool *opened) {
    return xr_os_io_file_open_observed(memory, path, XR_OS_FILE_OPEN_READ, false, owner, opened, NULL);
}

XR_FUNC XrOsIoStatus xr_os_io_file_open_write_sync(const XrOsIoPolicy *memory,
    XrOsPathSpan path, bool append, XrOsFileOwner *owner, bool *opened) {
    return xr_os_io_file_open_observed(memory, path, XR_OS_FILE_OPEN_WRITE, append, owner, opened, NULL);
}

XR_FUNC bool xr_os_io_file_readable_sync(const XrOsFileOwner *owner) {
    const OwnedFileState *file = owned_file_sync_state(owner);
    return file && file->action == XR_OS_FILE_OPEN_READ;
}

XR_FUNC XrOsIoStatus xr_os_io_file_read_observed(XrOsFileOwner *owner, uint8_t *bytes,
    size_t capacity, size_t *received, const XrOsBlockingObserver *observer) {
    const OwnedFileState *file = owned_file_sync_state(owner);
    if (!file || !received || (capacity && !bytes) ||
        (observer && (!observer->begin || !observer->end))) return XR_OS_IO_BAD_ARGUMENT;
    if (!capacity) { *received = 0; return XR_OS_IO_OK; }
    if (file->action != XR_OS_FILE_OPEN_READ) return owned_file_refused(XR_IO_NOT_READABLE);

    HANDLE handle = file->handle;
    DWORD requested = owned_file_transfer_length(capacity);
    DWORD count = 0;
    owner->busy = true;
    if (observer) observer->begin(observer->context, owned_file_read_wait(handle, file->type));
    BOOL okay = ReadFile(handle, bytes, requested, &count, NULL);
    DWORD error = okay ? ERROR_SUCCESS : GetLastError();
    if (observer) observer->end(observer->context);
    owner->busy = false;
    XrOsFileProgress result = owned_file_handle_result(okay, count, error, true);
    if (!result.success) return owned_file_transfer_error(error);
    *received = result.count;
    return XR_OS_IO_OK;
}

XR_FUNC XrOsIoStatus xr_os_io_file_read_sync(XrOsFileOwner *owner, uint8_t *bytes,
    size_t capacity, size_t *received) {
    return xr_os_io_file_read_observed(owner, bytes, capacity, received, NULL);
}

XR_FUNC XrOsIoStatus xr_os_io_file_write_observed(XrOsFileOwner *owner, const uint8_t *bytes,
    size_t length, size_t *written, const XrOsBlockingObserver *observer) {
    OwnedFileState *file = owned_file_sync_state(owner);
    if (!file || !written || (length && !bytes) ||
        (observer && (!observer->begin || !observer->end))) return XR_OS_IO_BAD_ARGUMENT;
    if (!length) { *written = 0; return XR_OS_IO_OK; }
    if (file->action != XR_OS_FILE_OPEN_WRITE) return owned_file_refused(XR_IO_NOT_WRITABLE);

    HANDLE handle = file->handle;
    DWORD requested = owned_file_transfer_length(length);
    DWORD count = 0;
    owner->busy = true;
    if (observer) observer->begin(observer->context, XR_OS_WAIT_STORAGE);
    BOOL okay = WriteFile(handle, bytes, requested, &count, NULL);
    DWORD error = okay ? ERROR_SUCCESS : GetLastError();
    if (observer) observer->end(observer->context);
    owner->busy = false;
    if (!okay) {
        XrOsIoStatus status = owned_file_transfer_error(error);
        if (status != XR_OS_IO_IO || !count) return status;
    }
    *written = count;
    return XR_OS_IO_OK;
}

XR_FUNC XrOsIoStatus xr_os_io_file_write_sync(XrOsFileOwner *owner, const uint8_t *bytes,
    size_t length, size_t *written) {
    return xr_os_io_file_write_observed(owner, bytes, length, written, NULL);
}

/* Borrow the same Win32 handles as native print. CRT text-mode input
 * would fold CRLF and stop at Ctrl-Z, and fread can wait for a full buffer. */
static XrOsIoStatus standard_stream_transfer(int stream, uint8_t *input, const uint8_t *output,
    size_t length, size_t *actual, const XrOsBlockingObserver *observer) {
    HANDLE handle = GetStdHandle(stream == 0 ? STD_INPUT_HANDLE :
        stream == 1 ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE);
    if (!handle || handle == INVALID_HANDLE_VALUE) return owned_file_refused(XR_IO_FILE_CLOSED);
    DWORD requested = owned_file_transfer_length(length), count = 0;
    /* A write-only pipe cannot be probed with PeekNamedPipe. Use the
     * ordinary observed file-write hint until a wait is established. */
    if (observer) observer->begin(observer->context,
        input ? owned_file_read_wait(handle, GetFileType(handle)) : XR_OS_WAIT_STORAGE);
    BOOL okay = input ? ReadFile(handle, input, requested, &count, NULL) :
        WriteFile(handle, output, requested, &count, NULL);
    DWORD error = okay ? ERROR_SUCCESS : GetLastError();
    if (observer) observer->end(observer->context);
    XrOsFileProgress result = owned_file_handle_result(okay, count, error, input != NULL);
    if (!result.success) return owned_file_transfer_error(error);
    *actual = result.count;
    return XR_OS_IO_OK;
}

static XrOsIoStatus standard_stream_flush(int stream, const XrOsBlockingObserver *observer) {
    HANDLE handle = GetStdHandle(stream == 1 ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE);
    if (!handle || handle == INVALID_HANDLE_VALUE) return owned_file_refused(XR_IO_FILE_CLOSED);
    if (observer) observer->begin(observer->context, XR_OS_WAIT_STORAGE);
    (void)_set_doserrno(0);
    int result = fflush(stream == 1 ? stdout : stderr);
    unsigned long error = 0;
    if (result) (void)_get_doserrno(&error);
    if (observer) observer->end(observer->context);
    return result ? owned_file_transfer_error(error) : XR_OS_IO_OK;
}

#include "../file_standard.inc.c"

XR_FUNC XrOsIoStatus xr_os_io_file_close_sync(XrOsFileOwner *owner, bool *closed) {
    if (!owner || owner->busy || !closed) return XR_OS_IO_BAD_ARGUMENT;
    if (!owner->state) { *closed = true; return XR_OS_IO_OK; }
    OwnedFileState *file = owned_file_state(owner);
    if (!file || !file->synchronous || file->operations || !file->handle) return XR_OS_IO_BAD_ARGUMENT;
    owner->busy = true;
    DWORD error = CloseHandle(file->handle) ? ERROR_SUCCESS : GetLastError();
    DWORD flags = 0;
    bool retired = error == ERROR_SUCCESS || (error == ERROR_INVALID_HANDLE &&
        !GetHandleInformation(file->handle, &flags) && GetLastError() == ERROR_INVALID_HANDLE);
    if (retired) {
        XrOsIoPolicy memory = file->memory;
        owner->state = NULL;
        memory.free(memory.context, file);
    }
    owner->busy = false;
    if (error == ERROR_SUCCESS) *closed = true;
    return error == ERROR_SUCCESS ? XR_OS_IO_OK : owned_file_transfer_error(error);
}
static void owned_file_stream_io(OwnedFileOp *op) {
    errno = 0;
    SetLastError(ERROR_SUCCESS);
    _set_doserrno(0);
    size_t count = 0;
    bool okay = false;
    if (op->action == XR_OS_FILE_READ) {
        count = fread(op->buffer, 1, op->requested, op->stream);
        okay = !ferror(op->stream);
    } else if (op->action == XR_OS_FILE_WRITE) {
        count = fwrite(op->buffer, 1, op->requested, op->stream);
        okay = !ferror(op->stream);
    } else
        okay = fflush(op->stream) == 0;
    op->result.count = count;
    if (okay) {
        op->result.success = true;
        return;
    }
    unsigned long error = 0;
    if (_get_doserrno(&error) != 0 || !error)
        error = GetLastError();
    owned_file_result_error(&op->result, (DWORD) error, false);
    if (op->result.status == XR_OS_IO_OK && count)
        op->result.success = true;
    /* A cancelled CRT read must not leave its error indicator poisoning the
     * next genuine read from the shared stream. Buffered bytes remain intact. */
    if (op->result.status == XR_OS_IO_CANCELLED)
        clearerr(op->stream);
}
static unsigned __stdcall owned_file_worker(void *context) {
    OwnedFileOp *op = context;
    if (atomic_load_explicit(&op->cancelled, memory_order_acquire))
        op->result.status = XR_OS_IO_CANCELLED;
    else if (op->action == XR_OS_FILE_OPEN_READ || op->action == XR_OS_FILE_OPEN_WRITE) {
        HANDLE handle = owned_file_open(op->path, op->action, op->append);
        if (handle == INVALID_HANDLE_VALUE)
            owned_file_result_error(&op->result, GetLastError(), true);
        else {
            op->opened = handle;
            op->result.success = true;
        }
    } else if (op->stream)
        owned_file_stream_io(op);
    else {
        DWORD count = 0;
        bool reading = op->action == XR_OS_FILE_READ;
        BOOL okay = reading ? ReadFile(op->duplicate, op->buffer, op->requested, &count, NULL)
                            : WriteFile(op->duplicate, op->buffer, op->requested, &count, NULL);
        DWORD error = okay ? ERROR_SUCCESS : GetLastError();
        op->result = owned_file_handle_result(okay, count, error, reading);
    }
    atomic_store_explicit(&op->complete, true, memory_order_release);
    return 0;
}
static XrOsIoStatus owned_file_request_cancel(OwnedFileOp *op) {
    atomic_store_explicit(&op->cancelled, true, memory_order_release);
    if (!op->thread || op->terminal)
        return XR_OS_IO_OK;
    DWORD wait = WaitForSingleObject(op->thread, 0);
    if (wait == WAIT_OBJECT_0)
        return XR_OS_IO_OK;
    if (wait != WAIT_TIMEOUT)
        return XR_OS_IO_IO;
    if (CancelSynchronousIo(op->thread))
        return XR_OS_IO_OK;
    DWORD error = GetLastError();
    return error == ERROR_NOT_FOUND ? XR_OS_IO_OK : owned_file_error(error);
}
static XrOsIoStatus owned_file_probe(OwnedFileOp *op) {
    if (op->cancellation_error != XR_OS_IO_OK) {
        XrOsIoStatus status = op->cancellation_error;
        op->cancellation_error = XR_OS_IO_OK;
        return status;
    }
    if (!op->terminal) {
        if (atomic_load_explicit(&op->cancelled, memory_order_acquire)) {
            XrOsIoStatus status = owned_file_request_cancel(op);
            if (status != XR_OS_IO_OK)
                return status;
        }
        DWORD wait = WaitForSingleObject(op->thread, 0);
        if (wait == WAIT_TIMEOUT)
            return XR_OS_IO_OK;
        if (wait != WAIT_OBJECT_0 || !atomic_load_explicit(&op->complete, memory_order_acquire))
            return XR_OS_IO_IO;
        op->terminal = true;
    }
    /* Only the serialized caller publishes the worker-owned opening result,
     * after both thread termination and the complete release are observed. */
    if (op->file && op->file->opening &&
        (op->action == XR_OS_FILE_OPEN_READ || op->action == XR_OS_FILE_OPEN_WRITE)) {
        if (op->file->handle || (op->result.success && !op->opened))
            return XR_OS_IO_IO;
        op->file->handle = op->opened;
        op->opened = NULL;
        op->file->opening = false;
    }
    return XR_OS_IO_OK;
}
static XrOsIoStatus owned_file_op_new(const XrOsIoPolicy *memory, OwnedFileState *file,
                                      const XrOsFileRequest *request, XrOsFileOperation *operation,
                                      OwnedFileOp **output) {
    OwnedFileOp *op = NULL;
    XrOsIoStatus status =
        owned_file_allocate(memory, sizeof(*op), _Alignof(OwnedFileOp), (void **) &op);
    if (status != XR_OS_IO_OK)
        return status;
    op->anchor = operation;
    op->file = file;
    op->memory = *memory;
    op->action = request->action;
    op->append = request->append;
    op->requested = owned_file_transfer_length(request->length);
    atomic_init(&op->cancelled, false);
    atomic_init(&op->complete, false);
    if (file) {
        op->next = file->operations;
        file->operations = op;
    }
    operation->state = op;
    *output = op;
    return XR_OS_IO_OK;
}
static XrOsIoStatus owned_file_launch(OwnedFileOp *op, const XrOsFileQuery *query,
                                      XrOsIoStatus status) {
    if (status == XR_OS_IO_OK && !owned_file_current(query))
        status = XR_OS_IO_CANCELLED;
    if (status == XR_OS_IO_OK) {
        errno = 0;
        _set_doserrno(0);
        uintptr_t thread = _beginthreadex(NULL, 0, owned_file_worker, op, 0, NULL);
        if (thread)
            op->thread = (HANDLE) thread;
        else {
            int error = errno;
            unsigned long native = 0;
            if (_get_doserrno(&native) == 0 && native)
                status = owned_file_error((DWORD) native);
            else if (error == ENOMEM)
                status = XR_OS_IO_OUT_OF_MEMORY;
            else if (error == EAGAIN || error == EACCES)
                status = XR_OS_IO_MEMORY_LIMIT;
            else
                status = error == EINVAL ? XR_OS_IO_BAD_ARGUMENT : XR_OS_IO_IO;
            op->result.native_error = (uint32_t) native;
        }
    }
    if (!op->thread) {
        op->terminal = true;
        op->result.status = status;
        atomic_store_explicit(&op->complete, true, memory_order_release);
    } else if (!owned_file_current(query)) {
        status = XR_OS_IO_CANCELLED;
        /* The begin result keeps its first cancellation. Poll/close reports
         * a failed cancellation request once before another close-only try. */
        op->cancellation_error = owned_file_request_cancel(op);
    }
    return status;
}
XR_FUNC XrOsIoStatus xr_os_io_file_open_begin(const XrOsIoPolicy *memory,
                                              const XrOsFileQuery *query,
                                              const XrOsFileRequest *request, XrOsFileOwner *owner,
                                              XrOsFileOperation *operation) {
    if (!owned_file_memory_valid(memory) || (query && !query->current) || !request ||
        (request->action != XR_OS_FILE_OPEN_READ && request->action != XR_OS_FILE_OPEN_WRITE) ||
        request->standard_stream != -1 || !request->path || !owner || owner->state || owner->busy ||
        !operation || operation->state || operation->busy)
        return XR_OS_IO_BAD_ARGUMENT;
    owner->busy = operation->busy = true;
    /* Synchronous queries may reenter the API before an allocation exists. */
    if (!owned_file_current(query)) {
        owner->busy = operation->busy = false;
        return XR_OS_IO_CANCELLED;
    }
    OwnedFileState *file = NULL;
    OwnedFileOp *op = NULL;
    XrOsIoStatus status =
        owned_file_allocate(memory, sizeof(*file), _Alignof(OwnedFileState), (void **) &file);
    if (status == XR_OS_IO_OK) {
        file->anchor = owner;
        file->memory = *memory;
        file->opening = true;
        owner->state = file;
        status = owned_file_op_new(memory, file, request, operation, &op);
    }
    if (status == XR_OS_IO_OK) {
        bool refused = false;
        status = owned_file_path(memory, query, request, &op->path, &refused);
        if (status == XR_OS_IO_OK && refused) {
            op->terminal = true;
            atomic_store_explicit(&op->complete, true, memory_order_release);
        } else
            status = owned_file_launch(op, query, status);
    }
    owner->busy = operation->busy = false;
    return status;
}
XR_FUNC XrOsIoStatus xr_os_io_file_begin(const XrOsIoPolicy *memory, const XrOsFileQuery *query,
                                         const XrOsFileRequest *request, XrOsFileOwner *owner,
                                         XrOsFileOperation *operation) {
    OwnedFileState *file = owned_file_state(owner);
    if (!owned_file_memory_valid(memory) || (query && !query->current) || !request ||
        request->action < XR_OS_FILE_READ || request->action > XR_OS_FILE_FLUSH || !operation ||
        operation->state || operation->busy ||
        (owner ? (!file || owner->busy || file->opening || file->synchronous || !file->handle ||
                  request->standard_stream != -1)
               : (request->standard_stream < 0 || request->standard_stream > 2)) ||
        (request->action == XR_OS_FILE_WRITE ? (!request->bytes && request->length)
                                             : request->bytes != NULL))
        return XR_OS_IO_BAD_ARGUMENT;
    if (owner)
        owner->busy = true;
    operation->busy = true;
    if (!owned_file_current(query)) {
        if (owner)
            owner->busy = false;
        operation->busy = false;
        return XR_OS_IO_CANCELLED;
    }
    OwnedFileOp *op = NULL;
    XrOsIoStatus status = owned_file_op_new(memory, file, request, operation, &op);
    if (status == XR_OS_IO_OK) {
        if (!owner)
            op->stream = request->standard_stream == 0
                             ? stdin
                             : (request->standard_stream == 1 ? stdout : stderr);
        if (request->action != XR_OS_FILE_FLUSH && op->requested)
            status = owned_file_allocate(memory, op->requested, _Alignof(uint8_t),
                                         (void **) &op->buffer);
        if (status == XR_OS_IO_OK && request->action == XR_OS_FILE_WRITE) {
            size_t offset = 0;
            while (offset < op->requested) {
                if (!owned_file_current(query)) {
                    status = XR_OS_IO_CANCELLED;
                    break;
                }
                size_t count = op->requested - offset;
                if (count > 65536)
                    count = 65536;
                memcpy(op->buffer + offset, request->bytes + offset, count);
                offset += count;
            }
        }
        bool immediate = (request->action != XR_OS_FILE_FLUSH && !op->requested) ||
                         (request->action == XR_OS_FILE_FLUSH && owner);
        if (status == XR_OS_IO_OK && !owned_file_current(query))
            status = XR_OS_IO_CANCELLED;
        if (status == XR_OS_IO_OK && immediate) {
            op->terminal = true;
            op->result.success = true;
            atomic_store_explicit(&op->complete, true, memory_order_release);
        } else {
            if (status == XR_OS_IO_OK && owner &&
                !DuplicateHandle(GetCurrentProcess(), file->handle, GetCurrentProcess(),
                                 &op->duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS))
                status = owned_file_error(GetLastError());
            status = owned_file_launch(op, query, status);
        }
    }
    if (owner)
        owner->busy = false;
    operation->busy = false;
    return status;
}
XR_FUNC XrOsIoStatus xr_os_io_file_poll(XrOsFileOperation *operation, XrOsFileProgress *output) {
    OwnedFileOp *op = owned_file_operation(operation);
    if (!op || operation->busy || !output)
        return XR_OS_IO_BAD_ARGUMENT;
    operation->busy = true;
    XrOsIoStatus status = owned_file_probe(op);
    if (status == XR_OS_IO_OK) {
        XrOsFileProgress progress = {0};
        progress.terminal = op->terminal;
        if (op->terminal) {
            progress = op->result;
            progress.terminal = true;
            if (op->action == XR_OS_FILE_READ && progress.success)
                progress.bytes = op->buffer;
        }
        *output = progress;
    }
    operation->busy = false;
    return status;
}
XR_FUNC XrOsIoStatus xr_os_io_file_cancel(XrOsFileOperation *operation) {
    OwnedFileOp *op = owned_file_operation(operation);
    if (!op || operation->busy)
        return XR_OS_IO_BAD_ARGUMENT;
    operation->busy = true;
    XrOsIoStatus status = owned_file_request_cancel(op);
    operation->busy = false;
    return status;
}
XR_FUNC XrOsIoStatus xr_os_io_file_operation_close(XrOsFileOperation *operation, bool *closed) {
    if (!operation || operation->busy || !closed)
        return XR_OS_IO_BAD_ARGUMENT;
    if (!operation->state) {
        *closed = true;
        return XR_OS_IO_OK;
    }
    OwnedFileOp *op = owned_file_operation(operation);
    if (!op || (op->file && op->file->anchor->busy))
        return XR_OS_IO_BAD_ARGUMENT;
    operation->busy = true;
    if (op->file)
        op->file->anchor->busy = true;
    XrOsIoStatus status = owned_file_probe(op);
    if (status == XR_OS_IO_OK && !op->terminal) {
        status = owned_file_request_cancel(op);
        if (status == XR_OS_IO_OK)
            *closed = false;
    } else if (status == XR_OS_IO_OK) {
        if (op->thread) {
            if (CloseHandle(op->thread))
                op->thread = NULL;
            else
                status = owned_file_error(GetLastError());
        }
        if (status == XR_OS_IO_OK && op->duplicate) {
            if (CloseHandle(op->duplicate))
                op->duplicate = NULL;
            else
                status = owned_file_error(GetLastError());
        }
        if (status == XR_OS_IO_OK) {
            if (op->file) {
                OwnedFileOp **link = &op->file->operations;
                while (*link && *link != op)
                    link = &(*link)->next;
                if (*link != op)
                    status = XR_OS_IO_BAD_ARGUMENT;
                else {
                    *link = op->next;
                    op->file->anchor->busy = false;
                }
            }
            if (status == XR_OS_IO_OK) {
                XrOsIoPolicy memory = op->memory;
                operation->state = NULL;
                if (op->path)
                    memory.free(memory.context, op->path);
                if (op->buffer)
                    memory.free(memory.context, op->buffer);
                memory.free(memory.context, op);
                *closed = true;
                operation->busy = false;
                return XR_OS_IO_OK;
            }
        }
    }
    if (op->file)
        op->file->anchor->busy = false;
    operation->busy = false;
    return status;
}
XR_FUNC XrOsIoStatus xr_os_io_file_close(XrOsFileOwner *owner, bool *closed) {
    if (!owner || owner->busy || !closed)
        return XR_OS_IO_BAD_ARGUMENT;
    if (!owner->state) {
        *closed = true;
        return XR_OS_IO_OK;
    }
    OwnedFileState *file = owned_file_state(owner);
    if (!file || file->synchronous)
        return XR_OS_IO_BAD_ARGUMENT;
    if (file->operations) {
        *closed = false;
        return XR_OS_IO_OK;
    }
    owner->busy = true;
    XrOsIoStatus status = XR_OS_IO_OK;
    if (file->handle) {
        if (CloseHandle(file->handle))
            file->handle = NULL;
        else
            status = owned_file_error(GetLastError());
    }
    if (status == XR_OS_IO_OK) {
        XrOsIoPolicy memory = file->memory;
        owner->state = NULL;
        memory.free(memory.context, file);
        *closed = true;
    }
    owner->busy = false;
    return status;
}
