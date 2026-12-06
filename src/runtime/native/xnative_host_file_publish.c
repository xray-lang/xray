/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_file_publish.c - File opens under the current execution's policy
 */
#include "xnative_host_file.h"
#include "xnative_execution.h"
#include "xnative_host_io.h"
#include "xnative_values.h"

XR_FUNC XrtHostFileOpen xrt_host_file_open_current(XrtBoundClass binding, const XrtStringBacking *text,
    bool write, bool append, uint32_t source_id, XrtManagedHeader **empty) {
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(xrt_value_root_current(source_id), &billing);
    if (status != XRT_MANAGED_OK) return (XrtHostFileOpen){.managed=status};
    XrOsIoPolicy policy = xrt_host_io_policy(billing);
    return write ? xrt_host_file_open_write(binding, &policy, text, append, source_id, empty) :
        xrt_host_file_open_read(binding, &policy, text, source_id, empty);
}
