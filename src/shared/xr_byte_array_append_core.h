/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_byte_array_append_core.h - Canonical growable Array<u8>.appendFrom semantics.
 */

#ifndef XR_BYTE_ARRAY_APPEND_CORE_H
#define XR_BYTE_ARRAY_APPEND_CORE_H

#include "xr_elem_type.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef struct XrByteArrayAppendView {
    void *data;
    int64_t length;
    int64_t capacity;
    uint8_t elem_type;
    bool resizable;
    const void *identity;
} XrByteArrayAppendView;

typedef bool (*XrByteArrayAppendReserveFn)(void *ctx, XrByteArrayAppendView *view,
                                           int64_t capacity);

typedef enum XrByteArrayAppendStatus {
    XR_BYTE_ARRAY_APPEND_OK = 0,
    XR_BYTE_ARRAY_APPEND_WRONG_ELEMENT_TYPE = 1,
    XR_BYTE_ARRAY_APPEND_OUT_OF_BOUNDS = 2,
    XR_BYTE_ARRAY_APPEND_NO_DATA = 3,
    XR_BYTE_ARRAY_APPEND_RESERVE_FAILED = 4,
} XrByteArrayAppendStatus;

typedef struct XrByteArrayAppendResult {
    XrByteArrayAppendStatus status;
    int64_t old_length;
    int64_t new_length;
    bool changed;
} XrByteArrayAppendResult;

static inline XrByteArrayAppendResult xr_byte_array_append_core(
    XrByteArrayAppendView *dst, const void *src_data, int64_t src_length, uint8_t src_elem_type,
    const void *src_guard, XrByteArrayAppendReserveFn reserve_fn, void *reserve_ctx) {
    XrByteArrayAppendResult result = {XR_BYTE_ARRAY_APPEND_OUT_OF_BOUNDS, 0, 0, false};
    if (!dst)
        return result;

    result.old_length = dst->length;
    result.new_length = dst->length;
    if (dst->elem_type != XR_ELEM_U8 || src_elem_type != XR_ELEM_U8) {
        result.status = XR_BYTE_ARRAY_APPEND_WRONG_ELEMENT_TYPE;
        return result;
    }
    if (!dst->resizable || dst->length < 0 || dst->capacity < dst->length || src_length < 0 ||
        src_length > INT32_MAX || dst->length > INT32_MAX - src_length)
        return result;
    if (src_length > 0 && !src_data) {
        result.status = XR_BYTE_ARRAY_APPEND_NO_DATA;
        return result;
    }

    bool aliases_dst = false;
    int64_t src_offset = 0;
    if (src_length > 0 && dst->data) {
        uintptr_t base = (uintptr_t) dst->data;
        uintptr_t source = (uintptr_t) src_data;
        uintptr_t end = base + (uintptr_t) dst->length;
        if (end < base)
            return result;
        if (source >= base && source <= end) {
            uintptr_t offset = source - base;
            if (offset > (uintptr_t) dst->length ||
                (uintptr_t) src_length > (uintptr_t) dst->length - offset)
                return result;
            src_offset = (int64_t) offset;
            aliases_dst = true;
        } else if (src_guard && src_guard == dst->identity) {
            return result;
        }
    }

    result.new_length = dst->length + src_length;
    if (result.new_length > dst->capacity) {
        if (!reserve_fn || !reserve_fn(reserve_ctx, dst, result.new_length)) {
            result.status = XR_BYTE_ARRAY_APPEND_RESERVE_FAILED;
            return result;
        }
    }
    if (dst->capacity < result.new_length) {
        result.status = XR_BYTE_ARRAY_APPEND_RESERVE_FAILED;
        return result;
    }
    if (result.new_length > 0 && !dst->data) {
        result.status = XR_BYTE_ARRAY_APPEND_NO_DATA;
        return result;
    }

    if (src_length > 0) {
        const uint8_t *source = aliases_dst ? (const uint8_t *) dst->data + src_offset
                                            : (const uint8_t *) src_data;
        memmove((uint8_t *) dst->data + dst->length, source, (size_t) src_length);
    }
    dst->length = result.new_length;
    result.changed = src_length > 0;
    result.status = XR_BYTE_ARRAY_APPEND_OK;
    return result;
}

#endif /* XR_BYTE_ARRAY_APPEND_CORE_H */
