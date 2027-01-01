/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_type_layout.h - Physical storage of nominal types on one target
 *
 * KEY CONCEPT:
 *   The type pool knows shapes; only a target gives them sizes and offsets.
 */
#ifndef XXIR_TYPE_LAYOUT_H
#define XXIR_TYPE_LAYOUT_H
#include "xxir.h"
#include "../types/xty_pool.h"

/* Identify a concrete record whose declared alignment cannot hold its fields. */
XR_FUNC XrXirStatus xr_xir_check_record_alignments(const XrXirCompileContext *context,
    const XrXirTypes *types, uint32_t *declaration);
#endif // XXIR_TYPE_LAYOUT_H
