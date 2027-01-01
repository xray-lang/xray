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
#include "../../../include/xray_native_array.h"
#include "xnative_value_plan.h"
#include "shared/xnative_declaration.h"

#include <string.h>

/* Whether row INDEX may name type ID. A row names earlier rows. One that points
 * at its contents may also name a later row of its own group. */
static inline bool xrt_value_image_dependency(const XrtValueImage *image, uint32_t index, uint32_t id) {
    const XrtValueImageType *row = &image->types[index];
    return id <= index || (xrt_value_kind_defers_contents(row->kind) && id <= row->group_last);
}
/* The rows of a group are adjacent and all name the last one. */
static inline bool xrt_value_image_group_valid(const XrtValueImage *image, uint32_t index) {
    const uint32_t last = image->types[index].group_last;
    if (!last) return true;
    return last > index && last <= image->type_count && image->types[last - 1].group_last == last &&
        (index + 1 == last ? index && image->types[index - 1].group_last == last :
            image->types[index + 1].group_last == last);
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
/* The Weak class row: one immutable field named _target that holds a class
 * instance, no parent, no storage. */
static inline bool xrt_value_image_weak_shape(const XrtValueImage *image,uint32_t type) {
    if (!image || !image->types || !image->slots || !image->names || !type || type>image->type_count) return false;
    const XrtValueImageType *weak=&image->types[type-1];
    if (weak->kind!=XRT_VALUE_CLASS || weak->flags!=XRT_VALUE_WEAK_REFERENCE || weak->class_storage ||
        weak->class_parent || !weak->element || weak->element>image->type_count) return false;
    const XrtValueImageType *row=&image->types[weak->element-1];
    if (row->kind!=XRT_VALUE_RECORD || row->field_count!=1 || row->owned_count!=1 || row->dynamic_owners ||
        row->size!=sizeof(XrtManagedHeader *) || row->first_field>=image->slot_count) return false;
    const XrtValueImageSlot *field=&image->slots[row->first_field];
    return !field->flags && field->type && field->type<=image->type_count && field->name_length==sizeof("_target")-1 &&
        field->name_offset<=image->name_bytes && field->name_length<=image->name_bytes-field->name_offset &&
        !memcmp(image->names+field->name_offset,"_target",field->name_length) &&
        image->types[field->type-1].kind==XRT_VALUE_CLASS;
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
 * element equality. No such chain passes through a group, so indices decrease. */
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

/* A row that is itself an Array. The type of that Array admits its elements. */
static inline bool xrt_value_image_nested_array_element(const XrtValueImage *image, uint32_t index) {
    if (!image || !image->types || index >= image->type_count) return false;
    const XrtValueImageType *row = &image->types[index];
    if (row->size != sizeof(XrtManagedHeader *) || row->alignment != _Alignof(XrtManagedHeader *) ||
        row->dynamic_owners || row->owned_count != 1 || !image->owned_offsets ||
        row->first_owned >= image->owned_count || image->owned_offsets[row->first_owned]) return false;
    return row->kind == XRT_VALUE_ARRAY_INLINE ? row->element && row->element <= image->type_count :
        xrt_value_kind_is_scalar_array(row->kind) && !row->element;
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
    if (collection->kind == XRT_VALUE_MAP_STRING_I64 || xrt_value_json_scalar_array_kind(collection->kind))
        return !collection->element;
    if (collection->kind == XRT_VALUE_MAP) return collection->key != 0;
    return collection->kind == XRT_VALUE_ARRAY_INLINE &&
        collection->element && collection->element <= image->type_count &&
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

static inline bool xrt_value_image_ordinary_class(const XrtValueImage *image, uint32_t id) {
    const XrtValueImageType *type = &image->types[id - 1];
    return type->kind == XRT_VALUE_CLASS && !type->class_storage && type->element &&
        xrt_value_image_dependency(image, id - 1, type->element) &&
        image->types[type->element - 1].kind == XRT_VALUE_RECORD &&
        type->size == sizeof(XrtManagedHeader *) && type->alignment == _Alignof(XrtManagedHeader *) &&
        type->owned_count == 1 && !type->dynamic_owners;
}

/* An instance that tasks may share: no base class, and no assignable field but
 * a guarded one. The
 * fields' own types were admitted with the class that the compiler emitted. */
static inline bool xrt_value_image_shared_class(const XrtValueImage *image, uint32_t id) {
    if (!image || !image->types || !id || id > image->type_count || !xrt_value_image_ordinary_class(image, id) ||
        image->types[id - 1].class_parent) return false;
    const XrtValueImageType *row = &image->types[image->types[id - 1].element - 1];
    if (row->field_count && (!image->slots || row->first_field >= image->slot_count ||
        row->field_count > image->slot_count - row->first_field)) return false;
    for (uint32_t i = 0; i < row->field_count; ++i)
        if (image->slots[row->first_field + i].flags == XRT_VALUE_FIELD_MUTABLE) return false;
    return true;
}

/* A C function is an entry without an owner, so no other value keeps one. */
static inline bool xrt_value_image_function(const XrtValueImageType *row) {
    return row->kind == XRT_VALUE_FUNCTION && !(row->flags & XRT_VALUE_C_ABI);
}

/* Rows with a checked replacement operation, including single-owner rows. */
static inline bool xrt_value_image_array_row_set(const XrtValueImage *image, uint32_t index) {
    if (!image || !image->types || index >= image->type_count) return false;
    const XrtValueImageType *row = &image->types[index];
    if (row->kind == XRT_VALUE_CLASS) return xrt_value_image_ordinary_class(image, index + 1);
    if (row->kind == XRT_VALUE_SUM) return !row->flags || xrt_value_image_json_scalar_shape(image, index);
    return xrt_value_image_nested_array_element(image, index) || xrt_value_kind_is_map_or_set(row->kind) ||
        xrt_value_kind_is_array_handle(row->kind) || xrt_value_kind_has_fields(row->kind) || row->kind == XRT_VALUE_NULLABLE ||
        row->kind == XRT_VALUE_FIXED_INT || xrt_value_image_function(row);
}

static inline bool xrt_value_image_inline_array_element(const XrtValueImage *image, uint32_t index) {
    if (!image || !image->types || index >= image->type_count) return false;
    const XrtValueImageType *row = &image->types[index];
    return xrt_value_inline_array_element_supported(row->kind, row->class_storage) || row->kind == XRT_VALUE_SUM ||
        row->kind == XRT_VALUE_NULLABLE || xrt_value_image_function(row) ||
        xrt_value_image_nested_array_element(image, index);
}

/* Whether the value in row ID, which lies before row INDEX, has a text. */
static inline bool xrt_value_image_nested_display(const XrtValueImage *image, uint32_t id, uint32_t index) {
    if (!id || id > index) return false;
    const XrtValueImageType *type = &image->types[id - 1];
    return xrt_value_kind_is_display_leaf(type->kind) || type->kind == XRT_VALUE_MAP_STRING_I64 ||
        xrt_backing_array_kind_from_value(type->kind) != XRT_BACKING_ARRAY_COUNT ||
        (type->kind != XRT_VALUE_SUM && (type->flags & XRT_VALUE_INLINE_DISPLAY));
}

/* Call after verifying the row's vector spans and its earlier dependencies. */
static inline bool xrt_value_image_inline_display_shape(const XrtValueImage *image, uint32_t index) {
    const XrtValueImageType *row = &image->types[index];
    if (row->kind == XRT_VALUE_SUM) return xrt_value_image_json_scalar_shape(image, index);
    if (row->kind == XRT_VALUE_NULLABLE) return xrt_value_image_nested_display(image, row->nullable_element, index);
    if (row->kind == XRT_VALUE_ARRAY_INLINE || xrt_value_kind_is_hash(row->kind))
        return xrt_value_image_nested_display(image, row->element, index) &&
            (row->kind != XRT_VALUE_MAP || xrt_value_image_nested_display(image, row->key, index));
    if (row->kind != XRT_VALUE_TUPLE) return false;
    for (uint32_t field = 0; field < row->field_count; ++field)
        if (!xrt_value_image_nested_display(image, image->slots[row->first_field + field].type, index)) return false;
    return true;
}

typedef struct XrtValueImagePlans XrtValueImagePlans;
typedef struct XrtBoundInlineArray {
    const XrtValuePlan *element;
    XrtManagedOps *ops;
} XrtBoundInlineArray;
/* The borrowed Ops of a Map or Set type. */
XR_FUNC XrtManagedStatus xrt_value_image_hash(const XrtValueImagePlans *, uint32_t id, XrtManagedOps **empty);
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
