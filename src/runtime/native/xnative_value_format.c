/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_value_format.c - The text of a value that an image describes
 *
 * KEY CONCEPT:
 *   A node names the row of its type. The elements of a packed Array and the
 *   keys of a JSON object have no row, so their nodes count on past the last
 *   one and name the kind.
 */
#include "xnative_value_format.h"
#include "xnative_array_backing.h"
#include "xnative_hash_table.h"
#include "xnative_map_backing.h"
#include "xnative_value_image.h"
#include "xnative_status.h"
#include "base/xchecks.h"
#include "shared/xr_float_to_decimal.h"
#include "shared/xr_text_kernel.h"
#include <string.h>

/* An Array keeps a rune in half the room that the value alone takes. */
enum { FORMAT_PACKED_RUNE = XRT_VALUE_KIND_COUNT };
static uint32_t format_leaf(const XrtValueImage *image, uint32_t kind) {
    return image->type_count + 1u + kind;
}
static uint32_t format_kind(const XrtValueImage *image, uint32_t type) {
    return type > image->type_count ? type - image->type_count - 1u : (uint32_t)image->types[type - 1].kind;
}
static uint32_t format_array_element(const XrtValueImage *image, const XrtValueImageType *type) {
    const XrtBackingArrayKind kind = xrt_backing_array_kind_from_value(type->kind);
    return kind == XRT_BACKING_ARRAY_COUNT ? type->element : format_leaf(image,
        kind == XRT_BACKING_ARRAY_RUNE ? (uint32_t)FORMAT_PACKED_RUNE : (uint32_t)xrt_backing_array_element_kind(kind));
}
static const XrtManagedHeader *format_owner(const void *slot) {
    const XrtManagedHeader *owner = NULL;
    memcpy(&owner, slot, sizeof(owner));
    return owner;
}

static int format_number(uint32_t bits, const void *value, XrValueFormatView *view) {
    uint32_t word = 0;
    uint64_t raw = 0;
    if (bits == 32) {
        memcpy(&word, value, sizeof(word));
        raw = word;
    } else memcpy(&raw, value, sizeof(raw));
    view->kind = XR_VALUE_FORMAT_BYTES;
    view->bytes = view->scalar_bytes;
    return xr_float_to_decimal(bits, raw, (char *)view->scalar_bytes, sizeof(view->scalar_bytes), &view->size);
}
#define FORMAT_INTEGER(kind_name, c_type, view_kind, field) case kind_name: { \
    c_type number; \
    memcpy(&number, value, sizeof(number)); \
    view->kind = view_kind; \
    view->field = number; \
    return 1; }
/* Answers 0 when KIND has children instead. */
static int format_scalar(uint32_t kind, const void *value, XrValueFormatView *view) {
    switch (kind) {
    case XRT_VALUE_UNIT:
        view->kind = XR_VALUE_FORMAT_LITERAL;
        view->name = "()";
        view->name_size = 2;
        return 1;
    case XRT_VALUE_BOOL:
        view->kind = XR_VALUE_FORMAT_BOOL;
        view->unsigned_value = *(const uint8_t *)value;
        return view->unsigned_value <= 1;
    FORMAT_INTEGER(XRT_VALUE_I8, int8_t, XR_VALUE_FORMAT_SIGNED, signed_value)
    FORMAT_INTEGER(XRT_VALUE_I16, int16_t, XR_VALUE_FORMAT_SIGNED, signed_value)
    FORMAT_INTEGER(XRT_VALUE_I32, int32_t, XR_VALUE_FORMAT_SIGNED, signed_value)
    FORMAT_INTEGER(XRT_VALUE_I64, int64_t, XR_VALUE_FORMAT_SIGNED, signed_value)
    FORMAT_INTEGER(XRT_VALUE_U8, uint8_t, XR_VALUE_FORMAT_UNSIGNED, unsigned_value)
    FORMAT_INTEGER(XRT_VALUE_U16, uint16_t, XR_VALUE_FORMAT_UNSIGNED, unsigned_value)
    FORMAT_INTEGER(XRT_VALUE_U32, uint32_t, XR_VALUE_FORMAT_UNSIGNED, unsigned_value)
    FORMAT_INTEGER(XRT_VALUE_U64, uint64_t, XR_VALUE_FORMAT_UNSIGNED, unsigned_value)
    case XRT_VALUE_F32: return format_number(32, value, view);
    case XRT_VALUE_F64: return format_number(64, value, view);
    case XRT_VALUE_RUNE: case FORMAT_PACKED_RUNE: {
        uint32_t packed = 0;
        uint64_t rune = 0;
        if (kind == XRT_VALUE_RUNE) memcpy(&rune, value, sizeof(rune));
        else {
            memcpy(&packed, value, sizeof(packed));
            rune = packed;
        }
        view->kind = XR_VALUE_FORMAT_BYTES;
        view->bytes = view->scalar_bytes;
        view->size = rune <= UINT32_MAX ? xr_text_encode_rune((uint32_t)rune, view->scalar_bytes) : 0;
        view->quote = '\'';
        return view->size != 0;
    }
    case XRT_VALUE_STRING: {
        const XrtStringBacking *text = (const XrtStringBacking *)format_owner(value);
        if (!text) return 0;
        view->kind = XR_VALUE_FORMAT_BYTES;
        view->bytes = (const unsigned char *)text->bytes;
        view->size = text->length;
        view->quote = '"';
        return 1;
    }
    default: return 0;
    }
}
#undef FORMAT_INTEGER

/* Steps into the value of a Nullable, or empties the node at a null. */
static void format_unwrap(const XrtValueImage *image, XrValueFormatNode *node) {
    while (node->value && format_kind(image, node->type) == XRT_VALUE_NULLABLE) {
        const XrtValueImageType *type = &image->types[node->type - 1];
        const unsigned char *bytes = node->value;
        node->value = bytes[type->nullable_tag] ? bytes + type->nullable_payload : NULL;
        node->type = type->nullable_element;
    }
}
/* The Array or the Map inside a JSON value, or NULL when it holds a scalar. */
static const XrtManagedHeader *format_json_owner(const XrtValueImageType *type, const void *value) {
    const uint8_t *bytes = value;
    const uint8_t arm = bytes[type->sum_tag];
    return arm == XR_XIR_JSON_ARRAY_ARM || arm == XR_XIR_JSON_OBJECT_ARM ? format_owner(bytes + type->sum_payload) : NULL;
}

static int format_read(const void *context, XrValueFormatNode node, XrValueFormatView *view) {
    const XrtValueImage *image = context;
    format_unwrap(image, &node);
    if (!node.value) {
        view->kind = XR_VALUE_FORMAT_LITERAL;
        view->name = "null";
        view->name_size = 4;
        return 1;
    }
    const uint32_t kind = format_kind(image, node.type);
    if (kind == FORMAT_PACKED_RUNE || kind <= XRT_VALUE_STRING) return format_scalar(kind, node.value, view);
    const XrtValueImageType *type = &image->types[node.type - 1];
    if (kind == XRT_VALUE_TUPLE) {
        view->kind = XR_VALUE_FORMAT_TUPLE;
        view->unsigned_value = type->field_count;
    } else if (kind == XRT_VALUE_SUM) {
        const uint8_t arm = ((const uint8_t *)node.value)[type->sum_tag];
        if (!xrt_value_image_json_scalar(type) || arm >= type->variant_count ||
            !xrt_value_json_input_valid(NULL, node.value)) return 0;
        const XrtManagedHeader *owner = format_json_owner(type, node.value);
        if (!owner) {
            XrValueFormatNode payload = {NULL, node.type};
            if (arm != XR_XIR_JSON_NULL_ARM) {
                const XrtValueImageVariant *variant = &image->variants[type->first_variant + arm];
                const XrtValueImageSlot *field = &image->slots[type->first_field + variant->first_field];
                payload = (XrValueFormatNode){(const uint8_t *)node.value + field->offset, field->type};
            }
            return format_read(context, payload, view);
        }
        view->kind = arm == XR_XIR_JSON_ARRAY_ARM ? XR_VALUE_FORMAT_ARRAY : XR_VALUE_FORMAT_MAP;
        view->unsigned_value = arm == XR_XIR_JSON_ARRAY_ARM ? ((const XrtArrayBacking *)owner)->length :
            ((const XrtHashBacking *)owner)->length;
    } else {
        const XrtManagedHeader *owner = format_owner(node.value);
        if (!owner) return 0;
        if (xrt_value_kind_is_array((XrtValueKind)kind)) {
            view->kind = XR_VALUE_FORMAT_ARRAY;
            view->unsigned_value = ((const XrtArrayBacking *)owner)->length;
        } else if (xrt_value_kind_is_hash((XrtValueKind)kind)) {
            view->kind = kind == XRT_VALUE_SET ? XR_VALUE_FORMAT_SET : XR_VALUE_FORMAT_MAP;
            view->unsigned_value = ((const XrtHashBacking *)owner)->length;
        } else if (kind == XRT_VALUE_MAP_STRING_I64) {
            view->kind = XR_VALUE_FORMAT_MAP;
            view->unsigned_value = ((const XrtMapBacking *)owner)->length;
        } else return 0;
    }
    return 1;
}

static int format_child(const void *context, XrValueFormatNode node, uint32_t index, XrValueFormatNode *child) {
    const XrtValueImage *image = context;
    format_unwrap(image, &node);
    const XrtValueImageType *type = &image->types[node.type - 1];
    if (type->kind == XRT_VALUE_TUPLE) {
        const XrtValueImageSlot *field = &image->slots[type->first_field + index];
        *child = (XrValueFormatNode){(const unsigned char *)node.value + field->offset, field->type};
        return index < type->field_count;
    }
    const bool json = type->kind == XRT_VALUE_SUM;
    const XrtManagedHeader *owner = json ? format_json_owner(type, node.value) : format_owner(node.value);
    if (json ? ((const uint8_t *)node.value)[type->sum_tag] == XR_XIR_JSON_ARRAY_ARM : xrt_value_kind_is_array(type->kind)) {
        const XrtArrayBacking *array = (const XrtArrayBacking *)owner;
        const XrtBackingArrayKind packed = json ? XRT_BACKING_ARRAY_COUNT : xrt_backing_array_kind_from_value(type->kind);
        const void *row = NULL;
        if (index >= array->length) return 0;
        if (packed != XRT_BACKING_ARRAY_COUNT) row = array->elements + (size_t)index * xrt_backing_array_stride(packed);
        else if (xrt_array_backing_inline_at(array, xrt_array_backing_inline_element(owner), index, &row) != XRT_MANAGED_OK)
            return 0;
        *child = (XrValueFormatNode){row, json ? node.type : format_array_element(image, type)};
        return 1;
    }
    if (type->kind == XRT_VALUE_MAP_STRING_I64) {
        const XrtMapBackingRow *row = xrt_map_backing_at((const XrtMapBacking *)owner, index / 2u);
        *child = index % 2u ? (XrValueFormatNode){&row->value, format_leaf(image, XRT_VALUE_I64)} :
            (XrValueFormatNode){&row->key, format_leaf(image, XRT_VALUE_STRING)};
        return 1;
    }
    /* A Set has keys alone. A Map asks for its keys and values by turns. */
    const bool set = type->kind == XRT_VALUE_SET;
    const size_t ordinal = set ? index : index / 2u;
    if (!set && index % 2u) {
        const uint32_t element = json ? node.type : type->element;
        *child = (XrValueFormatNode){xrt_hash_at(owner, ordinal, NULL), element};
    } else {
        const uint32_t key = json ? format_leaf(image, XRT_VALUE_STRING) : set ? type->element : type->key;
        *child = (XrValueFormatNode){xrt_hash_key_at(owner, ordinal), key};
    }
    return 1;
}

XR_FUNCDEF XrtManagedStatus xrt_value_format_create(const XrtBackingTypes *types, const XrtValueImage *image,
    uint32_t type, const void *bytes, XrtManagedHeader **empty) {
    XRT_PROVEN(bytes && image && image->types && type && type <= image->type_count,
        "a displayed value names its type in the image");
    const XrValueFormatReader reader = {image, format_read, format_child};
    return xrt_string_backing_format_create(types, reader, (XrValueFormatNode){bytes, type}, empty);
}
