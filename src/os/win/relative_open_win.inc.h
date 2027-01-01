/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * relative_open_win.inc.h - Names relative to an open directory
 *
 * KEY CONCEPT:
 *   Win32 opens whole paths only. Every program has ntdll loaded, and its
 *   addresses are looked up so that a built program links no further library.
 */
#ifndef XR_OS_RELATIVE_OPEN_WIN_INTERNAL_H
#define XR_OS_RELATIVE_OPEN_WIN_INTERNAL_H
#include "../../base/xdefs.h"
#include <stdbool.h>
#include <string.h>
#include <windows.h>
#include <winternl.h>

typedef NTSTATUS (NTAPI *RelativeCreate)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES,
    PIO_STATUS_BLOCK, PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
typedef ULONG (NTAPI *RelativeError)(NTSTATUS);
typedef struct RelativeOpenApi {
    RelativeCreate create;
    RelativeError error;
} RelativeOpenApi;

static inline bool relative_open_api(RelativeOpenApi *api) {
    HMODULE module = GetModuleHandleW(L"ntdll.dll");
    if (!module) return false;
    FARPROC create = GetProcAddress(module, "NtCreateFile"), error = GetProcAddress(module, "RtlNtStatusToDosError");
    _Static_assert(sizeof(create) == sizeof(api->create), "Windows function address size");
    _Static_assert(sizeof(error) == sizeof(api->error), "Windows function address size");
    memcpy(&api->create, &create, sizeof(create));
    memcpy(&api->error, &error, sizeof(error));
    return api->create && api->error;
}
#endif
