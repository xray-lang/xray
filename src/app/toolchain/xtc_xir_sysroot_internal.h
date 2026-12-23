/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xtc_xir_sysroot_internal.h - Private resource and handle ownership
 */
#ifndef XTC_XIR_SYSROOT_INTERNAL_H
#define XTC_XIR_SYSROOT_INTERNAL_H
#include "xtc_xir_target.h"
#include "../../base/xcompile_resources.h"
#include <stdbool.h>
#include <wchar.h>
#define XTC_XIR_TARGET_PATH_LIMIT 32768u
#define XTC_XIR_TARGET_TEXT_LIMIT (1024u * 1024u)

typedef struct XtcXirMemory {
    struct XtcXirMemory *next;
    uint64_t alignment;
} XtcXirMemory;
typedef struct XtcXirLock {
    struct XtcXirLock *next;
    void *handle;
    wchar_t *path;
} XtcXirLock;
/* What one lease owns: its ledger, first failure, allocations and handles. */
typedef struct XtcXirLeaseStorage {
    XrCompileResources *resources;
    XrXirTargetStatus status;
    XtcXirMemory *memory;
    XtcXirLock *locks;
    wchar_t *scratch;
    size_t scratch_length;
} XtcXirLeaseStorage;
XR_FUNC bool xtc_xir_target_fail(XtcXirLeaseStorage *storage, XrXirTargetStatus status);
XR_FUNC void *xtc_xir_target_allocate(XtcXirLeaseStorage *storage, size_t bytes);
XR_FUNC char *xtc_xir_target_text(XtcXirLeaseStorage *storage, const char *text);
XR_FUNC bool xtc_xir_target_length(XtcXirLeaseStorage *storage, const char *text, size_t *length);
#endif // XTC_XIR_SYSROOT_INTERNAL_H
