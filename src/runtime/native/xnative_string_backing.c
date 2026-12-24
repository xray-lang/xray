/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_string_backing.c - Complete UTF-8 construction in pending tokens
 *
 * KEY CONCEPT:
 *   Replacement is published only after its checked bytes and rune count exist.
 */
#include "xnative_string_backing.h"
#include "xnative_status.h"
#include "base/xchecks.h"
#include "shared/xr_utf8_core.h"
#include <string.h>

static XrtManagedStatus string_extent(size_t length, size_t reserve, size_t *bytes) {
    if (length == SIZE_MAX) return XRT_MANAGED_OVERFLOW;
    size_t capacity = length + 1;
    if (reserve > capacity) capacity = reserve;
    if (capacity > SIZE_MAX - sizeof(XrtStringBacking)) return XRT_MANAGED_OVERFLOW;
    *bytes = sizeof(XrtStringBacking) + capacity;
    return XRT_MANAGED_OK;
}
static XrtManagedStatus string_backing_create(const XrtBackingTypes *types, const char *bytes, size_t length,
    size_t reserve, bool literal, XrtManagedHeader **empty) {
    XRT_PROVEN(types && types->string && (!length || bytes), "String construction receives bound types and bytes");
    size_t extent = 0;
    XrtManagedStatus status = string_extent(length, reserve, &extent);
    if (status != XRT_MANAGED_OK) return status;
    XrUtf8ScanResult scan = xr_utf8_core_scan_strict((const uint8_t *)bytes, length);
    if (scan.error != XR_UTF8_OK) return XRT_MANAGED_BAD_UTF8;
    XrtStringBacking *string = NULL;
    XrtManagedPending pending = {0};
    status = xrt_string_backing_prepare(types->string, extent, &pending, &string);
    if (status != XRT_MANAGED_OK) return status;
    XR_CHECK(string->capacity > length, "the kernel derives the complete String extent");
    if (length) memmove(string->bytes, bytes, length);
    string->bytes[length] = 0;
    string->length = length;
    string->runes = scan.rune_count;
    if (literal) xrt_managed_mark_literal_pending((XrtManagedHeader *)string);
    return xrt_string_backing_publish(&pending, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_create(
    const XrtBackingTypes *types, const char *bytes, size_t length, size_t reserve, XrtManagedHeader **empty) {
    return string_backing_create(types, bytes, length, reserve, false, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_create_literal(
    const XrtBackingTypes *types, const char *bytes, size_t length, XrtManagedHeader **empty) {
    return string_backing_create(types, bytes, length, 0, true, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_lossy_create(
    const XrtBackingTypes *types, const uint8_t *bytes, size_t length, XrtManagedHeader **empty) {
    XRT_PROVEN(types && types->string && (!length || bytes), "lossy decoding receives bound types and bytes");
    XrUtf8LossyPlan plan = xr_utf8_core_lossy_plan(bytes, length);
    if (plan.overflow) return XRT_MANAGED_OVERFLOW;
    size_t extent = 0;
    XrtManagedStatus status = string_extent(plan.output_length, 0, &extent);
    if (status != XRT_MANAGED_OK) return status;
    XrtStringBacking *string = NULL;
    XrtManagedPending pending = {0};
    status = xrt_string_backing_prepare(types->string, extent, &pending, &string);
    if (status != XRT_MANAGED_OK) return status;
    XR_CHECK(string->capacity > plan.output_length, "lossy decoding has room for its checked extent");
    const size_t written = xr_utf8_core_lossy_write(string->bytes, bytes, length);
    XR_CHECK(written == plan.output_length, "the stable input produces exactly its measured extent");
    string->bytes[written] = 0;
    string->length = written;
    string->runes = plan.rune_count;
    return xrt_string_backing_publish(&pending, empty);
}

XR_FUNCDEF XrtManagedStatus xrt_string_backing_concat_create(
    const XrtBackingTypes *types, const XrtStringBacking *left, const XrtStringBacking *right,
    size_t reserve, XrtManagedHeader **empty) {
    XRT_PROVEN(types && types->string && left && right, "concatenation receives bound types and two Strings");
    if (right->length > SIZE_MAX - left->length || right->runes > SIZE_MAX - left->runes)
        return XRT_MANAGED_OVERFLOW;
    size_t extent = 0, length = left->length + right->length;
    XrtManagedStatus status = string_extent(length, reserve, &extent);
    if (status != XRT_MANAGED_OK) return status;
    XrtStringBacking *string = NULL;
    XrtManagedPending pending = {0};
    status = xrt_string_backing_prepare(types->string, extent, &pending, &string);
    if (status != XRT_MANAGED_OK) return status;
    XR_CHECK(string->capacity > length, "concat pending storage covers both borrowed inputs");
    if (left->length) memcpy(string->bytes, left->bytes, left->length);
    if (right->length) memcpy(string->bytes + left->length, right->bytes, right->length);
    string->bytes[length] = 0;
    string->length = length;
    string->runes = left->runes + right->runes;
    return xrt_string_backing_publish(&pending, empty);
}
typedef struct StringFormatBuffer {
    char *bytes;
    size_t length, capacity;
    bool overflow;
} StringFormatBuffer;

static int string_format_write(void *context, const void *bytes, size_t count) {
    StringFormatBuffer *buffer = context;
    if (count > SIZE_MAX - buffer->length) {
        buffer->overflow = true;
        return 0;
    }
    if (buffer->bytes) {
        if (count > buffer->capacity - buffer->length) return 0;
        if (count) memcpy(buffer->bytes + buffer->length, bytes, count);
    }
    buffer->length += count;
    return 1;
}

XR_FUNCDEF XrtManagedStatus xrt_string_backing_format_prefixed_create(
    const XrtBackingTypes *types, XrValueFormatReader reader, XrValueFormatNode root, const char *prefix, XrtManagedHeader **empty) {
    XRT_PROVEN(types && types->string, "formatting receives bound backing types");
    StringFormatBuffer buffer = {0};
    XrValueFormatSink sink = {&buffer, string_format_write};
    /* Readers only see admitted values and nesting past the display depth
     * prints an ellipsis, so measuring fails only when the length overflows. */
    if ((prefix && !xr_value_format_text(sink, prefix)) || !xr_value_format_value(reader, root, sink, 0)) {
        XRT_PROVEN(buffer.overflow, "measuring an admitted value fails only by overflow");
        return XRT_MANAGED_OVERFLOW;
    }
    size_t length = buffer.length, extent = 0;
    XrtManagedStatus status = string_extent(length, 0, &extent);
    if (status != XRT_MANAGED_OK) return status;
    XrtStringBacking *string = NULL;
    XrtManagedPending pending = {0};
    status = xrt_string_backing_prepare(types->string, extent, &pending, &string);
    if (status != XRT_MANAGED_OK) return status;
    XR_CHECK(string->capacity > length, "format pending storage covers the measured text");
    buffer = (StringFormatBuffer){.bytes = string->bytes, .capacity = length};
    bool written = (!prefix || xr_value_format_text(sink, prefix)) && xr_value_format_value(reader, root, sink, 0) &&
        buffer.length == length;
    XRT_PROVEN(written, "a stable value writes exactly its measured text");
    (void)written;
    XrUtf8ScanResult scan = xr_utf8_core_scan_strict((const uint8_t *)string->bytes, length);
    XR_CHECK(scan.error == XR_UTF8_OK, "shared formatting preserves admitted String UTF-8");
    string->bytes[length] = 0;
    string->length = length;
    string->runes = scan.rune_count;
    return xrt_string_backing_publish(&pending, empty);
}

XR_FUNCDEF XrtManagedStatus xrt_string_backing_format_create(
    const XrtBackingTypes *types, XrValueFormatReader reader, XrValueFormatNode root, XrtManagedHeader **empty) {
    return xrt_string_backing_format_prefixed_create(types, reader, root, NULL, empty);
}
