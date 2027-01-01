/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_scalar_text.c - Text of one scalar value
 *
 * KEY CONCEPT:
 *   Scalar formatting is deterministic and does not depend on the host.
 */
#include "xxir_scalar_text.h"
#include "xxir_float.h"
#include "xxir_rune.h"
#include "../base/xmalloc.h"
#include <stdio.h>

bool xr_xir_scalar_text(const XrXirValue *value, char *scalar, const char **bytes, size_t *length) {
    if (!value || !scalar || !bytes || !length || !xr_xir_value_argument(value, NULL, (XrXirType) value->type)) return false;
    if (value->type == XR_XIR_RUNE) {
        size_t count=xr_xir_rune_utf8(value->payload,scalar);
        if (!count) return false;
        *bytes=scalar; *length=count; return true;
    }
    if (value->type == XR_XIR_BOOL) {
        *bytes = value->payload ? "true" : "false"; *length = value->payload ? 4 : 5; return true;
    }
    uint32_t floating = xr_xir_float_bits((XrXirType) value->type);
    if (floating) {
        *bytes = scalar;
        return xr_xir_float_format(floating, (uint64_t) value->payload, scalar, 32, length);
    }
    if (!xr_xir_type_is_integer((XrXirType) value->type)) return false;
    int count = xr_xir_integer_signed((XrXirType) value->type) ?
        snprintf(scalar, 32, "%lld", (long long) value->payload) :
        snprintf(scalar, 32, "%llu", (unsigned long long) (uint64_t) value->payload);
    if (count <= 0 || count >= 32) return false;
    *bytes = scalar; *length = (size_t) count; return true;
}
