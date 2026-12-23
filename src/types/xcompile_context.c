/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xcompile_context.c - Structural limits of one compilation
 *
 * KEY CONCEPT:
 *   The default bounds nothing; the memory ledger bounds what is allocated.
 */
#include "xcompile_context.h"

XR_FUNC XrXirCompileLimits xr_xir_compile_default_limits(void) {
    return (XrXirCompileLimits){
        .functions=UINT32_MAX,
        .parameters=UINT32_MAX,
        .blocks=UINT32_MAX,
        .instructions=UINT32_MAX,
        .frame_bytes=UINT64_MAX};
}
