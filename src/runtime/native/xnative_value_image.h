/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_value_image.h - Independent receiving plans from a raw value image
 *
 * KEY CONCEPT:
 *   Binding copies the physical descriptions once at the image boundary.
 *   Values subsequently borrow sealed plans without compiler-pool queries.
 */
#ifndef XNATIVE_VALUE_IMAGE_H
#define XNATIVE_VALUE_IMAGE_H
#include "xnative_value_plan.h"
#include "shared/xnative_declaration.h"

#include <string.h>

/* Register task receivers require the fixed private capture carrier. The
 * code-owned image retains the nominal plan used to match the actual result. */
static inline bool xrt_value_image_capture_class(const XrtValueImage *image, uint32_t type) {
    if (!image || !image->types || !image->slots || !type || type > image->type_count) return false;
    const XrtValueImageType *cls = &image->types[type - 1];
    if (cls->kind != XRT_VALUE_CLASS || cls->class_parent || cls->class_storage ||
        !cls->element || cls->element >= type) return false;
    const XrtValueImageType *payload = &image->types[cls->element - 1];
    if (payload->kind != XRT_VALUE_RECORD || payload->field_count != 2 || payload->owned_count != 1 ||
        payload->dynamic_owners || payload->first_field > image->slot_count ||
        image->slot_count - payload->first_field < 2) return false;
    const XrtValueImageSlot *fields = image->slots + payload->first_field;
    return !fields[0].flags && !fields[1].flags &&
        fields[0].type && fields[0].type < cls->element && fields[1].type && fields[1].type < cls->element &&
        image->types[fields[0].type - 1].kind == XRT_VALUE_ARRAY_U8 &&
        image->types[fields[1].type - 1].kind == XRT_VALUE_BOOL;
}

/* Checked ExecResult creation also verifies the public physical field contract.
 * The receiving plan remains the same plan later used to publish Some. */
static inline bool xrt_value_image_exec_result_class(const XrtValueImage *image, uint32_t type) {
    static const XrtValueKind kinds[] = {XRT_VALUE_ARRAY_U8, XRT_VALUE_ARRAY_U8, XRT_VALUE_I64, XRT_VALUE_BOOL, XRT_VALUE_BOOL};
    static const char *const names[] = {"stdout", "stderr", "exitCode", "stdoutTruncated", "stderrTruncated"};
    if (!image || !image->types || !image->slots || !image->names || !type || type > image->type_count) return false;
    const XrtValueImageType *cls = &image->types[type - 1];
    if (cls->kind != XRT_VALUE_CLASS || cls->class_parent || cls->class_storage ||
        !cls->element || cls->element >= type) return false;
    const XrtValueImageType *row = &image->types[cls->element - 1];
    if (row->kind != XRT_VALUE_RECORD || row->field_count != sizeof(kinds) / sizeof(kinds[0]) ||
        row->owned_count != 2 || row->dynamic_owners || row->first_field > image->slot_count ||
        row->field_count > image->slot_count - row->first_field) return false;
    for (uint32_t i = 0; i < row->field_count; ++i) {
        const XrtValueImageSlot *field = &image->slots[row->first_field + i];
        size_t length = strlen(names[i]);
        if (!field->type || field->type >= cls->element || image->types[field->type - 1].kind != kinds[i] ||
            field->flags != XRT_VALUE_FIELD_MUTABLE || field->name_length != length ||
            field->name_offset > image->name_bytes || length > image->name_bytes - field->name_offset ||
            memcmp(image->names + field->name_offset, names[i], length)) return false;
    }
    return true;
}

static inline bool xrt_value_image_capture_result(const XrtValueImage *image, uint32_t type) {
    if (!image || !image->types || !type || type > image->type_count) return false;
    const XrtValueImageType *optional = &image->types[type - 1];
    return optional->kind == XRT_VALUE_NULLABLE && optional->nullable_element < type &&
        xrt_value_image_capture_class(image, optional->nullable_element);
}

/* An Atomic field is admitted in a class payload, never in an ordinary
 * record value. The payload may have a row in a shared value image. */
static inline bool xrt_value_image_record_has_atomic_field(const XrtValueImage *image,
    const XrtValueImageType *record) {
    if (record->kind != XRT_VALUE_RECORD || !image->slots ||
        record->first_field > image->slot_count || record->field_count > image->slot_count - record->first_field)
        return false;
    for (uint32_t i = 0; i < record->field_count; ++i) {
        uint32_t field = image->slots[record->first_field + i].type;
        if (field && field <= image->type_count && xrt_value_kind_is_atomic(image->types[field - 1].kind))
            return true;
    }
    return false;
}

/* The Context class row: one immutable i64 named _chain, no parent, no storage. */
static inline bool xrt_value_image_context_shape(const XrtValueImage *image,uint32_t type) {
    if (!image || !image->types || !image->slots || !image->names || !type || type>image->type_count) return false;
    const XrtValueImageType *context=&image->types[type-1];
    if (context->kind!=XRT_VALUE_CLASS || context->flags!=XRT_VALUE_CONTEXT_SNAPSHOT || context->class_storage ||
        context->class_parent || !context->element || context->element>=type) return false;
    const XrtValueImageType *row=&image->types[context->element-1];
    if (row->kind!=XRT_VALUE_RECORD || row->field_count!=1 || row->first_field>=image->slot_count) return false;
    const XrtValueImageSlot *field=&image->slots[row->first_field];
    return !field->flags && field->type && field->type<context->element && field->name_length==sizeof("_chain")-1 &&
        field->name_offset<=image->name_bytes && field->name_length<=image->name_bytes-field->name_offset &&
        !memcmp(image->names+field->name_offset,"_chain",field->name_length) &&
        image->types[field->type-1].kind==XRT_VALUE_I64;
}
/* Standalone bytecode retains the exact physical class row, with an immutable
 * scalar or string field. Language-level key identity is checked before emission. */
static inline bool xrt_value_image_task_key_shape(const XrtValueImage *image,uint32_t type) {
    if (!image || !image->types || !image->slots || !image->names || !type || type>image->type_count) return false;
    const XrtValueImageType *key=&image->types[type-1];
    if (key->kind!=XRT_VALUE_CLASS || key->flags!=XRT_VALUE_TASK_LOCAL_KEY || key->class_storage || key->class_parent || !key->element || key->element>=type) return false;
    const XrtValueImageType *row=&image->types[key->element-1];
    if (row->kind!=XRT_VALUE_RECORD || row->field_count!=1 || row->first_field>=image->slot_count) return false;
    const XrtValueImageSlot *field=&image->slots[row->first_field];
    return !field->flags && field->type && field->type<key->element && field->name_length==sizeof("_default")-1 &&
        field->name_offset<=image->name_bytes && field->name_length<=image->name_bytes-field->name_offset &&
        !memcmp(image->names+field->name_offset,"_default",field->name_length) && xrt_value_task_key_leaf(image->types[field->type-1].kind);
}
/* Checked supplies the canonical nominal; a receiving image still needs the
 * exact single owned String slot before constructing that class. */
static inline bool xrt_value_image_io_path_shape(const XrtValueImage *image, uint32_t type) {
    if (!image || !image->types || !image->slots || !image->names || !type || type > image->type_count)
        return false;
    const XrtValueImageType *path = &image->types[type - 1];
    if (path->kind != XRT_VALUE_CLASS || path->flags != XRT_VALUE_IO_PATH || path->class_storage ||
        path->class_parent || !path->element || path->element >= type) return false;
    const XrtValueImageType *row = &image->types[path->element - 1];
    if (row->kind != XRT_VALUE_RECORD || row->size != sizeof(XrtManagedHeader *) ||
        row->alignment != _Alignof(XrtManagedHeader *) || row->dynamic_owners ||
        row->owned_count != 1 || !image->owned_offsets || row->first_owned >= image->owned_count ||
        image->owned_offsets[row->first_owned] || row->field_count != 1 ||
        row->first_field >= image->slot_count) return false;
    const XrtValueImageSlot *field = &image->slots[row->first_field];
    return field->flags == XRT_VALUE_FIELD_MUTABLE && !field->offset && field->type &&
        field->type < path->element && field->name_length == sizeof("raw") - 1 &&
        field->name_offset <= image->name_bytes && field->name_length <= image->name_bytes - field->name_offset &&
        !memcmp(image->names + field->name_offset, "raw", field->name_length) &&
        image->types[field->type - 1].kind == XRT_VALUE_STRING;
}

static inline uint32_t xrt_value_image_net_storage(const XrtValueImage *image, uint32_t type) {
    if (!image || !image->types || !image->slots || !image->names || !type || type > image->type_count)
        return 0;
    const XrtValueImageType *wrapper = &image->types[type - 1];
    if (wrapper->kind != XRT_VALUE_CLASS || wrapper->flags != XRT_VALUE_NET_HANDLE || wrapper->class_storage ||
        wrapper->class_parent || !wrapper->element || wrapper->element >= type) return 0;
    const XrtValueImageType *row = &image->types[wrapper->element - 1];
    if (row->kind != XRT_VALUE_RECORD || row->size != sizeof(XrtManagedHeader *) ||
        row->alignment != _Alignof(XrtManagedHeader *) || row->dynamic_owners ||
        row->owned_count != 1 || !image->owned_offsets || row->first_owned >= image->owned_count ||
        image->owned_offsets[row->first_owned] || row->field_count != 1 ||
        row->first_field >= image->slot_count) return 0;
    const XrtValueImageSlot *field = &image->slots[row->first_field];
    bool valid = !field->flags && !field->offset && field->type &&
        field->type < wrapper->element && field->name_length == sizeof("_storage") - 1 &&
        field->name_offset <= image->name_bytes && field->name_length <= image->name_bytes - field->name_offset &&
        !memcmp(image->names + field->name_offset, "_storage", field->name_length) &&
        image->types[field->type - 1].kind == XRT_VALUE_CLASS;
    uint32_t storage = valid ? image->types[field->type - 1].class_storage : 0;
    return storage == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE || storage == XR_NATIVE_DECLARATION_NET_CONN_STORAGE ? storage : 0;
}

static inline bool xrt_value_image_json_scalar(const XrtValueImageType *type) {
    return type->kind == XRT_VALUE_SUM && type->flags == XRT_VALUE_INLINE_DISPLAY;
}

/* Both image receivers use the same exact marked Sum shape before admitting it.
 * In particular, the register VM's general image path does not read variants. */
static inline bool xrt_value_image_json_scalar_shape(const XrtValueImage *image, uint32_t index) {
    const XrtValueImageType *row = &image->types[index];
    const size_t alignment = _Alignof(uint64_t);
    const size_t payload = alignment;
    const uint32_t last_arm = row->variant_count == XR_XIR_JSON_ARM_COUNT ? XR_XIR_JSON_OBJECT_ARM :
        row->variant_count == XR_XIR_JSON_STRING_ARM + 1u ? XR_XIR_JSON_STRING_ARM : XR_XIR_JSON_F64_ARM;
    if (!xrt_value_image_json_scalar(row) || row->owned_count ||
        row->dynamic_owners != (last_arm >= XR_XIR_JSON_STRING_ARM ? 1u : 0u) ||
        row->variant_count != last_arm + 1u || row->sum_tag || row->sum_tag_size != 1 ||
        row->sum_payload != payload || row->alignment != alignment ||
        row->size != xrt_value_sum_size(payload + sizeof(uint64_t), alignment) ||
        row->field_count != last_arm || !image->variants || !image->slots ||
        row->first_variant > image->variant_count || row->variant_count > image->variant_count - row->first_variant ||
        row->first_field > image->slot_count || row->field_count > image->slot_count - row->first_field)
        return false;
    const XrtValueImageVariant *variants = image->variants + row->first_variant;
    if (variants[XR_XIR_JSON_NULL_ARM].first_field || variants[XR_XIR_JSON_NULL_ARM].field_count) return false;
    for (uint32_t arm = XR_XIR_JSON_BOOL_ARM; arm <= last_arm; ++arm) {
        uint32_t field = arm - XR_XIR_JSON_BOOL_ARM;
        const XrtValueImageSlot *slot = &image->slots[row->first_field + field];
        if (variants[arm].first_field != field || variants[arm].field_count != 1 ||
            !slot->type || slot->type > index || slot->offset != payload ||
            slot->flags || slot->name_offset || slot->name_length) return false;
        const XrtValueImageType *child = &image->types[slot->type - 1];
        const bool boolean = arm == XR_XIR_JSON_BOOL_ARM;
        if (child->kind != xrt_value_json_scalar_arm_kind((XrXirJsonArm)arm)) return false;
        if (xrt_value_json_owns(arm)) {
            if (child->size != sizeof(XrtManagedHeader *) || child->alignment != _Alignof(XrtManagedHeader *) ||
                child->dynamic_owners || child->owned_count != 1 || !image->owned_offsets ||
                child->first_owned >= image->owned_count || image->owned_offsets[child->first_owned]) return false;
        } else if (
            !xrt_value_image_type_owner_free(child) ||
            child->size != (boolean ? sizeof(uint8_t) : sizeof(uint64_t)) ||
            child->alignment != (boolean ? _Alignof(uint8_t) : alignment)) return false;
    }
    return true;
}

/* Call with an already bounded element index from the Array row. */
/* Cold images carry an exact earlier scalar Sum for their one Map owner. */
static inline bool xrt_value_image_json_scalar_map_shape(const XrtValueImage *image, uint32_t index) {
    if (!image || !image->types || index >= image->type_count) return false;
    const XrtValueImageType *row = &image->types[index];
    return row->kind == XRT_VALUE_MAP_STRING_JSON_SCALAR && !row->flags && !row->dynamic_owners &&
        row->size == sizeof(XrtManagedHeader *) && row->alignment == _Alignof(XrtManagedHeader *) &&
        row->owned_count == 1 && row->first_owned < image->owned_count && image->owned_offsets &&
        !image->owned_offsets[row->first_owned] && row->element && row->element <= index &&
        xrt_value_image_json_scalar_shape(image,row->element-1);
}

static inline bool xrt_value_image_record_map_shape(const XrtValueImage *image, uint32_t index) {
    if (!image || !image->types || index >= image->type_count) return false;
    const XrtValueImageType *row = &image->types[index];
    if (row->kind != XRT_VALUE_MAP_STRING_RECORD || row->flags || row->dynamic_owners ||
        row->size != sizeof(XrtManagedHeader *) || row->alignment != _Alignof(XrtManagedHeader *) ||
        row->owned_count != 1 || row->first_owned >= image->owned_count || !image->owned_offsets ||
        image->owned_offsets[row->first_owned] || !row->element || row->element > index) return false;
    const XrtValueImageType *element = &image->types[row->element - 1];
    return element->kind == XRT_VALUE_RECORD && !element->dynamic_owners && element->alignment &&
        sizeof(XrtManagedHeader) % element->alignment == 0;
}

/* The image has been validated. Reidentify the closed scalar variant shape
 * independently of the bytecode access before using its active ordinal. */
static inline bool xrt_value_image_scalar_union(const XrtValueImage *image, uint32_t index) {
    if (!image || !image->types || index >= image->type_count) return false;
    const XrtValueImageType *row = &image->types[index];
    uint32_t count = row->variant_count;
    if (row->kind != XRT_VALUE_SUM || row->flags || count < 2 || count > 5 || row->field_count != count ||
        row->sum_tag || row->sum_tag_size != 1 || !image->slots || !image->variants ||
        row->first_field > image->slot_count || count > image->slot_count - row->first_field ||
        row->first_variant > image->variant_count || count > image->variant_count - row->first_variant) return false;
    unsigned seen = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const XrtValueImageSlot *field = &image->slots[row->first_field + i];
        const XrtValueImageVariant *variant = &image->variants[row->first_variant + i];
        if (variant->first_field != i || variant->field_count != 1 || field->offset != row->sum_payload ||
            !field->type || field->type > index || field->name_offset || field->name_length || field->flags)
            return false;
        unsigned member = xrt_value_scalar_union_member(image->types[field->type - 1].kind);
        if (!member || (seen & member)) return false;
        seen |= member;
    }
    return true;
}

static inline bool xrt_value_image_nullable_array_element(const XrtValueImage *image, uint32_t index) {
    if (!image || !image->types || index >= image->type_count) return false;
    const XrtValueImageType *row = &image->types[index];
    return row->kind == XRT_VALUE_NULLABLE && row->nullable_element && row->nullable_element <= index &&
        xrt_value_kind_is_nullable_array_payload(image->types[row->nullable_element - 1].kind);
}

/* Only finite Array chains ending in scalar or nullable scalar rows admit
 * element equality. Decreasing image indices rule out recursive sum layouts. */
static inline uint32_t xrt_array_equal_depth(const XrtValueImage *image, uint32_t type) {
    if (!image || !image->types || !type || type > image->type_count) return 0;
    for (uint32_t depth = 1; ; ++depth) {
        const XrtValueImageType *array = &image->types[type - 1];
        if (xrt_value_kind_is_scalar_array(array->kind)) return depth;
        if (array->kind != XRT_VALUE_ARRAY_INLINE || !array->element || array->element >= type) return 0;
        type = array->element;
        if (xrt_value_image_nullable_array_element(image, type - 1)) return depth;
    }
}

static inline bool xrt_value_image_nested_array_element(const XrtValueImage *image, uint32_t index) {
    if (!image || !image->types || index >= image->type_count) return false;
    for (;;) {
        const XrtValueImageType *row = &image->types[index];
        if (row->size != sizeof(XrtManagedHeader *) || row->alignment != _Alignof(XrtManagedHeader *) ||
            row->dynamic_owners || row->owned_count != 1 || !image->owned_offsets ||
            row->first_owned >= image->owned_count || image->owned_offsets[row->first_owned]) return false;
        if (xrt_value_kind_is_nested_array_leaf(row->kind)) return !row->element;
        if (row->kind != XRT_VALUE_ARRAY_INLINE || !row->element || row->element > index) return false;
        index = row->element - 1;
        if (xrt_value_image_nullable_array_element(image, index)) return true;
    }
}

static inline bool xrt_value_image_collection_union(const XrtValueImage *image, uint32_t index) {
    if (!image || !image->types || index >= image->type_count) return false;
    const XrtValueImageType *row = &image->types[index];
    const size_t alignment = _Alignof(XrtManagedHeader *);
    if (row->kind != XRT_VALUE_SUM || row->flags || row->field_count != 2 || row->variant_count != 2 ||
        row->sum_tag || row->sum_tag_size != 1 || row->sum_payload != alignment ||
        row->alignment != alignment ||
        row->size != xrt_value_sum_size(alignment + sizeof(XrtManagedHeader *), alignment) ||
        row->owned_count || row->dynamic_owners != 1 || !image->slots || !image->variants ||
        row->first_field > image->slot_count || 2 > image->slot_count - row->first_field ||
        row->first_variant > image->variant_count || 2 > image->variant_count - row->first_variant) return false;
    const XrtValueImageType *children[2];
    for (uint32_t i = 0; i < 2; ++i) {
        const XrtValueImageSlot *field = &image->slots[row->first_field + i];
        const XrtValueImageVariant *variant = &image->variants[row->first_variant + i];
        if (variant->first_field != i || variant->field_count != 1 || field->offset != alignment ||
            !field->type || field->type > index || field->name_offset || field->name_length || field->flags)
            return false;
        children[i] = &image->types[field->type - 1];
    }
    const XrtValueImageType *collection = children[1];
    if (children[0]->kind == XRT_VALUE_I64)
        return collection->kind == XRT_VALUE_ARRAY_F64 && !collection->element;
    if (children[0]->kind != XRT_VALUE_STRING) return false;
    if (xrt_value_kind_is_scalar_map(collection->kind) || xrt_value_json_scalar_array_kind(collection->kind))
        return !collection->element;
    if (collection->kind == XRT_VALUE_MAP_STRING_RECORD)
        return xrt_value_image_record_map_shape(image, (uint32_t)(collection - image->types));
    if (collection->kind == XRT_VALUE_MAP_STRING_JSON_SCALAR)
        return xrt_value_image_json_scalar_map_shape(image, (uint32_t)(collection - image->types)) &&
            image->types[collection->element - 1].variant_count == XR_XIR_JSON_ARM_COUNT;
    return collection->kind == XRT_VALUE_ARRAY_INLINE &&
        collection->element && collection->element <= (size_t)(collection - image->types) &&
        (xrt_value_image_json_scalar_shape(image, collection->element - 1) ||
            xrt_value_image_nested_array_element(image, collection->element - 1));
}

/* Each ordinal of this union carries a fixed scalar, an array owner, or a
 * record with its own inline ownership plan. */
static inline bool xrt_value_image_record_union(const XrtValueImage *image, uint32_t index) {
    if (!image || !image->types || index >= image->type_count) return false;
    const XrtValueImageType *row = &image->types[index];
    uint32_t count = row->variant_count;
    if (row->kind != XRT_VALUE_SUM || row->flags || count < 2 || count > 5 || row->field_count != count ||
        row->sum_tag || row->sum_tag_size != 1 || !image->slots || !image->variants ||
        row->first_field > image->slot_count || count > image->slot_count - row->first_field ||
        row->first_variant > image->variant_count || count > image->variant_count - row->first_variant) return false;
    bool scalar = false, record = false;
    for (uint32_t arm = 0; arm < count; ++arm) {
        const XrtValueImageSlot *field = &image->slots[row->first_field + arm];
        const XrtValueImageVariant *variant = &image->variants[row->first_variant + arm];
        if (variant->first_field != arm || variant->field_count != 1 || field->offset != row->sum_payload ||
            !field->type || field->type > index || field->name_offset || field->name_length || field->flags) return false;
        const XrtValueImageType *child = &image->types[field->type - 1];
        if (child->kind == XRT_VALUE_RECORD) record = true;
        else if (xrt_value_scalar_union_member(child->kind)) scalar = true;
        else if (!xrt_value_json_scalar_array_kind(child->kind) || child->element) return false;
    }
    return scalar && record;
}

static inline bool xrt_value_image_path_segment(const XrtValueImage *image, uint32_t index) {
    const XrtValueImageType *row = &image->types[index];
    const size_t alignment = _Alignof(int64_t) > _Alignof(XrtManagedHeader *) ?
        _Alignof(int64_t) : _Alignof(XrtManagedHeader *);
    const size_t extent = sizeof(int64_t) > sizeof(XrtManagedHeader *) ?
        sizeof(int64_t) : sizeof(XrtManagedHeader *);
    if (row->kind != XRT_VALUE_SUM || row->flags || row->field_count != 2 || row->variant_count != 2 ||
        row->sum_tag || row->sum_tag_size != 1 || row->sum_payload != alignment ||
        row->alignment != alignment || row->size != xrt_value_sum_size(alignment + extent, alignment) ||
        row->owned_count || row->dynamic_owners != 1 ||
        !image->slots || !image->variants || row->first_field > image->slot_count ||
        row->field_count > image->slot_count - row->first_field || row->first_variant > image->variant_count ||
        row->variant_count > image->variant_count - row->first_variant) return false;
    const XrtValueImageType *children[2];
    for (uint32_t i = 0; i < 2; ++i) {
        const XrtValueImageSlot *field = &image->slots[row->first_field + i];
        const XrtValueImageVariant *variant = &image->variants[row->first_variant + i];
        if (variant->first_field != i || variant->field_count != 1 || field->offset != alignment ||
            !field->type || field->type > index || field->name_offset || field->name_length || field->flags)
            return false;
        children[i] = &image->types[field->type - 1];
    }
    const XrtValueImageType *integer = children[0], *string = children[1];
    return xrt_value_path_segment_kinds(integer->kind, string->kind) &&
        integer->size == sizeof(int64_t) && integer->alignment == _Alignof(int64_t) &&
        xrt_value_image_type_owner_free(integer) &&
        string->size == sizeof(XrtManagedHeader *) && string->alignment == _Alignof(XrtManagedHeader *) &&
        !string->dynamic_owners && string->owned_count == 1 && image->owned_offsets &&
        string->first_owned < image->owned_count && !image->owned_offsets[string->first_owned];
}

static inline bool xrt_value_image_payloadless_sum(const XrtValueImageType *row) {
    return row->kind == XRT_VALUE_SUM && xrt_value_image_type_owner_free(row) &&
        !row->field_count && !row->sum_tag && row->sum_payload == row->sum_tag_size &&
        xrt_payloadless_sum_layout(row->variant_count, row->sum_tag_size, row->size, row->alignment);
}

/* The only forward value dependency is the Array in this adjacent pair.
 * The sum must contain a reciprocal field through that same handle. */
static inline bool xrt_value_image_recursive_array_pair(const XrtValueImage *image, uint32_t index) {
    if (!image || !image->types || index >= image->type_count || image->type_count - index < 2) return false;
    const XrtValueImageType *array = &image->types[index];
    if (array->kind != XRT_VALUE_ARRAY_INLINE || array->element != index + 2 || array->flags ||
        array->field_count || array->capture_count || array->parameter_count || array->variant_count) return false;
    const XrtValueImageType *sum = &image->types[index + 1];
    if (sum->kind != XRT_VALUE_SUM || sum->flags || !sum->dynamic_owners || !image->slots ||
        sum->first_field > image->slot_count || sum->field_count > image->slot_count - sum->first_field) return false;
    for (uint32_t f = 0; f < sum->field_count; ++f)
        if (image->slots[sum->first_field + f].type == index + 1) return true;
    return false;
}

static inline bool xrt_value_image_ordinary_class(const XrtValueImage *image, uint32_t id) {
    const XrtValueImageType *type = &image->types[id - 1];
    return type->kind == XRT_VALUE_CLASS && !type->class_storage && type->element && type->element < id &&
        image->types[type->element - 1].kind == XRT_VALUE_RECORD &&
        type->size == sizeof(XrtManagedHeader *) && type->alignment == _Alignof(XrtManagedHeader *) &&
        type->owned_count == 1 && !type->dynamic_owners;
}

static inline bool xrt_value_image_sum_fields(const XrtValueImage *image, uint32_t index, bool array_row) {
    if (!image || !image->types || index >= image->type_count) return false;
    const XrtValueImageType *row = &image->types[index];
    if (row->kind != XRT_VALUE_SUM || row->owned_count || !row->field_count ||
        !image->slots || row->first_field > image->slot_count ||
        row->field_count > image->slot_count - row->first_field) return false;
    bool dynamic = false;
    bool paired = index && xrt_value_image_recursive_array_pair(image, index - 1);
    for (uint32_t f = 0; f < row->field_count; ++f) {
        uint32_t type = image->slots[row->first_field + f].type;
        if (!type || type > index) return false;
        const XrtValueImageType *field = &image->types[type - 1];
        bool handle = field->size == sizeof(XrtManagedHeader *) && field->alignment == _Alignof(XrtManagedHeader *);
        bool backedge = paired && type == index && handle;
        bool class_leaf = (paired || array_row) && xrt_value_image_ordinary_class(image, type);
        bool class_array = paired && handle && field->kind == XRT_VALUE_ARRAY_INLINE &&
            field->element && field->element < type && xrt_value_image_ordinary_class(image, field->element);
        bool owned = backedge || class_leaf || class_array || field->kind == XRT_VALUE_STRING ||
            xrt_value_kind_is_scalar_array(field->kind);
        if ((!owned && !xrt_value_array_sum_field(field->kind)) || field->dynamic_owners ||
            field->owned_count != (uint32_t)owned) return false;
        dynamic |= owned;
    }
    return row->dynamic_owners == (uint32_t)dynamic;
}

static inline bool xrt_value_image_array_sum_shape(const XrtValueImage *image, uint32_t index) {
    return xrt_value_image_sum_fields(image, index, true);
}

static inline bool xrt_value_image_array_row_set(const XrtValueImage *image, uint32_t index) {
    if (!image || !image->types || index >= image->type_count) return false;
    const XrtValueImageType *row = &image->types[index];
    if (row->kind == XRT_VALUE_RECORD) return true;
    if (row->kind == XRT_VALUE_CLASS) return xrt_value_image_ordinary_class(image, index + 1);
    if (!row->flags && xrt_value_image_payloadless_sum(row)) return true;
    return !row->flags && xrt_value_image_array_sum_shape(image, index) &&
        (!index || !xrt_value_image_recursive_array_pair(image, index - 1));
}

static inline bool xrt_value_image_class_optional_enum(const XrtValueImage *image, const XrtValueImageType *type) {
    if (type->kind != XRT_VALUE_NULLABLE || type->owned_count ||
        type->nullable_tag || !type->nullable_element ||
        type->nullable_element > (size_t)(type - image->types)) return false;
    uint32_t index = type->nullable_element - 1;
    const XrtValueImageType *child = &image->types[index];
    return (xrt_value_image_payloadless_sum(child) || xrt_value_image_sum_fields(image, index, false)) &&
        type->dynamic_owners == child->dynamic_owners && type->nullable_payload == child->alignment &&
        type->alignment == child->alignment && type->nullable_payload <= type->size &&
        type->size - type->nullable_payload == child->size;
}

static inline bool xrt_value_image_unit_result(const XrtValueImage *image, uint32_t index) {
    const XrtValueImageType *row = &image->types[index];
    if (row->kind != XRT_VALUE_SUM || row->flags || row->owned_count || row->dynamic_owners != 1 ||
        row->field_count != 1 || !image->slots || row->first_field >= image->slot_count ||
        row->variant_count != XR_XIR_TASK_RESULT_COUNT || !image->variants ||
        row->first_variant > image->variant_count || image->variant_count - row->first_variant < row->variant_count)
        return false;
    const XrtValueImageSlot *slot = &image->slots[row->first_field];
    if (slot->flags || slot->name_length || slot->offset != row->sum_payload || !slot->type || slot->type > index)
        return false;
    const XrtValueImageType *child = &image->types[slot->type - 1];
    if (child->kind != XRT_VALUE_ERASED_ERROR || child->size != sizeof(XrtManagedHeader *) ||
        child->alignment != _Alignof(XrtManagedHeader *) || child->owned_count != 1 || child->dynamic_owners)
        return false;
    XrtValueSumVariantSpec variants[XR_XIR_TASK_RESULT_COUNT];
    for (unsigned n = 0; n < XR_XIR_TASK_RESULT_COUNT; ++n) {
        XrtValueImageVariant v = image->variants[row->first_variant + n];
        variants[n] = (XrtValueSumVariantSpec){v.first_field, v.field_count};
    }
    return xrt_value_unit_result_layout(row->size, row->alignment, row->sum_tag, row->sum_tag_size,
        row->sum_payload, variants);
}

static inline bool xrt_value_image_inline_array_element(const XrtValueImage *image, uint32_t index) {
    if (!image || !image->types || index >= image->type_count) return false;
    const XrtValueImageType *row = &image->types[index];
    return xrt_value_inline_array_element_supported(row->kind, row->class_storage) ||
        xrt_value_image_json_scalar_shape(image, index) || xrt_value_image_path_segment(image, index) ||
        xrt_value_image_payloadless_sum(row) || xrt_value_image_array_sum_shape(image, index) ||
        xrt_value_image_unit_result(image, index) ||
        xrt_value_image_nested_array_element(image, index) || xrt_value_image_nullable_array_element(image, index);
}

static inline bool xrt_value_image_nested_display(const XrtValueImageType *type) {
    return xrt_value_kind_is_display_leaf(type->kind) ||
        ((type->kind == XRT_VALUE_TUPLE || type->kind == XRT_VALUE_NULLABLE) &&
            (type->flags & XRT_VALUE_INLINE_DISPLAY));
}

/* Call after verifying the row's vector spans and its earlier dependencies. */
static inline bool xrt_value_image_inline_display_shape(const XrtValueImage *image, uint32_t index) {
    const XrtValueImageType *row = &image->types[index];
    if (row->kind == XRT_VALUE_SUM) return xrt_value_image_json_scalar_shape(image, index);
    if (row->kind == XRT_VALUE_NULLABLE) {
        if (!row->nullable_element || row->nullable_element > index) return false;
        const XrtValueImageType *child = &image->types[row->nullable_element - 1];
        return xrt_value_image_nested_display(child);
    }
    if (row->kind != XRT_VALUE_TUPLE) return false;
    for (uint32_t field = 0; field < row->field_count; ++field) {
        uint32_t type = image->slots[row->first_field + field].type;
        if (!type || type > index) return false;
        const XrtValueImageType *child = &image->types[type - 1];
        if (!xrt_value_image_nested_display(child)) return false;
    }
    return true;
}

typedef struct XrtValueImagePlans XrtValueImagePlans;
typedef struct XrtBoundInlineArray {
    const XrtValuePlan *element;
    XrtManagedOps *ops;
} XrtBoundInlineArray;
typedef struct XrtBoundJsonMap {
    const XrtValuePlan *element;
    XrtManagedOps *ops, *boxes;
} XrtBoundJsonMap;
XR_FUNC XrtManagedStatus xrt_value_image_json_map(const XrtValueImagePlans *, uint32_t id, XrtBoundJsonMap *);
typedef struct XrtBoundRecordMap {
    const XrtValuePlan *element;
    XrtManagedOps *ops, *boxes;
} XrtBoundRecordMap;
XR_FUNC XrtManagedStatus xrt_value_image_record_map(const XrtValueImagePlans *, uint32_t id, XrtBoundRecordMap *);
typedef struct XrtBoundClass {
    const XrtValuePlan *plan;
    XrtManagedOps *ops;
} XrtBoundClass;
/* Descriptors remain immutable through binding. Code is an independent real
 * lease for the image's executable code and raw descriptions, never Layout,
 * State, Ops or runtime plans. Binding takes a temporary lease before provider
 * calls; only Function/Environment plans retain it after complete receiving
 * copies. A static C image needs no synthetic lease. No entry is invoked here.
 * All metadata, including temporary vectors, uses the supplied billing owner.
 * Failure leaves *empty unchanged. An entirely empty image succeeds without
 * allocation and leaves *empty NULL. A live set is move-only. */
/* Validate external borrowed images before VM admission. */
XR_FUNC XrtManagedStatus xrt_value_image_admit(XrtBillingOwner *, const XrtValueImage *);
XR_FUNC XrtManagedStatus xrt_value_image_bind(XrtBillingOwner *, const XrtValueImage *,
    XrtManagedLease code, XrtValueImagePlans **empty);
/* The caller authenticates an owned JSON value against this exact code and
 * image. Retain its plan so newly bound array and map Ops receive the original
 * recursive backing. Every other image row is bound normally. */
XR_FUNC XrtManagedStatus xrt_value_image_bind_owned_json(XrtBillingOwner *,
    const XrtValueImage *, XrtManagedLease, uint32_t type, const XrtValuePlan *capture,
    XrtValueImagePlans **empty);
XR_FUNC void xrt_value_image_drop(XrtValueImagePlans **owned);
XR_FUNC uint32_t xrt_value_image_count(const XrtValueImagePlans *);
/* A returned plan borrows the live set. Retain it before retiring that set.
 * The one-based id belongs to this exact image, not another module's pool. */
XR_FUNC XrtManagedStatus xrt_value_image_get(const XrtValueImagePlans *, uint32_t id,
    const XrtValuePlan **empty);
/* Both references borrow the live image. Non-Array rows and the closed scalar
 * families do not have an inline backing descriptor. */
XR_FUNC XrtManagedStatus xrt_value_image_inline_array(const XrtValueImagePlans *, uint32_t id,
    XrtBoundInlineArray *empty);
/* The bound class contains its exact immutable nominal plan and backing Ops.
 * Either can be retained separately from this receiving image. */
XR_FUNC XrtManagedStatus xrt_value_image_class(const XrtValueImagePlans *, uint32_t id,
    XrtBoundClass *empty);
#endif // XNATIVE_VALUE_IMAGE_H
