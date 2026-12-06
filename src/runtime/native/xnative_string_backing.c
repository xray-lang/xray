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
#include "xnative_value_image.h"
#include "xnative_status.h"
#include "base/xchecks.h"
#include "shared/xr_float_to_decimal.h"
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
XR_FUNCDEF XrtManagedStatus xrt_string_backing_create(
    const XrtBackingTypes *types, const char *bytes, size_t length, size_t reserve, XrtManagedHeader **empty) {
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
    return xrt_string_backing_publish(&pending, empty);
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

static const XrtValueImageType *tuple_format_unwrap(const XrtValueImage *image, XrValueFormatNode *node) {
    const XrtValueImageType *type = &image->types[node->type - 1];
    while (type->kind == XRT_VALUE_NULLABLE) {
        const unsigned char *bytes = node->value;
        uint8_t tag = bytes[type->nullable_tag];
        if (tag > 1) return NULL;
        if (!tag) {
            node->value = NULL;
            break;
        }
        node->value = bytes + type->nullable_payload;
        node->type = type->nullable_element;
        type = &image->types[node->type - 1];
    }
    return type;
}

static int tuple_format_read(const void *context, XrValueFormatNode node, XrValueFormatView *view) {
    const XrtValueImageType *type = tuple_format_unwrap(context, &node);
    if (!type) return 0;
    if (!node.value) {
        view->kind = XR_VALUE_FORMAT_LITERAL;
        view->name = "null";
        view->name_size = 4;
        return 1;
    }
    switch (type->kind) {
        case XRT_VALUE_TUPLE:
            view->kind = XR_VALUE_FORMAT_TUPLE;
            view->unsigned_value = type->field_count;
            return 1;
        case XRT_VALUE_I64:
            view->kind = XR_VALUE_FORMAT_SIGNED;
            memcpy(&view->signed_value, node.value, sizeof(view->signed_value));
            return 1;
        case XRT_VALUE_BOOL:
            view->kind = XR_VALUE_FORMAT_BOOL;
            view->unsigned_value = *(const uint8_t *)node.value;
            return view->unsigned_value <= 1;
        case XRT_VALUE_F64: {
            uint64_t bits = 0;
            memcpy(&bits, node.value, sizeof(bits));
            view->kind = XR_VALUE_FORMAT_BYTES;
            view->bytes = view->scalar_bytes;
            return xr_float_to_decimal(64, bits, (char *)view->scalar_bytes, sizeof(view->scalar_bytes), &view->size);
        }
        case XRT_VALUE_STRING: {
            const XrtStringBacking *string = NULL;
            memcpy(&string, node.value, sizeof(string));
            if (!string) return 0;
            view->kind = XR_VALUE_FORMAT_BYTES;
            view->bytes = (const unsigned char *)string->bytes;
            view->size = string->length;
            view->quote = '"';
            return 1;
        }
        default:
            return 0;
    }
}

static int tuple_format_child(const void *context, XrValueFormatNode node, uint32_t index,
    XrValueFormatNode *child) {
    const XrtValueImage *image = context;
    const XrtValueImageType *type = tuple_format_unwrap(image, &node);
    if (!type || !node.value || type->kind != XRT_VALUE_TUPLE || index >= type->field_count) return 0;
    const XrtValueImageSlot *field = &image->slots[type->first_field + index];
    *child = (XrValueFormatNode){(const unsigned char *)node.value + field->offset, field->type};
    return 1;
}

XR_FUNCDEF XrtManagedStatus xrt_string_backing_tuple_display_create(
    const XrtBackingTypes *types, const XrtValueImage *image, uint32_t type_id, const void *bytes, XrtManagedHeader **empty) {
    XRT_PROVEN(bytes && image && image->types && type_id && type_id <= image->type_count &&
        image->types[type_id - 1].kind == XRT_VALUE_TUPLE, "Tuple display names an admitted Tuple image type");
    XrValueFormatReader reader = {image, tuple_format_read, tuple_format_child};
    return xrt_string_backing_format_create(types, reader, (XrValueFormatNode){bytes, type_id}, empty);
}

static int json_scalar_format_read(const void *context, XrValueFormatNode node, XrValueFormatView *view) {
    const XrtValueImage *image = context;
    const XrtValueImageType *type = &image->types[node.type - 1];
    const uint8_t *bytes = node.value;
    const uint8_t tag = bytes[type->sum_tag];
    if (tag > XR_XIR_JSON_F64_ARM) return 0;

    XrValueFormatNode payload = {NULL, node.type};
    if (tag != XR_XIR_JSON_NULL_ARM) {
        const XrtValueImageVariant *variant = &image->variants[type->first_variant + tag];
        const XrtValueImageSlot *field = &image->slots[type->first_field + variant->first_field];
        payload = (XrValueFormatNode){bytes + field->offset, field->type};
    }
    return tuple_format_read(image, payload, view);
}

XR_FUNCDEF XrtManagedStatus xrt_string_backing_json_scalar_display_create(
    const XrtBackingTypes *types, const XrtValueImage *image, uint32_t type_id, const void *bytes, XrtManagedHeader **empty) {
    XRT_PROVEN(bytes && image && image->types && type_id && type_id <= image->type_count &&
        xrt_value_image_json_scalar(&image->types[type_id - 1]), "JSON scalar display names an admitted image type");
    const XrValueFormatReader reader = {image, json_scalar_format_read, NULL};
    return xrt_string_backing_format_create(types, reader, (XrValueFormatNode){bytes, type_id}, empty);
}
