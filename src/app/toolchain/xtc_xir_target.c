/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xtc_xir_target.c - Allocation, text copies and first failure of a lease
 */
#include "xtc_xir_sysroot_internal.h"
#include "../../base/xutf8.h"
#include <string.h>

static XrXirTargetStatus target_resource_status(XrCompileResourceStatus status) {
    switch (status) {
    case XR_COMPILE_RESOURCE_OK: return XR_XIR_TARGET_OK;
    case XR_COMPILE_RESOURCE_MEMORY_LIMIT: return XR_XIR_TARGET_MEMORY_LIMIT;
    case XR_COMPILE_RESOURCE_OVERFLOW: return XR_XIR_TARGET_OVERFLOW;
    case XR_COMPILE_RESOURCE_OUT_OF_MEMORY: return XR_XIR_TARGET_OUT_OF_MEMORY;
    default: return XR_XIR_TARGET_INVALID;
    }
}
XR_FUNC bool xtc_xir_target_fail(XtcXirLeaseStorage *storage, XrXirTargetStatus status) {
    if (storage->status == XR_XIR_TARGET_OK) storage->status = status;
    return false;
}
XR_FUNC void *xtc_xir_target_allocate(XtcXirLeaseStorage *storage, size_t bytes) {
    if (storage->status != XR_XIR_TARGET_OK) return NULL;
    if (bytes > SIZE_MAX - sizeof(XtcXirMemory)) {
        xtc_xir_target_fail(storage, XR_XIR_TARGET_OVERFLOW); return NULL;
    }
    void *allocation = NULL;
    XrXirTargetStatus status = target_resource_status(xr_compile_resources_calloc(storage->resources,
        1, sizeof(XtcXirMemory) + bytes, &allocation));
    if (status != XR_XIR_TARGET_OK) { xtc_xir_target_fail(storage, status); return NULL; }
    XtcXirMemory *memory = allocation;
    memory->next = storage->memory; storage->memory = memory;
    return memory + 1;
}
XR_FUNC bool xtc_xir_target_length(XtcXirLeaseStorage *storage, const char *text, size_t *length) {
    if (!text) return xtc_xir_target_fail(storage, XR_XIR_TARGET_INVALID);
    for (size_t i = 0; i < XTC_XIR_TARGET_TEXT_LIMIT; ++i) {
        if (storage->status != XR_XIR_TARGET_OK) return false;
        if (!text[i]) { *length = i; return true; }
    }
    return xtc_xir_target_fail(storage, XR_XIR_TARGET_BUDGET);
}
XR_FUNC char *xtc_xir_target_text(XtcXirLeaseStorage *storage, const char *text) {
    size_t length;
    if (!xtc_xir_target_length(storage, text, &length) || storage->status != XR_XIR_TARGET_OK) return NULL;
    if (!xr_utf8_validate(text, length)) { xtc_xir_target_fail(storage, XR_XIR_TARGET_INVALID); return NULL; }
    char *copy = xtc_xir_target_allocate(storage, length + 1);
    if (copy && storage->status == XR_XIR_TARGET_OK) memcpy(copy, text, length + 1);
    else return NULL;
    return copy;
}
