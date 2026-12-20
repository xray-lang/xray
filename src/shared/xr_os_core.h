/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_os_core.h - Host function behind the os.__getpid provider declaration.
 */

#ifndef XRAY_SHARED_XR_OS_CORE_H
#define XRAY_SHARED_XR_OS_CORE_H

#include "../base/xplatform.h"
#include <stdint.h>

#ifdef XR_OS_WINDOWS
#include <process.h>
#else
#include <unistd.h>
#endif

static inline int64_t xr_os_core_getpid(void) {
#ifdef XR_OS_WINDOWS
    return (int64_t) _getpid();
#else
    return (int64_t) getpid();
#endif
}

#endif /* XRAY_SHARED_XR_OS_CORE_H */
