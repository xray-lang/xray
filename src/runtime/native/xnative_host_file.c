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
    XrtManagedStatus status = xrt_runtime_type_plan_new(billing, &spec, &physical);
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
    call->policy = wait == XR_OS_WAIT_PEER ? XRT_BLOCKING_EAGER : XRT_BLOCKING_MAY;
    xrt_blocking_enter(call);
}

static XrOsBlockingObserver host_file_observer(XrtBlockingCall *call) {
    return (XrOsBlockingObserver){.context=call,.begin=host_file_begin,.end=xrt_blocking_leave};
}

XR_FUNC XrtManagedStatus xrt_host_file_standard(XrtHostFileTarget target, XrtBoundClass binding,
    int64_t stream) {
    if (stream < 0 || stream > 2 || !host_file_storage(binding)) return XRT_MANAGED_ARGUMENT;
    XrtManagedHeader *pending = NULL;
    XrtManagedStatus status = xrt_managed_slot_prepare(target.frame, target.slot, binding.ops,
        sizeof(XrtHostFile), &pending);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_class_backing_matches(pending, binding.plan)) status = XRT_MANAGED_ARGUMENT;
    else {
        ((XrtHostFile *)pending)->standard = (uint8_t)(stream + 1);
        status = xrt_managed_slot_commit(target.frame, target.slot);
    }
    if (status != XRT_MANAGED_OK)
        XR_CHECK(xrt_managed_slot_abort(target.frame, target.slot) == XRT_MANAGED_OK,
            "standard stream owns only its unpublished wrapper");
    return status;
}

static XrtHostFileOpen host_file_open(XrtHostFileTarget target, XrtBoundClass binding,
    const XrOsIoPolicy *policy, const XrtStringBacking *text, XrOsFileAction action, bool append) {
    if (!text || !host_file_storage(binding)) return (XrtHostFileOpen){.managed=XRT_MANAGED_ARGUMENT};
    XrtManagedHeader *pending = NULL;
    XrtHostFileOpen result = {.managed=xrt_managed_slot_prepare(
        target.frame, target.slot, binding.ops, sizeof(XrtHostFile), &pending)};
    if (result.managed != XRT_MANAGED_OK) return result;
    if (!xrt_class_backing_matches(pending, binding.plan)) {
        XR_CHECK(xrt_managed_slot_abort(target.frame, target.slot) == XRT_MANAGED_OK,
            "file open owns its unpublished backing");
        return (XrtHostFileOpen){.managed=XRT_MANAGED_ARGUMENT};
    }
    XrtHostFile *file = (XrtHostFile *)pending;
    XrOsPathSpan path = {text->bytes, text->length};
    XrtBlockingCall call = {
        .operation=action == XR_OS_FILE_OPEN_READ ? "__fileOpen" : "__fileOpenWrite",.source_id=target.source_id};
    const XrOsBlockingObserver observer = host_file_observer(&call);
    result.host = xr_os_io_file_open_observed(policy,path,action,append,&file->owner,&result.opened,&observer);
    if (file->owner.state) xrt_billing_finalizer_register(file->header.ops->billing);
    if (result.host == XR_OS_IO_OK && result.opened)
        result.managed = xrt_managed_slot_commit(target.frame, target.slot);
    if (result.managed != XRT_MANAGED_OK || !result.opened) {
        XrtManagedStatus aborted = xrt_managed_slot_abort(target.frame, target.slot);
        if (result.managed == XRT_MANAGED_OK && result.host == XR_OS_IO_OK) result.managed = aborted;
    }
    return result;
}

XR_FUNC XrtHostFileOpen xrt_host_file_open_read(XrtHostFileTarget target, XrtBoundClass binding,
    const XrOsIoPolicy *policy, const XrtStringBacking *text) {
    return host_file_open(target, binding, policy, text, XR_OS_FILE_OPEN_READ, false);
}

XR_FUNC XrtHostFileOpen xrt_host_file_open_write(XrtHostFileTarget target, XrtBoundClass binding,
    const XrOsIoPolicy *policy, const XrtStringBacking *text, bool append) {
    return host_file_open(target, binding, policy, text, XR_OS_FILE_OPEN_WRITE, append);
}

XR_FUNC XrtHostFileRead xrt_host_file_read(XrtHostFileTarget target, XrtBoundClass binding,
    const XrtManagedHeader *value, const XrtBackingTypes *types, int64_t max_bytes) {
    if (!types || !types->arrays[XRT_BACKING_ARRAY_U8] || !host_file_storage(binding) ||
        !xrt_class_backing_matches(value, binding.plan))
        return (XrtHostFileRead){.managed=XRT_MANAGED_ARGUMENT};
    XrtHostFile *file = (XrtHostFile *)value;
    /* Keep the historical byte Array extent and finish all allocation before
     * the provider can advance this file's position. */
    if (max_bytes < 0 || max_bytes > INT32_MAX || (!file->standard && !file->owner.state) ||
        (max_bytes && (file->standard ? file->standard != 1 : !xr_os_io_file_readable_sync(&file->owner))))
        return (XrtHostFileRead){0};
    if ((uint64_t)max_bytes > SIZE_MAX - sizeof(XrtArrayBacking))
        return (XrtHostFileRead){.managed=XRT_MANAGED_OVERFLOW};
    size_t capacity = (size_t)max_bytes;
    XrtManagedHeader *pending = NULL;
    XrtHostFileRead result = {.managed=xrt_managed_slot_prepare(target.frame, target.slot,
        types->arrays[XRT_BACKING_ARRAY_U8], sizeof(XrtArrayBacking) + capacity, &pending)};
    if (result.managed != XRT_MANAGED_OK) return result;
    XrtArrayBacking *array = (XrtArrayBacking *)pending;
    if (!xrt_backing_array_matches(pending, XRT_BACKING_ARRAY_U8) || array->capacity != capacity) {
        result.managed = XRT_MANAGED_ARGUMENT;
    } else {
        size_t received = 0;
        XrtBlockingCall call = {.operation="__fileRead",.source_id=target.source_id};
        const XrOsBlockingObserver observer = host_file_observer(&call);
        result.host = file->standard ?
            xr_os_io_stream_read_observed(file->standard - 1,array->elements,capacity,&received,&observer) :
            xr_os_io_file_read_observed(&file->owner,array->elements,capacity,&received,&observer);
        if (result.host == XR_OS_IO_OK) {
            XR_CHECK(received <= capacity, "read must fit the actual pending byte Array");
            array->length = received;
            result.managed = xrt_managed_slot_commit(target.frame, target.slot);
            result.present = result.managed == XRT_MANAGED_OK;
        } else if (result.host == XR_OS_IO_IO) {
            result.host = XR_OS_IO_OK;
        }
    }
    if (!result.present)
        XR_CHECK(xrt_managed_slot_abort(target.frame, target.slot) == XRT_MANAGED_OK,
            "file read owns the pending byte Array");
    return result;
}

XR_FUNC XrtManagedStatus xrt_host_file_close(XrtBoundClass binding, const XrtManagedHeader *value, bool *closed) {
    if (!closed || !host_file_storage(binding) || !xrt_class_backing_matches(value, binding.plan))
        return XRT_MANAGED_ARGUMENT;
    XrtHostFile *file = (XrtHostFile *)value;
    bool result = false;
    XrOsIoStatus status = host_file_close_owned(file, &result);
    if (status == XR_OS_IO_BAD_ARGUMENT) return XRT_MANAGED_ARGUMENT;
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
        return XR_OS_IO_OK;
    }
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
    if ((!file->standard && !file->owner.state) || input.offset < 0) { *result = -1; return XR_OS_IO_OK; }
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
