/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_local_errors.h - Reachability through business error selectors
 */
#ifndef XXIR_LOCAL_ERRORS_H
#define XXIR_LOCAL_ERRORS_H

#include "xxir.h"

/* Run the same local error analysis on an already admitted function. Each
 * output byte says whether the corresponding Checked block can be entered. */
XR_FUNC XrXirStatus xir_compile_local_error_reachability(const XrXirCompileContext *context,
    const XrXirModule *module,uint32_t function,uint8_t *reachable,uint32_t count);

#endif
