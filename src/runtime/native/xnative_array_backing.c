/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_array_backing.c - Typed scalar and inline rows in one Array backing
 *
 * KEY CONCEPT:
 *   Failed construction leaves its installed owners in the pending allocation
 *   for the common iterative ownership walker to retire.
 */
#include "xnative_array_backing.h"
#include "xnative_place.h"
#include "base/xchecks.h"
#include "shared/xr_byte_array_append_core.h"
#include "shared/xr_text_kernel.h"
#include <stdalign.h>
#include <string.h>

typedef struct ArrayInput {
    XrtBackingArrayKind kind;
    const void *values;
    const XrtArrayBacking *copy;
    size_t count, capacity;
} ArrayInput;

static XrtManagedHeader *array_child(const XrtArrayBacking *array, size_t index) {
    XrtManagedHeader *child = NULL;
    memcpy(&child, array->elements + index * sizeof(child), sizeof(child));
    return child;
}
static XrtManagedStatus array_fill(XrtArrayBacking *array, ArrayInput input, size_t stride) {
    if (input.kind == XRT_BACKING_ARRAY_RUNE && !input.copy) {
        const uint64_t *values = input.values;
        for (size_t i = 0; i < input.count; ++i) {
            if (!xr_text_rune_is_scalar(values[i])) return XRT_MANAGED_ARGUMENT;
            uint32_t rune = (uint32_t)values[i];
            memcpy(array->elements + i * stride, &rune, sizeof(rune));
        }
    } else if (input.kind != XRT_BACKING_ARRAY_STRING) {
        const void *bytes = input.copy ? input.copy->elements : input.values;
        if (input.kind == XRT_BACKING_ARRAY_BOOL)
            for (size_t i = 0; i < input.count; ++i)
                if (((const uint8_t *)bytes)[i] > 1) return XRT_MANAGED_ARGUMENT;
        if (input.count) memmove(array->elements, bytes, input.count * stride);
    } else {
        XrtStringBacking *const *strings = input.values;
        for (size_t i = 0; i < input.count; ++i) {
            XrtManagedHeader *child = input.copy ? array_child(input.copy, i) : &strings[i]->managed;
            if (!xrt_managed_retain(child)) return XRT_MANAGED_REFCOUNT;
            memcpy(array->elements + i * stride, &child, sizeof(child));
            array->length = i + 1;
        }
    }
    return XRT_MANAGED_OK;
}
static size_t array_bytes(size_t prefix, size_t stride, size_t capacity) {
    return capacity <= (SIZE_MAX - prefix) / stride
        ? prefix + capacity * stride : 0;
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_growth_capacity(size_t prefix, size_t current,
    size_t required, size_t stride, size_t *output) {
    if (!stride || !output) return XRT_MANAGED_ARGUMENT;
    size_t maximum = (SIZE_MAX - prefix) / stride;
    if (maximum > INT64_MAX) maximum = INT64_MAX;
    if (required > maximum) return XRT_MANAGED_OVERFLOW;
    size_t capacity = current;
    if (capacity < required) {
        capacity = required ? 4 : 0;
        while (capacity < required) {
            if (capacity > maximum / 2) { capacity = required; break; }
            capacity *= 2;
        }
    }
    if (capacity > maximum) return XRT_MANAGED_OVERFLOW;
    *output = capacity;
    return XRT_MANAGED_OK;
}
static XrtManagedStatus array_prepare(XrtManagedFrame *frame, size_t slot,
    XrtManagedOps *ops, size_t bytes, size_t capacity, XrtManagedHeader **payload) {
    XrtManagedStatus status = xrt_managed_slot_prepare(frame, slot, ops, bytes, payload);
    XR_CHECK(status != XRT_MANAGED_OK || ((const XrtArrayBacking *)*payload)->capacity == capacity,
        "Array capacity comes from its actual allocated stride");
    return status;
}
static XrtManagedStatus array_finish(XrtManagedFrame *frame, size_t slot, XrtArrayBacking *array,
    size_t count, XrtManagedStatus status) {
    if (status == XRT_MANAGED_OK) {
        array->length = count;
        status = xrt_managed_slot_commit(frame, slot);
    }
    if (status != XRT_MANAGED_OK)
        XR_CHECK(xrt_managed_slot_abort(frame, slot) == XRT_MANAGED_OK, "failed Array construction retires every pending tail owner");
    return status;
}
static XrtManagedStatus array_create(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, ArrayInput input) {
    size_t stride = xrt_backing_array_stride(input.kind);
    if (!types || !stride || !types->arrays[input.kind] || input.count > input.capacity ||
        (!input.copy && input.count && !input.values)) return XRT_MANAGED_ARGUMENT;
    size_t bytes = array_bytes(sizeof(XrtArrayBacking), stride, input.capacity);
    if (!bytes) return XRT_MANAGED_OVERFLOW;
    if (input.kind == XRT_BACKING_ARRAY_STRING && !input.copy) {
        XrtStringBacking *const *strings = input.values;
        for (size_t i = 0; i < input.count; ++i)
            if (!strings[i]) return XRT_MANAGED_ARGUMENT;
    }
    XrtManagedHeader *payload = NULL;
    XrtManagedStatus status = array_prepare(frame, slot, types->arrays[input.kind], bytes, input.capacity, &payload);
    if (status != XRT_MANAGED_OK) return status;
    XrtArrayBacking *array = (XrtArrayBacking *)payload;
    return array_finish(frame, slot, array, input.count, array_fill(array, input, stride));
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_i64_create(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, const int64_t *values, size_t count, size_t capacity) {
    return array_create(frame, slot, types, (ArrayInput){XRT_BACKING_ARRAY_I64, values, NULL, count, capacity});
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_scalar_prepare(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, XrtBackingArrayKind kind, size_t count, XrtManagedHeader **pending) {
    size_t stride = xrt_backing_array_stride(kind);
    if (!types || !stride || kind == XRT_BACKING_ARRAY_STRING || !types->arrays[kind])
        return XRT_MANAGED_ARGUMENT;
    size_t bytes = array_bytes(sizeof(XrtArrayBacking), stride, count);
    if (!bytes || count > INT64_MAX) return XRT_MANAGED_OVERFLOW;
    return array_prepare(frame, slot, types->arrays[kind], bytes, count, pending);
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_string_map_prepare(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, size_t count, XrtManagedHeader **pending) {
    if (!types || !types->arrays[XRT_BACKING_ARRAY_STRING]) return XRT_MANAGED_ARGUMENT;
    size_t bytes = array_bytes(sizeof(XrtArrayBacking), sizeof(XrtManagedHeader *), count);
    if (!bytes || count > INT64_MAX) return XRT_MANAGED_OVERFLOW;
    XrtManagedStatus status = array_prepare(frame, slot, types->arrays[XRT_BACKING_ARRAY_STRING], bytes, count, pending);
    if (status != XRT_MANAGED_OK) return status;
    XrtArrayBacking *array = (XrtArrayBacking *)*pending;
    XrtManagedHeader *empty = NULL;
    /* Until the scheduler joins, the private tail may contain holes. The
     * normal abort walker owns every installed pointer and skips nulls. */
    for (size_t i = 0; i < count; ++i)
        memcpy(array->elements + i * sizeof(empty), &empty, sizeof(empty));
    array->length = count;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_with_capacity_create(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, XrtBackingArrayKind kind, int64_t capacity) {
    if (!types || capacity < 0) return XRT_MANAGED_ARGUMENT;
    if ((uint64_t)capacity > SIZE_MAX) return XRT_MANAGED_OVERFLOW;
    size_t rows = (size_t)capacity;
    switch (kind) {
    case XRT_BACKING_ARRAY_I64: return xrt_array_backing_i64_create(frame, slot, types, NULL, 0, rows);
    case XRT_BACKING_ARRAY_STRING: return xrt_array_backing_string_create(frame, slot, types, NULL, 0, rows);
    case XRT_BACKING_ARRAY_U8: return xrt_array_backing_u8_create(frame, slot, types, NULL, 0, rows);
    case XRT_BACKING_ARRAY_U64: return xrt_array_backing_u64_create(frame, slot, types, NULL, 0, rows);
    case XRT_BACKING_ARRAY_U32: return xrt_array_backing_u32_create(frame, slot, types, NULL, 0, rows);
    case XRT_BACKING_ARRAY_F64: return xrt_array_backing_f64_create(frame, slot, types, NULL, 0, rows);
    case XRT_BACKING_ARRAY_BOOL: return xrt_array_backing_bool_create(frame, slot, types, NULL, 0, rows);
    case XRT_BACKING_ARRAY_RUNE: return xrt_array_backing_rune_create(frame, slot, types, NULL, 0, rows);
    default: return XRT_MANAGED_ARGUMENT;
    }
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_string_create(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, XrtStringBacking *const *values, size_t count, size_t capacity) {
    return array_create(frame, slot, types, (ArrayInput){XRT_BACKING_ARRAY_STRING, values, NULL, count, capacity});
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_u8_create(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, const uint8_t *values, size_t count, size_t capacity) {
    return array_create(frame, slot, types, (ArrayInput){XRT_BACKING_ARRAY_U8, values, NULL, count, capacity});
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_u64_create(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, const uint64_t *values, size_t count, size_t capacity) {
    return array_create(frame, slot, types, (ArrayInput){XRT_BACKING_ARRAY_U64, values, NULL, count, capacity});
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_u32_create(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, const uint32_t *values, size_t count, size_t capacity) {
    return array_create(frame, slot, types, (ArrayInput){XRT_BACKING_ARRAY_U32, values, NULL, count, capacity});
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_f64_create(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, const double *values, size_t count, size_t capacity) {
    return array_create(frame, slot, types, (ArrayInput){XRT_BACKING_ARRAY_F64, values, NULL, count, capacity});
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_bool_create(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, const uint8_t *values, size_t count, size_t capacity) {
    return array_create(frame, slot, types, (ArrayInput){XRT_BACKING_ARRAY_BOOL, values, NULL, count, capacity});
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_rune_create(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, const uint64_t *values, size_t count, size_t capacity) {
    if (count > SIZE_MAX / sizeof(*values)) return XRT_MANAGED_OVERFLOW;
    return array_create(frame, slot, types, (ArrayInput){XRT_BACKING_ARRAY_RUNE, values, NULL, count, capacity});
}

/* These callbacks identify the Array producer, even when another physical
 * object independently owns a lease on the same inline plan. */
static bool array_element_retain(void *element) {
    XrtValuePlanSpec shape;
    return xrt_value_plan_view(element, &shape) == XRT_MANAGED_OK &&
        (xrt_value_plan_inline_array_element(&shape) || xrt_value_plan_is_recursive_array_sum(element)) &&
        shape.size && xrt_value_plan_retain(element);
}
static void array_element_drop(void *element) { xrt_value_plan_drop(element); }

static size_t array_inline_head_size(size_t alignment) {
    return (sizeof(XrtArrayBacking) + alignment - 1) & ~(alignment - 1);
}

static unsigned char *array_inline_dynamic_rows(XrtManagedHeader *owner, const XrtValuePlan *plan, size_t *stride) {
    XrtValuePlanSpec element;
    XR_CHECK(xrt_value_plan_view(plan, &element) == XRT_MANAGED_OK && element.dynamic_owners,
        "dynamic Array Ops own an element plan");
    *stride = element.size;
    return (unsigned char *)owner + array_inline_head_size(element.alignment);
}

static void array_inline_dynamic_drop(XrtManagedHeader *owner, void *plan) {
    const XrtArrayBacking *array = (const XrtArrayBacking *)owner;
    size_t stride;
    unsigned char *row = array_inline_dynamic_rows(owner, plan, &stride);
    /* Construction can abort after retaining rows but before publishing length. */
    for (size_t i = 0; i < array->capacity; ++i)
        xrt_value_drop(plan, row + i * stride);
}

static XrtManagedStatus array_inline_dynamic_owners(XrtManagedHeader *owner, void *plan,
    XrtManagedOwnerVisitor visit, void *context) {
    const XrtArrayBacking *array = (const XrtArrayBacking *)owner;
    if (array->length > array->capacity) return XRT_MANAGED_ARGUMENT;
    size_t stride;
    unsigned char *row = array_inline_dynamic_rows(owner, plan, &stride);
    for (size_t i = 0; i < array->length; ++i) {
        XrtManagedStatus status = xrt_value_additional_owners_traverse(plan, row + i * stride, visit, context);
        if (status != XRT_MANAGED_OK) return status;
    }
    return XRT_MANAGED_OK;
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_inline_bind(XrtBillingOwner *billing,
    const XrtValuePlan *element, XrtManagedOps **empty) {
    XrtValuePlanSpec shape;
    if (!billing || !empty || *empty || xrt_value_plan_view(element, &shape) != XRT_MANAGED_OK ||
        (!xrt_value_plan_inline_array_element(&shape) && !xrt_value_plan_is_recursive_array_sum(element)) || !shape.size)
        return XRT_MANAGED_ARGUMENT;
    size_t alignment = shape.alignment > alignof(XrtArrayBacking) ? shape.alignment : alignof(XrtArrayBacking);
    XrtRuntimeTypeSpec spec = {
        .fixed_size = array_inline_head_size(alignment), .alignment = alignment,
        .capacity_offset = offsetof(XrtArrayBacking, capacity), .stride = shape.size,
        .code = {(void *)element, array_element_retain, array_element_drop},
        .tail_child_offsets = shape.owned_offsets, .tail_child_count = shape.owned_count
    };
    XrtRuntimeTypePlan *plan = NULL;
    XrtManagedStatus status;
    if (shape.json_scalar && shape.dynamic_owners) {
        spec.tail_child_offsets = &shape.sum.payload_offset;
        spec.tail_child_count = 1;
        status = xrt_runtime_type_plan_new_tagged(billing, &spec, xrt_value_json_owned_lane, &plan);
    } else if (shape.dynamic_owners) {
        spec.drop_payload = array_inline_dynamic_drop;
        status = xrt_runtime_type_plan_new_dynamic(billing, &spec, array_inline_dynamic_owners, &plan);
    } else {
        status = xrt_runtime_type_plan_new_value(billing, &spec, SIZE_MAX, &plan);
    }
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(billing, plan, empty);
    xrt_runtime_type_plan_drop(plan);
    return status;
}

static size_t json_array_stride(void) {
    const size_t payload = alignof(uint64_t);
    return xrt_value_sum_size(payload + sizeof(uint64_t), payload);
}

static XrtManagedHeader *json_array_row_owner(const unsigned char *row) {
    XrtManagedHeader *owner = NULL;
    if (xrt_value_json_owns(row[0])) memcpy(&owner, row + alignof(uint64_t), sizeof(owner));
    return owner;
}

XR_FUNCDEF void xrt_array_json_inputs_drop(XrtJsonArrayInputs *inputs) {
    const size_t stride = json_array_stride();
    while (inputs->count)
        xrt_managed_drop(json_array_row_owner(inputs->rows + --inputs->count * stride));
    inputs->rows = NULL;
}

XR_FUNCDEF XrtManagedStatus xrt_array_json_inputs_pin(const void *rows, size_t count,
    XrtJsonArrayInputs *inputs) {
    const size_t stride = json_array_stride();
    if (inputs->rows || inputs->count || (count && (!rows || (uintptr_t)rows % alignof(uint64_t))))
        return XRT_MANAGED_ARGUMENT;
    if (count > SIZE_MAX / stride) return XRT_MANAGED_OVERFLOW;
    inputs->rows = rows;
    while (inputs->count < count) {
        const unsigned char *row = inputs->rows + inputs->count * stride;
        XrtManagedHeader *owner = json_array_row_owner(row);
        if (!xrt_value_json_input_valid(NULL, row)) {
            xrt_array_json_inputs_drop(inputs);
            return XRT_MANAGED_ARGUMENT;
        }
        if (owner && !xrt_managed_retain(owner)) {
            xrt_array_json_inputs_drop(inputs);
            return XRT_MANAGED_REFCOUNT;
        }
        ++inputs->count;
    }
    return XRT_MANAGED_OK;
}

static XrtManagedStatus array_inline_type(XrtManagedOps *ops, const XrtRuntimeTypeSpec **layout,
    XrtValuePlanSpec *element) {
    XrtManagedStatus status = xrt_managed_ops_producer_borrow(ops, array_element_retain, array_element_drop, layout);
    if (status == XRT_MANAGED_OK) {
        status = xrt_value_plan_view((*layout)->code.context, element);
        XR_CHECK(status == XRT_MANAGED_OK, "Array Ops keeps the bound element plan alive");
    }
    return status;
}

static XrtManagedStatus array_inline_json_create(XrtManagedFrame *frame, size_t slot, XrtManagedOps *ops,
    const XrtRuntimeTypeSpec *spec, size_t capacity, XrtJsonArrayInputs *inputs) {
    if (inputs->count > capacity) return XRT_MANAGED_ARGUMENT;
    for (size_t row = 0; row < inputs->count; ++row)
        if (!xrt_value_json_input_valid(spec->code.context, inputs->rows + row * spec->stride))
            return XRT_MANAGED_ARGUMENT;
    size_t bytes = array_bytes(spec->fixed_size, spec->stride, capacity);
    if (!bytes) return XRT_MANAGED_OVERFLOW;
    XrtManagedHeader *payload = NULL;
    XrtManagedStatus status = array_prepare(frame, slot, ops, bytes, capacity, &payload);
    if (status != XRT_MANAGED_OK) return status;
    size_t count = inputs->count;
    if (count) memcpy((unsigned char *)payload + spec->fixed_size, inputs->rows, count * spec->stride);
    /* The pending backing has taken the pins, even if publishing it fails. */
    *inputs = (XrtJsonArrayInputs){0};
    return array_finish(frame, slot, (XrtArrayBacking *)payload, count, XRT_MANAGED_OK);
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_json_create_pinned(XrtManagedFrame *frame, size_t slot,
    XrtManagedOps *ops, size_t capacity, XrtJsonArrayInputs *inputs) {
    const XrtRuntimeTypeSpec *spec = NULL;
    XrtValuePlanSpec element;
    XrtManagedStatus status = array_inline_type(ops, &spec, &element);
    if (status != XRT_MANAGED_OK) return status;
    if (!element.json_scalar || !element.dynamic_owners) return XRT_MANAGED_ARGUMENT;
    return array_inline_json_create(frame, slot, ops, spec, capacity, inputs);
}

static XrtManagedStatus array_inline_dynamic_create(XrtManagedFrame *frame, size_t slot, XrtManagedOps *ops,
    const XrtRuntimeTypeSpec *spec, const unsigned char *rows, size_t count, size_t capacity, size_t bytes) {
    const XrtValuePlan *plan = spec->code.context;
    size_t pinned = 0;
    XrtManagedStatus status = XRT_MANAGED_OK;
    for (size_t row = 0; row < count && status == XRT_MANAGED_OK; ++row)
        status = xrt_value_pin_owners(plan, rows + row * spec->stride, &pinned);
    XrtManagedHeader *payload = NULL;
    if (status == XRT_MANAGED_OK) status = array_prepare(frame, slot, ops, bytes, capacity, &payload);
    if (status != XRT_MANAGED_OK) {
        for (size_t row = 0; row < count && pinned; ++row)
            xrt_value_unpin_prefix(plan, rows + row * spec->stride, &pinned);
        XR_CHECK(!pinned, "Array input pins retire exactly once");
        return status;
    }
    if (count) memcpy((unsigned char *)payload + spec->fixed_size, rows, count * spec->stride);
    return array_finish(frame, slot, (XrtArrayBacking *)payload, count, XRT_MANAGED_OK);
}

static bool array_inline_collection_row_valid(const XrtValuePlanSpec *shape, const void *row) {
    XrtManagedHeader *owner = NULL;
    memcpy(&owner, row, sizeof(owner));
    if (shape->kind == XRT_VALUE_ARRAY_INLINE)
        return xrt_array_backing_inline_matches(owner, shape->element);
    return xrt_backing_collection_matches(owner, shape->kind);
}

static bool array_inline_collection_row(const XrtValuePlanSpec *shape) {
    return xrt_value_plan_nested_array_element(shape) || xrt_value_kind_is_scalar_map(shape->kind);
}

static bool array_inline_nullable_row_valid(const XrtValuePlanSpec *shape, XrtValueKind kind,
    const unsigned char *row) {
    uint8_t present = row[shape->nullable.tag_offset];
    if (present > 1) return false;
    const unsigned char *payload = row + shape->nullable.payload_offset;
    if (kind == XRT_VALUE_BOOL) return !present || *payload <= 1;
    if (kind != XRT_VALUE_STRING) return true;
    const XrtManagedHeader *owner = NULL;
    memcpy(&owner, payload, sizeof(owner));
    return present ? xrt_backing_string_matches(owner) : !owner;
}

XR_FUNCDEF bool xrt_array_backing_sum_row_valid(const XrtValuePlanSpec *shape, const unsigned char *row) {
    if (!shape || !row || shape->kind != XRT_VALUE_SUM) return false;
    uint32_t tag = xrt_value_sum_tag(shape, row);
    if (tag >= shape->sum.variant_count) return false;
    XrtValueSumVariantSpec variant = shape->sum.variants[tag];
    for (size_t f = 0; f < variant.field_count; ++f) {
        const XrtValueSlotSpec *field = &shape->fields[variant.field_begin + f];
        XrtValuePlanSpec child;
        if (xrt_value_plan_view(field->type, &child) != XRT_MANAGED_OK ||
            (child.kind == XRT_VALUE_BOOL && row[field->offset] > 1)) return false;
        if (child.kind == XRT_VALUE_STRING || xrt_value_kind_is_scalar_array(child.kind) ||
            child.kind == XRT_VALUE_ARRAY_INLINE || child.kind == XRT_VALUE_CLASS) {
            const XrtManagedHeader *owner;
            memcpy(&owner, row + field->offset, sizeof(owner));
            bool matches = child.kind == XRT_VALUE_STRING ? xrt_backing_string_matches(owner) :
                child.kind == XRT_VALUE_ARRAY_INLINE ? xrt_array_backing_inline_matches(owner, child.element) :
                child.kind == XRT_VALUE_CLASS ? xrt_class_backing_assignable(owner, field->type) :
                xrt_backing_array_matches(owner, xrt_backing_array_kind_from_value(child.kind));
            if (!matches) return false;
        }
    }
    return true;
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_inline_create(XrtManagedFrame *frame, size_t slot,
    XrtManagedOps *ops, const void *rows, size_t count, size_t capacity) {
    const XrtRuntimeTypeSpec *spec = NULL;
    XrtValuePlanSpec element;
    XrtManagedStatus status = array_inline_type(ops, &spec, &element);
    if (status != XRT_MANAGED_OK) return status;
    if (count > capacity || (count && (!rows || (uintptr_t)rows % element.alignment))) return XRT_MANAGED_ARGUMENT;
    size_t bytes = array_bytes(spec->fixed_size, spec->stride, capacity);
    if (!bytes) return XRT_MANAGED_OVERFLOW;
    if (element.json_scalar && element.dynamic_owners) {
        XrtJsonArrayInputs inputs = {0};
        status = xrt_array_json_inputs_pin(rows, count, &inputs);
        if (status == XRT_MANAGED_OK)
            status = array_inline_json_create(frame, slot, ops, spec, capacity, &inputs);
        xrt_array_json_inputs_drop(&inputs);
        return status;
    }
    if (element.kind == XRT_VALUE_SUM && !element.json_scalar) {
        for (size_t row = 0; row < count; ++row)
            if (!xrt_array_backing_sum_row_valid(&element, (const unsigned char *)rows + row * spec->stride))
                return XRT_MANAGED_ARGUMENT;
    }
    if (element.dynamic_owners)
        return array_inline_dynamic_create(frame, slot, ops, spec, rows, count, capacity, bytes);
    if (array_inline_collection_row(&element)) {
        for (size_t row = 0; row < count; ++row)
            if (!array_inline_collection_row_valid(&element, (const unsigned char *)rows + row * spec->stride))
                return XRT_MANAGED_ARGUMENT;
    }
    XrtValueKind nullable = xrt_value_plan_nullable_array_payload(&element);
    if (nullable != XRT_VALUE_KIND_COUNT) {
        for (size_t row = 0; row < count; ++row)
            if (!array_inline_nullable_row_valid(&element, nullable, (const unsigned char *)rows + row * spec->stride))
                return XRT_MANAGED_ARGUMENT;
    }
    if (element.kind == XRT_VALUE_CLASS) {
        /* Class rows own the same object under the Array's exact class plan. */
        for (size_t row = 0; row < count; ++row) {
            XrtManagedHeader *object = NULL;
            memcpy(&object, (const unsigned char *)rows + row * spec->stride, sizeof(object));
            if (!xrt_class_backing_assignable(object, spec->code.context)) return XRT_MANAGED_ARGUMENT;
        }
    }
    XrtManagedHeader *payload = NULL;
    status = array_prepare(frame, slot, ops, bytes, capacity, &payload);
    if (status != XRT_MANAGED_OK) return status;
    XrtArrayBacking *array = (XrtArrayBacking *)payload;
    for (size_t row = 0; row < count && status == XRT_MANAGED_OK; ++row) {
        size_t offset = row * spec->stride;
        status = xrt_value_copy_empty(spec->code.context, (const unsigned char *)rows + offset, (unsigned char *)array + spec->fixed_size + offset);
    }
    return array_finish(frame, slot, array, count, status);
}

typedef struct JsonArrayConstruction {
    XrtJsonArrayProjection projection;
    const XrtRuntimeTypeSpec *layout;
} JsonArrayConstruction;

static XrtManagedStatus array_json_project_initialize(XrtManagedHeader *pending, void *context) {
    const JsonArrayConstruction *construction = context;
    const XrtJsonArrayProjection *projection = &construction->projection;
    XrtArrayBacking *array = (XrtArrayBacking *)pending;
    XR_CHECK(array->capacity == projection->count, "the pending JSON Array has its exact projection capacity");
    const XrtRuntimeTypeSpec *layout = construction->layout;
    for (size_t i = 0; i < projection->count; ++i) {
        const void *row = NULL;
        XrtManagedStatus status = projection->next(projection->context,&row);
        if (status != XRT_MANAGED_OK) return status;
        if (!row) return XRT_MANAGED_ARGUMENT;
        status = xrt_value_copy_empty(projection->element,row,
            (unsigned char *)array + layout->fixed_size + i * layout->stride);
        if (status != XRT_MANAGED_OK) return status;
    }
    const void *row = NULL;
    XrtManagedStatus status = projection->next(projection->context,&row);
    if (status != XRT_MANAGED_OK) return status;
    if (row) return XRT_MANAGED_ARGUMENT;
    array->length = projection->count;
    return XRT_MANAGED_OK;
}

static void array_json_project_finish(void *context) {
    (void)context;
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_json_project(XrtManagedFrame *frame, size_t slot,
    const XrtJsonArrayProjection *projection) {
    XrtValuePlanSpec element;
    if (!projection || !projection->next ||
        xrt_value_plan_view(projection->element,&element) != XRT_MANAGED_OK ||
        !element.json_scalar || element.owned_count) return XRT_MANAGED_ARGUMENT;
    const XrtRuntimeTypeSpec *spec = NULL;
    XrtManagedStatus status = xrt_managed_ops_producer_borrow(projection->ops,
        array_element_retain,array_element_drop,&spec);
    if (status != XRT_MANAGED_OK) return status;
    if (spec->code.context != projection->element) return XRT_MANAGED_ARGUMENT;
    size_t bytes = array_bytes(spec->fixed_size,spec->stride,projection->count);
    if (!bytes) return XRT_MANAGED_OVERFLOW;
    JsonArrayConstruction state = {*projection,spec};
    const XrtManagedSlotConstruction construction = {array_json_project_initialize,array_json_project_finish,&state};
    return xrt_managed_slot_construct(frame,slot,projection->ops,bytes,&construction);
}

static const XrtRuntimeTypeSpec *array_inline_spec(const XrtManagedHeader *owner, const XrtValuePlan *element) {
    const XrtRuntimeTypeSpec *spec = NULL;
    if (!element || xrt_managed_producer_borrow(owner, array_element_retain, array_element_drop, &spec) != XRT_MANAGED_OK ||
        spec->code.context != element) return NULL;
    return spec;
}
XR_FUNCDEF const XrtValuePlan *xrt_array_backing_inline_element(const XrtManagedHeader *owner) {
    const XrtRuntimeTypeSpec *spec = NULL;
    return xrt_managed_producer_borrow(owner, array_element_retain, array_element_drop, &spec) == XRT_MANAGED_OK ?
        spec->code.context : NULL;
}
XR_FUNCDEF bool xrt_array_backing_inline_matches(const XrtManagedHeader *owner, const XrtValuePlan *element) {
    return array_inline_spec(owner, element) != NULL;
}
XR_FUNCDEF bool xrt_array_backing_inline_exact_class_rows(const XrtManagedHeader *owner, const XrtValuePlan *element) {
    const XrtRuntimeTypeSpec *spec = array_inline_spec(owner, element);
    const XrtArrayBacking *array = (const XrtArrayBacking *)owner;
    XrtValuePlanSpec shape;
    if (!spec || spec->stride != sizeof(XrtManagedHeader *) || array->length > array->capacity ||
        !array_bytes(spec->fixed_size, spec->stride, array->capacity) ||
        xrt_value_plan_view(element, &shape) != XRT_MANAGED_OK || shape.kind != XRT_VALUE_CLASS || shape.class_storage)
        return false;
    const unsigned char *tail = (const unsigned char *)array + spec->fixed_size;
    for (size_t row = 0; row < array->length; ++row) {
        XrtManagedHeader *item;
        memcpy(&item, tail + row * spec->stride, sizeof(item));
        if (!xrt_class_backing_matches(item, element)) return false;
    }
    return true;
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_inline_at(const XrtArrayBacking *array,
    const XrtValuePlan *element, int64_t index, const void **empty_borrow) {
    if (!array || !empty_borrow || *empty_borrow) return XRT_MANAGED_ARGUMENT;
    const XrtRuntimeTypeSpec *spec = array_inline_spec(&array->managed, element);
    if (!spec || array->length > array->capacity) return XRT_MANAGED_ARGUMENT;
    if (index < 0 || (uint64_t)index >= array->length) return XRT_MANAGED_BOUNDS;
    *empty_borrow = (const unsigned char *)array + spec->fixed_size + (size_t)index * spec->stride;
    return XRT_MANAGED_OK;
}

typedef struct InlineArrayEdit {
    const XrtRuntimeTypeSpec *layout;
    const void *row;
    XrtManagedHeader *row_owner;
    XrtArrayBacking *source;
    int64_t index;
    bool setting, nested, aggregate, tag_only, applied;
} InlineArrayEdit;

static XrtManagedStatus inline_array_edit_try(XrtManagedHeader *owner, void *context) {
    InlineArrayEdit *edit = context;
    const XrtRuntimeTypeSpec *layout = array_inline_spec(owner, edit->layout->code.context);
    if (!layout || layout->fixed_size != edit->layout->fixed_size ||
        layout->stride != edit->layout->stride) return XRT_MANAGED_ARGUMENT;
    XrtArrayBacking *array = (XrtArrayBacking *)owner;
    if (array->length > array->capacity || array->capacity > INT64_MAX ||
        !array_bytes(layout->fixed_size, layout->stride, array->capacity))
        return XRT_MANAGED_ARGUMENT;
    if (edit->setting) {
        if (edit->index < 0 || (uint64_t)edit->index >= array->length) return XRT_MANAGED_BOUNDS;
    } else if (array->length == INT64_MAX) return XRT_MANAGED_OVERFLOW;
    edit->source = array;

    int32_t references = xr_signed_rc_read(&owner->references);
    if ((references != 1 && references != -1) || (!edit->setting && array->length == array->capacity))
        return XRT_MANAGED_OK;
    unsigned char *tail = (unsigned char *)array + layout->fixed_size;
    size_t index = edit->setting ? (size_t)edit->index : array->length;
    unsigned char *slot = tail + index * layout->stride;
    if (edit->aggregate) {
        if (edit->tag_only) {
            /* An authenticated, owner-free tag cannot invalidate uniqueness.
             * Even a completely full Array permits an aliased replacement. */
            if (!xr_signed_rc_unique(&owner->references)) return XRT_MANAGED_OK;
            memmove(slot, edit->row, layout->stride);
            edit->applied = true;
            return XRT_MANAGED_OK;
        }
        /* A complete incoming row must be retained before publication. A
         * spare tail row can stage it without allocating or changing length. */
        if (edit->setting && array->length == array->capacity) return XRT_MANAGED_OK;
        unsigned char *staged = edit->setting ? tail + array->length * layout->stride : slot;
        XrtManagedStatus status = xrt_value_copy_empty(layout->code.context, edit->row, staged);
        if (status != XRT_MANAGED_OK) return status;
        /* An incoming owner may refer back to the source Array. */
        if (!xr_signed_rc_unique(&owner->references)) {
            xrt_value_drop(layout->code.context, staged);
            return XRT_MANAGED_OK;
        }
        if (edit->setting) {
            for (size_t i = 0; i < layout->stride; ++i) {
                unsigned char old = slot[i];
                slot[i] = staged[i];
                staged[i] = old;
            }
            xrt_value_drop(layout->code.context, staged);
        } else ++array->length;
        edit->applied = true;
        return XRT_MANAGED_OK;
    }
    if (edit->row_owner && !xrt_managed_retain(edit->row_owner)) return XRT_MANAGED_REFCOUNT;
    if (!xr_signed_rc_unique(&owner->references)) {
        xrt_managed_drop(edit->row_owner);
        return XRT_MANAGED_OK;
    }
    XrtManagedHeader *old = NULL;
    if (edit->setting) {
        if (edit->nested) memcpy(&old, slot, sizeof(old));
        else old = json_array_row_owner(slot);
    }
    memcpy(slot, edit->row, layout->stride);
    if (!edit->setting) ++array->length;
    edit->applied = true;
    xrt_managed_drop(old);
    return XRT_MANAGED_OK;
}

static XrtManagedStatus inline_array_edit_create(const XrtPlaceReplacement *replacement,
    XrtManagedOps *ops, const InlineArrayEdit *edit) {
    const XrtRuntimeTypeSpec *layout = edit->layout;
    const XrtArrayBacking *source = edit->source;
    size_t length = source->length + (edit->setting ? 0 : 1), capacity = source->capacity;
    if (!edit->setting) {
        XrtManagedStatus status = xrt_array_backing_growth_capacity(layout->fixed_size,
            source->capacity, length, layout->stride, &capacity);
        if (status != XRT_MANAGED_OK) return status;
    }
    size_t index = edit->setting ? (size_t)edit->index : source->length;
    XrtManagedHeader *pending = NULL;
    XrtManagedStatus status = xrt_managed_slot_reserved_prepare(replacement, ops,
        array_bytes(layout->fixed_size, layout->stride, capacity), &pending);
    if (status != XRT_MANAGED_OK) return status;

    XrtArrayBacking *array = (XrtArrayBacking *)pending;
    XR_CHECK(array->capacity == capacity, "the checked tail extent fixes inline Array capacity");
    const unsigned char *input = (const unsigned char *)source + layout->fixed_size;
    unsigned char *output = (unsigned char *)array + layout->fixed_size;
    for (size_t row = 0; row < length; ++row) {
        size_t offset = row * layout->stride;
        const void *element = row == index ? edit->row : input + offset;
        status = xrt_value_copy_empty(layout->code.context, element, output + offset);
        if (status != XRT_MANAGED_OK) return status;
        array->length = row + 1;
    }
    return xrt_managed_slot_reserved_commit(replacement);
}

static XrtManagedStatus inline_array_edit(XrtPlace binding, XrtManagedFrame *frame, size_t temporary,
    XrtManagedOps *ops, InlineArrayEdit edit) {
    if (!frame || (binding.frame && binding.frame != frame) || binding.nulls != XRT_PLACE_NONNULL)
        return XRT_MANAGED_ARGUMENT;
    XrtPlaceReplacement replacement = {0};
    XrtManagedStatus status = xrt_place_replacement_begin(binding, frame, temporary, &replacement);
    if (status != XRT_MANAGED_OK) return status;
    status = xrt_managed_slot_reserved_apply(&replacement, inline_array_edit_try, &edit);
    if (status == XRT_MANAGED_OK && !edit.applied) {
        status = inline_array_edit_create(&replacement, ops, &edit);
        if (status == XRT_MANAGED_OK) status = xrt_place_replacement_publish(&replacement);
    }
    XR_CHECK(xrt_place_replacement_end(&replacement) == XRT_MANAGED_OK,
        "every inline Array edit releases its real domains after cleanup");
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_inline_class_append(XrtPlace binding,
    XrtManagedFrame *frame, size_t temporary, XrtManagedOps *ops, const XrtValuePlan *element, XrtManagedHeader *item) {
    const XrtRuntimeTypeSpec *layout = NULL;
    XrtManagedStatus status = xrt_managed_ops_producer_borrow(ops, array_element_retain, array_element_drop, &layout);
    if (status != XRT_MANAGED_OK) return status;
    if (layout->code.context != element || layout->stride != sizeof(item) ||
        !xrt_class_backing_assignable(item, element)) return XRT_MANAGED_ARGUMENT;
    return inline_array_edit(binding, frame, temporary, ops,
        (InlineArrayEdit){.layout=layout, .row=&item, .row_owner=item});
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_inline_aggregate_append(XrtPlace binding,
    XrtManagedFrame *frame, size_t temporary, XrtManagedOps *ops, const XrtValuePlan *element, const void *row) {
    const XrtRuntimeTypeSpec *layout = NULL;
    XrtValuePlanSpec shape;
    XrtManagedStatus status = array_inline_type(ops, &layout, &shape);
    if (status != XRT_MANAGED_OK) return status;
    bool enumeration = shape.kind == XRT_VALUE_SUM && !shape.json_scalar &&
        (xrt_value_spec_payloadless_sum(&shape) || xrt_value_plan_array_sum(&shape, true) ||
            xrt_value_plan_is_recursive_array_sum(element));
    XrtValueKind nullable = xrt_value_plan_nullable_array_payload(&shape);
    if (!row || layout->code.context != element || (!xrt_value_kind_has_fields(shape.kind) &&
        !array_inline_collection_row(&shape) && !enumeration && nullable == XRT_VALUE_KIND_COUNT) ||
        (enumeration && !xrt_array_backing_sum_row_valid(&shape, row)) ||
        (nullable != XRT_VALUE_KIND_COUNT && !array_inline_nullable_row_valid(&shape, nullable, row)) ||
        (array_inline_collection_row(&shape) &&
            !array_inline_collection_row_valid(&shape, row)))
        return XRT_MANAGED_ARGUMENT;
    return inline_array_edit(binding, frame, temporary, ops, (InlineArrayEdit){.layout=layout, .row=row, .aggregate=true});
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_inline_aggregate_set(XrtPlace binding,
    XrtManagedFrame *frame, size_t temporary, XrtManagedOps *ops, const XrtValuePlan *element,
    int64_t index, const void *row) {
    const XrtRuntimeTypeSpec *layout = NULL;
    XrtValuePlanSpec shape;
    XrtManagedStatus status = array_inline_type(ops, &layout, &shape);
    if (status != XRT_MANAGED_OK) return status;
    if (!row || layout->code.context != element || (uintptr_t)row % shape.alignment) return XRT_MANAGED_ARGUMENT;
    /* The producer retained an admitted immutable element plan. Validate only
     * the selected arm here, independent of the number of other variants. */
    bool tag_only = xrt_value_spec_payloadless_sum(&shape);
    if (shape.kind != XRT_VALUE_RECORD && (shape.kind != XRT_VALUE_SUM || (!shape.field_count && !tag_only) ||
        shape.json_scalar || xrt_value_plan_is_recursive_array_sum(element) ||
        !xrt_array_backing_sum_row_valid(&shape, row))) return XRT_MANAGED_ARGUMENT;
    return inline_array_edit(binding, frame, temporary, ops,
        (InlineArrayEdit){.layout=layout,.row=row,.index=index,.setting=true,.aggregate=true,.tag_only=tag_only});
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_inline_nested_set(XrtPlace binding,
    size_t temporary, XrtManagedOps *ops, int64_t index, XrtManagedHeader *item) {
    const XrtRuntimeTypeSpec *layout = NULL;
    XrtValuePlanSpec shape;
    XrtManagedStatus status = array_inline_type(ops, &layout, &shape);
    if (status != XRT_MANAGED_OK) return status;
    if (shape.kind == XRT_VALUE_CLASS) {
        const XrtValuePlan *expected = layout->code.context;
        if (shape.class_storage || xrt_value_plan_has_local_channel(expected) ||
            !xrt_class_backing_assignable(item, expected)) return XRT_MANAGED_ARGUMENT;
    } else if (!array_inline_collection_row(&shape) || !array_inline_collection_row_valid(&shape, &item))
        return XRT_MANAGED_ARGUMENT;
    return inline_array_edit(binding, binding.frame, temporary, ops, (InlineArrayEdit){.layout=layout,
        .row=&item, .row_owner=item, .setting=true, .nested=true, .index=index});
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_json_edit_pinned(XrtPlace binding,
    size_t temporary, XrtManagedOps *ops, const XrtJsonArrayInputs *input, bool setting, int64_t index) {
    const XrtRuntimeTypeSpec *layout = NULL;
    XrtValuePlanSpec element;
    XrtManagedStatus status = array_inline_type(ops, &layout, &element);
    if (status != XRT_MANAGED_OK) return status;
    if (!input || input->count != 1 || !element.json_scalar ||
        !xrt_value_json_input_valid(layout->code.context, input->rows)) return XRT_MANAGED_ARGUMENT;
    return inline_array_edit(binding, binding.frame, temporary, ops, (InlineArrayEdit){.layout=layout,
        .row=input->rows, .row_owner=json_array_row_owner(input->rows), .setting=setting, .index=index});
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_copy_create(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, XrtBackingArrayKind kind, const XrtArrayBacking *source, size_t capacity) {
    if (!source || (kind == XRT_BACKING_ARRAY_RUNE && !xrt_backing_array_matches(&source->managed, kind)) ||
        source->length > source->capacity) return XRT_MANAGED_ARGUMENT;
    return array_create(frame, slot, types, (ArrayInput){kind, NULL, source, source->length, capacity});
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_append_bytes_create(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, const XrtManagedHeader *prefix, const XrtManagedHeader *suffix) {
    if (!types || !types->arrays[XRT_BACKING_ARRAY_U8] ||
        !xrt_backing_array_matches(prefix, XRT_BACKING_ARRAY_U8) ||
        !xrt_backing_array_matches(suffix, XRT_BACKING_ARRAY_U8)) return XRT_MANAGED_ARGUMENT;
    const XrtArrayBacking *left = (const XrtArrayBacking *)prefix;
    const XrtArrayBacking *right = (const XrtArrayBacking *)suffix;
    if (left->length > left->capacity || right->length > right->capacity) return XRT_MANAGED_ARGUMENT;
    if (right->length > (size_t)INT32_MAX || left->length > (size_t)INT32_MAX - right->length)
        return XRT_MANAGED_OVERFLOW;
    if (!right->length) return xrt_backing_slot_copy(frame, slot, prefix);

    size_t capacity = 0;
    XrtManagedStatus status = xrt_array_backing_growth_capacity(sizeof(XrtArrayBacking),
        left->capacity, left->length + right->length, 1, &capacity);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader *pending = NULL;
    status = array_prepare(frame, slot, types->arrays[XRT_BACKING_ARRAY_U8],
        array_bytes(sizeof(XrtArrayBacking), 1, capacity), capacity, &pending);
    if (status != XRT_MANAGED_OK) return status;
    XrtArrayBacking *candidate = (XrtArrayBacking *)pending;
    if (left->length) memcpy(candidate->elements, left->elements, left->length);
    XrByteArrayAppendView view = {candidate->elements, (int64_t)left->length,
        (int64_t)capacity, XR_ELEM_U8, true, candidate};
    XrByteArrayAppendResult appended = xr_byte_array_append_core(&view, right->elements,
        (int64_t)right->length, XR_ELEM_U8, right, NULL, NULL);
    return array_finish(frame, slot, candidate, (size_t)view.length,
        appended.status == XR_BYTE_ARRAY_APPEND_OK ? XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT);
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_capacity(const XrtManagedHeader *owner,
    XrtBackingArrayKind kind, int64_t *capacity) {
    if (!capacity || !xrt_backing_array_matches(owner,kind)) return XRT_MANAGED_ARGUMENT;
    const XrtArrayBacking *array = (const XrtArrayBacking *)owner;
    if (array->length > array->capacity) return XRT_MANAGED_ARGUMENT;
    if (array->capacity > INT64_MAX) return XRT_MANAGED_OVERFLOW;
    *capacity = (int64_t)array->capacity;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_reserve_create(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, XrtBackingArrayKind kind, const XrtManagedHeader *source, int64_t requested) {
    if (!types || requested < 0) return XRT_MANAGED_ARGUMENT;
    size_t capacity = (size_t)requested;
    if ((uint64_t)capacity != (uint64_t)requested) return XRT_MANAGED_OVERFLOW;
    int64_t current = 0;
    XrtManagedStatus status = xrt_array_backing_capacity(source,kind,&current);
    if (status != XRT_MANAGED_OK) return status;
    if (requested <= current) return xrt_backing_slot_copy(frame,slot,source);
    return xrt_array_backing_copy_create(frame,slot,types,kind,(const XrtArrayBacking *)source,capacity);
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_rune_at(const XrtArrayBacking *array,
    size_t index, uint64_t *output) {
    if (!array || !output || !xrt_backing_array_matches(&array->managed, XRT_BACKING_ARRAY_RUNE) ||
        array->length > array->capacity) return XRT_MANAGED_ARGUMENT;
    if (index >= array->length) return XRT_MANAGED_BOUNDS;
    uint32_t rune;
    memcpy(&rune, array->elements + index * sizeof(rune), sizeof(rune));
    if (!xr_text_rune_is_scalar(rune)) return XRT_MANAGED_ARGUMENT;
    *output = rune;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_read_bits(const XrtArrayBacking *array,
    XrtBackingArrayKind kind, size_t index, uint64_t *output) {
    if (kind == XRT_BACKING_ARRAY_RUNE) {
        XrtManagedStatus status = xrt_array_backing_rune_at(array, index, output);
        return status == XRT_MANAGED_BOUNDS ? XRT_MANAGED_ARGUMENT : status;
    }
    size_t stride = xrt_backing_array_stride(kind);
    if (!array || !output || !stride || kind == XRT_BACKING_ARRAY_STRING ||
        array->length > array->capacity || index >= array->length) return XRT_MANAGED_ARGUMENT;
    if (kind == XRT_BACKING_ARRAY_BOOL && !xrt_backing_array_matches(&array->managed, kind))
        return XRT_MANAGED_ARGUMENT;
    uint64_t bits = 0;
    if (kind == XRT_BACKING_ARRAY_U8 || kind == XRT_BACKING_ARRAY_BOOL) bits = array->elements[index];
    else memcpy(&bits, array->elements + index * stride, sizeof(bits));
    if (kind == XRT_BACKING_ARRAY_BOOL && bits > 1) return XRT_MANAGED_ARGUMENT;
    *output = bits;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_string_at(const XrtArrayBacking *array,
    size_t index, const XrtStringBacking **output) {
    if (!array || !output || *output || array->length > array->capacity || index >= array->length)
        return XRT_MANAGED_ARGUMENT;
    XrtManagedHeader *child = array_child(array, index);
    if (!child) return XRT_MANAGED_ARGUMENT;
    *output = (const XrtStringBacking *)child;
    return XRT_MANAGED_OK;
}
