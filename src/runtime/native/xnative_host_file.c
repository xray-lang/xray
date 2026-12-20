/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_file.c - One hosted file owner behind the class reference
 */
#include "xnative_host_file.h"
#include "xnative_backing_types.h"
#include "xnative_blocking.h"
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

static bool host_file_storage(XrtBoundClass binding) {
    XrtValuePlanSpec spec;
    return binding.ops && xrt_value_plan_view(binding.plan, &spec) == XRT_MANAGED_OK &&
        spec.kind == XRT_VALUE_CLASS && spec.class_storage == XR_NATIVE_DECLARATION_FILE_STORAGE;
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

static XrtHostFileOpen host_file_open(XrtBoundClass binding, const XrOsIoPolicy *policy,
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

XR_FUNC XrtHostFileOpen xrt_host_file_open_read(XrtBoundClass binding, const XrOsIoPolicy *policy,
    const XrtStringBacking *text, uint32_t source_id, XrtManagedHeader **empty) {
    return host_file_open(binding, policy, text, XR_OS_FILE_OPEN_READ, false, source_id, empty);
}

XR_FUNC XrtHostFileOpen xrt_host_file_open_write(XrtBoundClass binding, const XrOsIoPolicy *policy,
    const XrtStringBacking *text, bool append, uint32_t source_id, XrtManagedHeader **empty) {
    return host_file_open(binding, policy, text, XR_OS_FILE_OPEN_WRITE, append, source_id, empty);
}

XR_FUNC XrtHostFileRead xrt_host_file_read(XrtBoundClass binding, const XrtManagedHeader *value,
    const XrtBackingTypes *types, int64_t max_bytes, uint32_t source_id, XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty && types && types->arrays[XRT_BACKING_ARRAY_U8] && host_file_storage(binding) &&
        xrt_class_backing_matches(value, binding.plan), "a read takes a File into an empty byte Array output");
    XrtHostFile *file = (XrtHostFile *)value;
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

XR_FUNC XrtManagedStatus xrt_host_file_close(XrtBoundClass binding, const XrtManagedHeader *value, bool *closed) {
    XRT_PROVEN(closed && host_file_storage(binding) && xrt_class_backing_matches(value, binding.plan),
        "close takes a File");
    XrtHostFile *file = (XrtHostFile *)value;
    bool result = false;
    xr_io_refuse(XR_IO_DONE);
    XrOsIoStatus status = host_file_close_owned(file, &result);
    /* A File belongs to one task and its operations finish before the next
     * begins, so close never finds one in progress. */
    XRT_PROVEN(status != XR_OS_IO_BAD_ARGUMENT, "close finds no operation in progress on its File");
    *closed = status == XR_OS_IO_OK && result;
    return XRT_MANAGED_OK;
}

XR_FUNC XrOsIoStatus xrt_host_file_flush(XrtBoundClass binding, const XrtManagedHeader *value,
    bool *flushed, uint32_t source_id) {
    if (!flushed || !host_file_storage(binding) || !xrt_class_backing_matches(value, binding.plan))
        return XR_OS_IO_BAD_ARGUMENT;
    const XrtHostFile *file = (const XrtHostFile *)value;
    if (!file->standard) {
        *flushed = file->owner.state != NULL;
        xr_io_refuse(*flushed ? XR_IO_DONE : XR_IO_FILE_CLOSED);
        return XR_OS_IO_OK;
    }
    xr_io_refuse(XR_IO_DONE);
    XrtBlockingCall call = {.operation="__fileFlush",.source_id=source_id};
    const XrOsBlockingObserver observer = host_file_observer(&call);
    XrOsIoStatus status = xr_os_io_stream_flush_observed(file->standard - 1,&observer);
    if (status != XR_OS_IO_OK && status != XR_OS_IO_IO) return status;
    *flushed = status == XR_OS_IO_OK;
    return XR_OS_IO_OK;
}

XR_FUNC XrOsIoStatus xrt_host_file_write(XrtBoundClass binding, XrNativeHostShape shape,
    XrtHostFileWriteInput input, int64_t *result, uint32_t source_id) {
    if (!result || !host_file_storage(binding) || !xrt_class_backing_matches(input.file, binding.plan))
        return XR_OS_IO_BAD_ARGUMENT;
    const uint8_t *bytes;
    size_t length;
    if (shape == XR_NATIVE_HOST_FILE_WRITE_BYTES && xrt_backing_array_matches(input.data, XRT_BACKING_ARRAY_U8)) {
        const XrtArrayBacking *array = (const XrtArrayBacking *)input.data;
        if (array->length > array->capacity) return XR_OS_IO_BAD_ARGUMENT;
        bytes = array->elements;
        length = array->length;
    } else if (shape == XR_NATIVE_HOST_FILE_WRITE_STRING && xrt_backing_string_matches(input.data)) {
        const XrtStringBacking *string = (const XrtStringBacking *)input.data;
        bytes = (const uint8_t *)string->bytes;
        length = string->length;
    } else {
        return XR_OS_IO_BAD_ARGUMENT;
    }
    XrtHostFile *file = (XrtHostFile *)input.file;
    xr_io_refuse(!file->standard && !file->owner.state ? XR_IO_FILE_CLOSED :
        input.offset < 0 ? XR_IO_INVALID_ARGUMENT : XR_IO_DONE);
    if (xr_io_refusal() != XR_IO_DONE) { *result = -1; return XR_OS_IO_OK; }
    if ((uint64_t)input.offset >= length) { *result = 0; return XR_OS_IO_OK; }

    size_t start = (size_t)input.offset;
    size_t written = 0;
    XrtBlockingCall call = {.operation=shape == XR_NATIVE_HOST_FILE_WRITE_BYTES ? "__fileWrite" : "__fileWriteStr",
        .source_id=source_id};
    const XrOsBlockingObserver observer = host_file_observer(&call);
    XrOsIoStatus status = file->standard ?
        xr_os_io_stream_write_observed(file->standard - 1,bytes+start,length-start,&written,&observer) :
        xr_os_io_file_write_observed(&file->owner,bytes+start,length-start,&written,&observer);
    if (status == XR_OS_IO_IO) { *result = -1; return XR_OS_IO_OK; }
    if (status != XR_OS_IO_OK) return status;
    if (written > length - start || written > INT64_MAX) return XR_OS_IO_OVERFLOW;
    *result = (int64_t)written;
    return XR_OS_IO_OK;
}
