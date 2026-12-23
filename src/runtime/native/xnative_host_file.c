/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_file.c - One hosted file owner behind the class reference
 */
#include "xnative_host_file.h"
#include "xray_native_entries.h"
#include "xnative_backing_types.h"
#include "xnative_blocking.h"
#include "xnative_execution.h"
#include "xnative_host_io.h"
#include "xnative_status.h"
#include "xnative_managed.h"
#include "base/xchecks.h"
#include "shared/xnative_declaration.h"
#include <stdalign.h>

typedef struct XrtHostFile {
    XrtManagedHeader header;
    XrOsFileOwner owner;
    /* One-based borrowed stream. No descriptor ownership or finalizer debt. */
    uint8_t standard;
} XrtHostFile;

static XrOsIoStatus host_file_close_owned(XrtHostFile *file, bool *closed) {
    if (file->standard) {
        file->standard = 0;
        *closed = true;
        return XR_OS_IO_OK;
    }
    bool registered = file->owner.state != NULL;
    XrOsIoStatus status = xr_os_io_file_close_sync(&file->owner, closed);
    if (registered && !file->owner.state) xrt_billing_finalizer_unregister(file->header.ops->billing);
    return status;
}

static void host_file_drop(XrtManagedHeader *value, void *context) {
    (void)context;
    XrtHostFile *file = (XrtHostFile *)value;
    bool closed;
    (void)host_file_close_owned(file, &closed);
    XR_CHECK(!file->owner.state, "final release must retire the private file handle");
}

XR_FUNC XrtManagedStatus xrt_host_file_bind(XrtBillingOwner *billing, XrtManagedLease identity,
    XrtManagedOps **empty) {
    XrtRuntimeTypePlan *physical = NULL;
    XrtRuntimeTypeSpec spec = {.fixed_size=sizeof(XrtHostFile),.alignment=alignof(XrtHostFile),
        .capacity_offset=SIZE_MAX,.drop_payload=host_file_drop,.code=identity};
    XrtManagedStatus status = xrt_runtime_type_plan_new_handle(billing, &spec, &physical);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(billing, physical, empty);
    xrt_runtime_type_plan_drop(physical);
    return status;
}

XR_UNUSED static bool host_file_storage(XrtBoundClass binding) {
    XrtValuePlanSpec spec;
    return binding.ops && xrt_value_plan_view(binding.plan, &spec) == XRT_MANAGED_OK &&
        spec.kind == XRT_VALUE_CLASS && spec.class_storage == XR_NATIVE_DECLARATION_FILE_STORAGE;
}

/* Every operation after the open borrows the File it works on. */
static XrtHostFile *host_file(const XrtManagedHeader *value) {
    XRT_PROVEN(xrt_class_backing_storage(value, XR_NATIVE_DECLARATION_FILE_STORAGE), "a file operation takes a File");
    return (XrtHostFile *)value;
}

/* A request that the host withdrew reads as an ordinary refusal. Any other
 * failure here ends the program. */
static void host_file_settle(XrtManagedStatus managed, XrOsIoStatus host, uint32_t source_id) {
    if (managed != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), managed, source_id);
    if (host != XR_OS_IO_OK && !xrt_host_io_withdrawn(host))
        xrt_fatal_status(xrt_exec_current(), xrt_host_io_failure(host), source_id);
}

/* A wait for a peer, such as a read from an empty pipe or the open of a FIFO
 * nobody writes, may never end: the processor goes to other tasks at once
 * instead of after the monitor's period. */
static void host_file_begin(void *context, XrOsBlockingWait wait) {
    XrtBlockingCall *call = context;
    call->policy = wait == XR_OS_WAIT_PEER ? XRT_BLOCKING_PEER : XRT_BLOCKING_MAY;
    xrt_blocking_enter(call);
}

static XrOsBlockingObserver host_file_observer(XrtBlockingCall *call) {
    return (XrOsBlockingObserver){.context=call,.begin=host_file_begin,.end=xrt_blocking_leave};
}

XR_FUNC XrtManagedStatus xrt_host_file_standard(XrtBoundClass binding, int64_t stream, XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty && host_file_storage(binding), "a standard stream has an empty File destination");
    /* The stream number is a scalar input, not a property of the binding. */
    if (stream < 0 || stream > 2) return XRT_MANAGED_ARGUMENT;
    XrtManagedPending pending = {0};
    XrtManagedStatus status = xrt_managed_prepare(binding.ops, sizeof(XrtHostFile), &pending);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(xrt_class_backing_matches(pending.value, binding.plan), "the File binding prepares a File");
    ((XrtHostFile *)pending.value)->standard = (uint8_t)(stream + 1);
    status = xrt_managed_commit(&pending, empty);
    xrt_managed_abort(&pending);
    return status;
}

XR_FUNC XrtHostFileOpen xrt_host_file_open(XrtBoundClass binding, const XrOsIoPolicy *policy,
    const XrtStringBacking *text, XrOsFileAction action, bool append, uint32_t source_id, XrtManagedHeader **empty) {
    XRT_PROVEN(text && empty && !*empty && host_file_storage(binding), "a file opens through the File binding");
    if (!xrt_host_io_begin(text->bytes, text->length)) return (XrtHostFileOpen){0};
    XrtManagedPending pending = {0};
    XrtHostFileOpen result = {.managed=xrt_managed_prepare(binding.ops, sizeof(XrtHostFile), &pending)};
    if (result.managed != XRT_MANAGED_OK) return result;
    XRT_PROVEN(xrt_class_backing_matches(pending.value, binding.plan), "the File binding prepares a File");
    XrtHostFile *file = (XrtHostFile *)pending.value;
    XrOsPathSpan path = {text->bytes, text->length};
    XrtBlockingCall call = {
        .operation=action == XR_OS_FILE_OPEN_READ ? "__fileOpen" : "__fileOpenWrite",.source_id=source_id};
    const XrOsBlockingObserver observer = host_file_observer(&call);
    result.host = xr_os_io_file_open_observed(policy,path,action,append,&file->owner,&result.opened,&observer);
    if (file->owner.state) xrt_billing_finalizer_register(file->header.ops->billing);
    if (result.host == XR_OS_IO_OK && result.opened) result.managed = xrt_managed_commit(&pending, empty);
    xrt_managed_abort(&pending);
    result.opened = *empty != NULL;
    return result;
}

XR_FUNC XrtHostFileRead xrt_host_file_read(const XrtManagedHeader *value, const XrtBackingTypes *types,
    int64_t max_bytes, uint32_t source_id, XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty && types && types->arrays[XRT_BACKING_ARRAY_U8],
        "a read has an empty byte Array destination");
    XrtHostFile *file = host_file(value);
    /* Keep the historical byte Array extent and finish all allocation before
     * the provider can advance this file's position. */
    xr_io_refuse(!file->standard && !file->owner.state ? XR_IO_FILE_CLOSED :
        max_bytes < 0 || max_bytes > INT32_MAX ? XR_IO_INVALID_ARGUMENT :
        max_bytes && (file->standard ? file->standard != 1 : !xr_os_io_file_readable_sync(&file->owner)) ?
        XR_IO_NOT_READABLE : XR_IO_DONE);
    if (xr_io_refusal() != XR_IO_DONE) return (XrtHostFileRead){0};
    if ((uint64_t)max_bytes > SIZE_MAX - sizeof(XrtArrayBacking))
        return (XrtHostFileRead){.managed=XRT_MANAGED_OVERFLOW};
    size_t capacity = (size_t)max_bytes;
    XrtManagedPending pending = {0};
    XrtHostFileRead result = {.managed=xrt_managed_prepare(types->arrays[XRT_BACKING_ARRAY_U8],
        sizeof(XrtArrayBacking) + capacity, &pending)};
    if (result.managed != XRT_MANAGED_OK) return result;
    XrtArrayBacking *array = (XrtArrayBacking *)pending.value;
    XRT_PROVEN(xrt_backing_array_matches(pending.value, XRT_BACKING_ARRAY_U8) && array->capacity == capacity,
        "the byte Array type prepares a byte Array of the requested capacity");
    size_t received = 0;
    XrtBlockingCall call = {.operation="__fileRead",.source_id=source_id};
    const XrOsBlockingObserver observer = host_file_observer(&call);
    result.host = file->standard ?
        xr_os_io_stream_read_observed(file->standard - 1,array->elements,capacity,&received,&observer) :
        xr_os_io_file_read_observed(&file->owner,array->elements,capacity,&received,&observer);
    if (result.host == XR_OS_IO_OK) {
        XR_CHECK(received <= capacity, "read must fit the actual pending byte Array");
        array->length = received;
        result.managed = xrt_managed_commit(&pending, empty);
        result.present = result.managed == XRT_MANAGED_OK;
    } else if (result.host == XR_OS_IO_IO) {
        result.host = XR_OS_IO_OK;
    }
    xrt_managed_abort(&pending);
    return result;
}

static XrtManagedHeader *host_file_opened(XrtBoundClass made, const XrtStringBacking *path,
    XrOsFileAction action, bool append, uint32_t source_id) {
    const XrtHostValues values = xrt_host_values(source_id);
    XrtManagedHeader *file = NULL;
    const XrtHostFileOpen opened = xrt_host_file_open(made, &values.policy, path, action, append, source_id, &file);
    host_file_settle(opened.managed, opened.host, source_id);
    return file;
}
XRAY_API XrtManagedHeader *xrt_io_file_open(XrtBoundClass made, const XrtStringBacking *path, uint32_t source_id) {
    return host_file_opened(made, path, XR_OS_FILE_OPEN_READ, false, source_id);
}
XRAY_API XrtManagedHeader *xrt_io_file_open_write(XrtBoundClass made, const XrtStringBacking *path, bool append,
    uint32_t source_id) {
    return host_file_opened(made, path, XR_OS_FILE_OPEN_WRITE, append, source_id);
}
XRAY_API XrtManagedHeader *xrt_io_file_standard(XrtBoundClass made, int64_t stream, uint32_t source_id) {
    XrtManagedHeader *file = NULL;
    host_file_settle(xrt_host_file_standard(made, stream, &file), XR_OS_IO_OK, source_id);
    return file;
}

XRAY_API XrtManagedHeader *xrt_io_file_read(const XrtManagedHeader *value, int64_t max_bytes, uint32_t source_id) {
    XrtManagedHeader *bytes = NULL;
    const XrtHostFileRead read = xrt_host_file_read(value, xrt_host_values(source_id).types, max_bytes, source_id, &bytes);
    host_file_settle(read.managed, read.host, source_id);
    return bytes;
}

XRAY_API bool xrt_io_file_close(const XrtManagedHeader *value, uint32_t source_id) {
    (void)source_id;
    bool closed = false;
    xr_io_refuse(XR_IO_DONE);
    XrOsIoStatus status = host_file_close_owned(host_file(value), &closed);
    /* A File belongs to one task and its operations finish before the next
     * begins, so close never finds one in progress. */
    XRT_PROVEN(status != XR_OS_IO_BAD_ARGUMENT, "close finds no operation in progress on its File");
    return status == XR_OS_IO_OK && closed;
}

XRAY_API bool xrt_io_file_flush(const XrtManagedHeader *value, uint32_t source_id) {
    const XrtHostFile *file = host_file(value);
    if (!file->standard) {
        xr_io_refuse(file->owner.state ? XR_IO_DONE : XR_IO_FILE_CLOSED);
        return file->owner.state != NULL;
    }
    xr_io_refuse(XR_IO_DONE);
    XrtBlockingCall call = {.operation="__fileFlush",.source_id=source_id};
    const XrOsBlockingObserver observer = host_file_observer(&call);
    const XrOsIoStatus status = xr_os_io_stream_flush_observed(file->standard - 1,&observer);
    if (status == XR_OS_IO_IO) return false;
    host_file_settle(XRT_MANAGED_OK, status, source_id);
    return status == XR_OS_IO_OK;
}

/* One transfer. A refusal answers -1, a short transfer the bytes it moved. */
static int64_t host_file_write(const XrtManagedHeader *value, const void *bytes, size_t length, int64_t offset,
    uint32_t source_id) {
    XrtHostFile *file = host_file(value);
    xr_io_refuse(!file->standard && !file->owner.state ? XR_IO_FILE_CLOSED :
        offset < 0 ? XR_IO_INVALID_ARGUMENT : XR_IO_DONE);
    if (xr_io_refusal() != XR_IO_DONE) return -1;
    if ((uint64_t)offset >= length) return 0;

    const uint8_t *rest = (const uint8_t *)bytes + (size_t)offset;
    length -= (size_t)offset;
    size_t written = 0;
    XrtBlockingCall call = {.operation="__fileWrite",.source_id=source_id};
    const XrOsBlockingObserver observer = host_file_observer(&call);
    XrOsIoStatus status = file->standard ?
        xr_os_io_stream_write_observed(file->standard - 1,rest,length,&written,&observer) :
        xr_os_io_file_write_observed(&file->owner,rest,length,&written,&observer);
    if (status == XR_OS_IO_IO) return -1;
    if (status == XR_OS_IO_OK && (written > length || written > INT64_MAX)) status = XR_OS_IO_OVERFLOW;
    host_file_settle(XRT_MANAGED_OK, status, source_id);
    return status == XR_OS_IO_OK ? (int64_t)written : -1;
}
XRAY_API int64_t xrt_io_file_write(const XrtManagedHeader *file, const XrtManagedHeader *data, int64_t offset,
    uint32_t source_id) {
    XRT_PROVEN(xrt_backing_array_matches(data, XRT_BACKING_ARRAY_U8), "a file write takes a byte Array");
    const XrtArrayBacking *array = (const XrtArrayBacking *)data;
    return host_file_write(file, array->elements, array->length, offset, source_id);
}
XRAY_API int64_t xrt_io_file_write_string(const XrtManagedHeader *file, const XrtStringBacking *data, int64_t offset,
    uint32_t source_id) {
    XRT_PROVEN(data && xrt_backing_string_matches(&data->managed), "a file write takes a String");
    return host_file_write(file, data->bytes, data->length, offset, source_id);
}
/* The whole text goes out, in as many transfers as the stream needs. */
XRAY_API bool xrt_io_write_standard(const XrtStringBacking *text, bool error, uint32_t source_id) {
    XrtBlockingCall call = {.operation="__writeStandard",.source_id=source_id};
    const XrOsBlockingObserver observer = host_file_observer(&call);
    for (size_t done = 0; done < text->length;) {
        size_t written = 0;
        const XrOsIoStatus status = xr_os_io_stream_write_observed(error ? 2 : 1,
            (const uint8_t *)text->bytes + done, text->length - done, &written, &observer);
        if (status == XR_OS_IO_IO) return false;
        host_file_settle(XRT_MANAGED_OK, status, source_id);
        if (status != XR_OS_IO_OK || !written) return false;
        done += written;
    }
    return true;
}
