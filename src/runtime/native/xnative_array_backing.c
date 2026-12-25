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
#include "xnative_hash_table.h"
#include "xnative_capture_backing.h"
#include "xnative_channel.h"
#include "xnative_place.h"
#include "xnative_managed_plan.h"
#include "xnative_status.h"
#include "xnative_values.h"
#include "base/xchecks.h"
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
        /* Runes arrive widened; the row stores the 32-bit scalar value. */
        const uint64_t *values = input.values;
        for (size_t i = 0; i < input.count; ++i) {
            uint32_t rune = (uint32_t)values[i];
            memcpy(array->elements + i * stride, &rune, sizeof(rune));
        }
    } else if (input.kind != XRT_BACKING_ARRAY_STRING) {
        const void *bytes = input.copy ? input.copy->elements : input.values;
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
    XRT_PROVEN(stride && output, "a growth names its stride and its output");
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
static XrtManagedStatus array_prepare(XrtManagedOps *ops, size_t bytes, size_t capacity,
    XrtManagedPending *pending) {
    XrtManagedStatus status = xrt_managed_prepare(ops, bytes, pending);
    XR_CHECK(status != XRT_MANAGED_OK || ((const XrtArrayBacking *)pending->value)->capacity == capacity,
        "Array capacity comes from its actual allocated stride");
    return status;
}
/* Publish the complete Array into the true-empty output, or retire the pending
 * body with every tail owner it already holds. */
static XrtManagedStatus array_finish(XrtManagedPending *pending, size_t count, XrtManagedStatus status,
    XrtManagedHeader **empty) {
    if (status == XRT_MANAGED_OK) {
        ((XrtArrayBacking *)pending->value)->length = count;
        status = xrt_managed_commit(pending, empty);
    }
    if (status != XRT_MANAGED_OK) xrt_managed_abort(pending);
    return status;
}
/* Every input row is a live value of the Array's element type. */
XR_UNUSED static bool input_rows_present(ArrayInput input) {
    if (input.copy) return input.copy->length <= input.copy->capacity;
    if (input.count && !input.values) return false;
    for (size_t i = 0; i < input.count; ++i) {
        if (input.kind == XRT_BACKING_ARRAY_STRING && !((XrtStringBacking *const *)input.values)[i]) return false;
        if (input.kind == XRT_BACKING_ARRAY_BOOL && ((const uint8_t *)input.values)[i] > 1) return false;
        if (input.kind == XRT_BACKING_ARRAY_RUNE && !xr_text_rune_is_scalar(((const uint64_t *)input.values)[i]))
            return false;
    }
    return true;
}
static XrtManagedStatus array_create(
    const XrtBackingTypes *types, ArrayInput input, XrtManagedHeader **empty) {
    size_t stride = xrt_backing_array_stride(input.kind);
    XRT_PROVEN(types && stride && types->arrays[input.kind] && input.count <= input.capacity &&
        input_rows_present(input) && empty && !*empty,
        "an Array construction names its family, its live rows and a true-empty output");
    size_t bytes = array_bytes(sizeof(XrtArrayBacking), stride, input.capacity);
    if (!bytes) return XRT_MANAGED_OVERFLOW;
    XrtManagedPending pending = {0};
    XrtManagedStatus status = array_prepare(types->arrays[input.kind], bytes, input.capacity, &pending);
    if (status != XRT_MANAGED_OK) return status;
    XrtArrayBacking *array = (XrtArrayBacking *)pending.value;
    return array_finish(&pending, input.count, array_fill(array, input, stride), empty);
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_i64_create(
    const XrtBackingTypes *types, const int64_t *values, size_t count, size_t capacity, XrtManagedHeader **empty) {
    return array_create(types, (ArrayInput){XRT_BACKING_ARRAY_I64, values, NULL, count, capacity}, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_with_capacity_create(
    const XrtBackingTypes *types, XrtBackingArrayKind kind, int64_t capacity, XrtManagedHeader **empty) {
    XRT_PROVEN(capacity >= 0, "callers reject a negative capacity");
    if ((uint64_t)capacity > SIZE_MAX) return XRT_MANAGED_OVERFLOW;
    return array_create(types, (ArrayInput){kind, NULL, NULL, 0, (size_t)capacity}, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_string_create(
    const XrtBackingTypes *types, XrtStringBacking *const *values, size_t count, size_t capacity, XrtManagedHeader **empty) {
    return array_create(types, (ArrayInput){XRT_BACKING_ARRAY_STRING, values, NULL, count, capacity}, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_values_create(const XrtBackingTypes *types,
    XrtBackingArrayKind kind, const void *values, size_t count, XrtManagedHeader **empty) {
    if (kind == XRT_BACKING_ARRAY_RUNE && count > SIZE_MAX / sizeof(uint64_t)) return XRT_MANAGED_OVERFLOW;
    return array_create(types, (ArrayInput){kind, values, NULL, count, count}, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_u8_create(
    const XrtBackingTypes *types, const uint8_t *values, size_t count, size_t capacity, XrtManagedHeader **empty) {
    return array_create(types, (ArrayInput){XRT_BACKING_ARRAY_U8, values, NULL, count, capacity}, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_u64_create(
    const XrtBackingTypes *types, const uint64_t *values, size_t count, size_t capacity, XrtManagedHeader **empty) {
    return array_create(types, (ArrayInput){XRT_BACKING_ARRAY_U64, values, NULL, count, capacity}, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_u32_create(
    const XrtBackingTypes *types, const uint32_t *values, size_t count, size_t capacity, XrtManagedHeader **empty) {
    return array_create(types, (ArrayInput){XRT_BACKING_ARRAY_U32, values, NULL, count, capacity}, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_f64_create(
    const XrtBackingTypes *types, const double *values, size_t count, size_t capacity, XrtManagedHeader **empty) {
    return array_create(types, (ArrayInput){XRT_BACKING_ARRAY_F64, values, NULL, count, capacity}, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_bool_create(
    const XrtBackingTypes *types, const uint8_t *values, size_t count, size_t capacity, XrtManagedHeader **empty) {
    return array_create(types, (ArrayInput){XRT_BACKING_ARRAY_BOOL, values, NULL, count, capacity}, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_rune_create(
    const XrtBackingTypes *types, const uint64_t *values, size_t count, size_t capacity, XrtManagedHeader **empty) {
    if (count > SIZE_MAX / sizeof(*values)) return XRT_MANAGED_OVERFLOW;
    return array_create(types, (ArrayInput){XRT_BACKING_ARRAY_RUNE, values, NULL, count, capacity}, empty);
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
    XRT_PROVEN(array->length <= array->capacity, "a live Array keeps its length within capacity");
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
    XRT_PROVEN(billing && element && empty && !*empty, "an inline Array binding names its element and output");
    XrtValuePlanSpec shape;
    (void)xrt_value_plan_view(element, &shape);
    XRT_PROVEN((xrt_value_plan_inline_array_element(&shape) || xrt_value_plan_is_recursive_array_sum(element)) &&
        shape.size, "an inline Array element is an admitted row");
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
    XRT_PROVEN(!inputs->rows && !inputs->count && (!count || (rows && !((uintptr_t)rows % alignof(uint64_t)))),
        "JSON rows are aligned and pinned into empty inputs");
    if (count > SIZE_MAX / stride) return XRT_MANAGED_OVERFLOW;
    inputs->rows = rows;
    while (inputs->count < count) {
        const unsigned char *row = inputs->rows + inputs->count * stride;
        XrtManagedHeader *owner = json_array_row_owner(row);
        XRT_PROVEN(xrt_value_json_input_valid(NULL, row), "compiled code passes admitted JSON values");
        if (owner && !xrt_managed_retain(owner)) {
            xrt_array_json_inputs_drop(inputs);
            return XRT_MANAGED_REFCOUNT;
        }
        ++inputs->count;
    }
    return XRT_MANAGED_OK;
}

/* The Ops bind an inline Array; its element plan stays alive with them. */
static const XrtRuntimeTypeSpec *array_inline_type(XrtManagedOps *ops, XrtValuePlanSpec *element) {
    const XrtRuntimeTypeSpec *layout = xrt_managed_ops_producer_spec(ops, array_element_retain, array_element_drop);
    XRT_PROVEN(layout, "the ops bind an inline Array");
    XrtManagedStatus status = xrt_value_plan_view(layout->code.context, element);
    XR_CHECK(status == XRT_MANAGED_OK, "Array Ops keeps the bound element plan alive");
    return layout;
}

static XrtManagedStatus array_inline_json_create(XrtManagedOps *ops, const XrtRuntimeTypeSpec *spec,
    size_t capacity, XrtJsonArrayInputs *inputs, XrtManagedHeader **empty) {
    XRT_PROVEN(inputs->count <= capacity, "pinned JSON rows fit the requested capacity");
    for (size_t row = 0; row < inputs->count; ++row)
        XRT_PROVEN(xrt_value_json_input_valid(spec->code.context, inputs->rows + row * spec->stride),
            "pinned JSON rows are values of the Array element");
    size_t bytes = array_bytes(spec->fixed_size, spec->stride, capacity);
    if (!bytes) return XRT_MANAGED_OVERFLOW;
    XrtManagedPending pending = {0};
    XrtManagedStatus status = array_prepare(ops, bytes, capacity, &pending);
    if (status != XRT_MANAGED_OK) return status;
    size_t count = inputs->count;
    if (count) memcpy((unsigned char *)pending.value + spec->fixed_size, inputs->rows, count * spec->stride);
    /* The pending backing has taken the pins, even if publishing it fails. */
    *inputs = (XrtJsonArrayInputs){0};
    return array_finish(&pending, count, XRT_MANAGED_OK, empty);
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_json_create_pinned(XrtManagedOps *ops, size_t capacity,
    XrtJsonArrayInputs *inputs, XrtManagedHeader **empty) {
    XrtValuePlanSpec element;
    const XrtRuntimeTypeSpec *spec = array_inline_type(ops, &element);
    XRT_PROVEN(element.json_scalar && element.dynamic_owners && empty && !*empty,
        "a JSON Array is built from its own Ops into a true-empty output");
    return array_inline_json_create(ops, spec, capacity, inputs, empty);
}

static XrtManagedStatus array_inline_dynamic_create(XrtManagedOps *ops, const XrtRuntimeTypeSpec *spec,
    const unsigned char *rows, size_t count, size_t capacity, size_t bytes, XrtManagedHeader **empty) {
    const XrtValuePlan *plan = spec->code.context;
    size_t pinned = 0;
    XrtManagedStatus status = XRT_MANAGED_OK;
    for (size_t row = 0; row < count && status == XRT_MANAGED_OK; ++row)
        status = xrt_value_pin_owners(plan, rows + row * spec->stride, &pinned);
    XrtManagedPending pending = {0};
    if (status == XRT_MANAGED_OK) status = array_prepare(ops, bytes, capacity, &pending);
    if (status != XRT_MANAGED_OK) {
        for (size_t row = 0; row < count && pinned; ++row)
            xrt_value_unpin_prefix(plan, rows + row * spec->stride, &pinned);
        XR_CHECK(!pinned, "Array input pins retire exactly once");
        return status;
    }
    if (count) memcpy((unsigned char *)pending.value + spec->fixed_size, rows, count * spec->stride);
    return array_finish(&pending, count, XRT_MANAGED_OK, empty);
}

/* TYPE is the plan of the element, and SHAPE is what it describes. */
static bool array_inline_owner_row_valid(const XrtValuePlan *type, const XrtValuePlanSpec *shape, const void *row) {
    XrtManagedHeader *owner = NULL;
    memcpy(&owner, row, sizeof(owner));
    if (shape->kind == XRT_VALUE_ARRAY_INLINE)
        return xrt_array_backing_inline_matches(owner, shape->element);
    if (xrt_value_kind_is_handle(shape->kind)) return xrt_value_handle_matches(owner, shape->kind);
    return xrt_value_kind_is_hash(shape->kind) ? xrt_hash_matches(owner, type) :
        shape->kind == XRT_VALUE_MAP_STRING_I64 ? xrt_map_backing_matches(owner) :
        xrt_backing_array_matches(owner, xrt_backing_array_kind_from_value(shape->kind));
}

/* A row that is one counted reference, other than an object of a class. */
static bool array_inline_owner_row(const XrtValuePlanSpec *shape) {
    return xrt_value_plan_nested_array_element(shape) || xrt_value_kind_is_map_or_set(shape->kind) ||
        xrt_value_kind_is_handle(shape->kind);
}

/* Class rows own the same object under the Array's exact class plan. */
XR_UNUSED static bool inline_rows_assignable(const XrtRuntimeTypeSpec *spec, const XrtValuePlanSpec *element,
    const void *rows, size_t count) {
    if (element->kind != XRT_VALUE_CLASS) return true;
    for (size_t row = 0; row < count; ++row) {
        XrtManagedHeader *object = NULL;
        memcpy(&object, (const unsigned char *)rows + row * spec->stride, sizeof(object));
        if (!xrt_class_backing_assignable(object, spec->code.context)) return false;
    }
    return true;
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_inline_create(
    XrtManagedOps *ops, const void *rows, size_t count, size_t capacity, XrtManagedHeader **empty) {
    XrtValuePlanSpec element;
    const XrtRuntimeTypeSpec *spec = array_inline_type(ops, &element);
    XRT_PROVEN(count <= capacity && (!count || (rows && !((uintptr_t)rows % element.alignment))) &&
        inline_rows_assignable(spec, &element, rows, count) && empty && !*empty,
        "inline Array rows are aligned rows of the element and the output is true-empty");
    size_t bytes = array_bytes(spec->fixed_size, spec->stride, capacity);
    if (!bytes) return XRT_MANAGED_OVERFLOW;
    XrtManagedStatus status;
    if (element.json_scalar && element.dynamic_owners) {
        XrtJsonArrayInputs inputs = {0};
        status = xrt_array_json_inputs_pin(rows, count, &inputs);
        if (status == XRT_MANAGED_OK)
            status = array_inline_json_create(ops, spec, capacity, &inputs, empty);
        xrt_array_json_inputs_drop(&inputs);
        return status;
    }
    for (size_t row = 0; row < count; ++row)
        XRT_PROVEN(xrt_value_row_valid(spec->code.context, (const unsigned char *)rows + row * spec->stride, false),
            "inline Array rows are values of the element");
    if (element.dynamic_owners)
        return array_inline_dynamic_create(ops, spec, rows, count, capacity, bytes, empty);
    XrtManagedPending pending = {0};
    status = array_prepare(ops, bytes, capacity, &pending);
    if (status != XRT_MANAGED_OK) return status;
    XrtArrayBacking *array = (XrtArrayBacking *)pending.value;
    for (size_t row = 0; row < count && status == XRT_MANAGED_OK; ++row) {
        size_t offset = row * spec->stride;
        status = xrt_value_copy_empty(spec->code.context, (const unsigned char *)rows + offset, (unsigned char *)array + spec->fixed_size + offset);
    }
    return array_finish(&pending, count, status, empty);
}

static XrtManagedStatus array_collect_row(XrtManagedOps *ops, const XrtValuePlan *plan, bool nested,
    XrtArrayRowSource source, unsigned char *row) {
    const XrtRuntimeTypeSpec *spec = &ops->plan->spec;
    if (source.lane && !nested) {
        const XrtArrayBacking *array = (const XrtArrayBacking *)source.owner;
        XRT_PROVEN(array->managed.ops == ops && array->length, "a lane has the type of the collected Array and one row");
        const unsigned char *only = (const unsigned char *)array + spec->fixed_size;
        if (plan) return xrt_value_copy_empty(plan, only, row);
        memcpy(row, only, spec->stride);
    } else if (source.owner) {
        if (!xrt_managed_retain(source.owner)) return XRT_MANAGED_REFCOUNT;
        memcpy(row, &source.owner, sizeof(source.owner));
    } else memcpy(row, &source.word, spec->stride);
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_collect(XrtManagedOps *ops, size_t count,
    XrtArrayRowSource (*row)(void *, size_t), void *context, XrtManagedHeader **empty) {
    XRT_PROVEN(ops && row && empty && !*empty, "a collected Array names its type, its rows and an empty output");
    const XrtRuntimeTypeSpec *spec = &ops->plan->spec;
    XrtValuePlanSpec element = {0};
    const XrtValuePlan *plan = xrt_managed_ops_producer_spec(ops, array_element_retain, array_element_drop) ?
        spec->code.context : NULL;
    if (plan) (void)xrt_value_plan_view(plan, &element);
    size_t bytes = array_bytes(spec->fixed_size, spec->stride, count);
    if (!bytes) return XRT_MANAGED_OVERFLOW;
    XrtManagedPending pending = {0};
    XrtManagedStatus status = array_prepare(ops, bytes, count, &pending);
    if (status != XRT_MANAGED_OK) return status;
    unsigned char *rows = (unsigned char *)pending.value + spec->fixed_size;
    for (size_t i = 0; i < count && status == XRT_MANAGED_OK; ++i)
        status = array_collect_row(ops, plan, plan && xrt_value_kind_is_array(element.kind), row(context, i),
            rows + i * spec->stride);
    return array_finish(&pending, count, status, empty);
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_inline_repeat_create(XrtManagedOps *ops, const void *row, int64_t count,
    XrtManagedHeader **empty) {
    XrtValuePlanSpec element;
    const XrtRuntimeTypeSpec *spec = array_inline_type(ops, &element);
    XRT_PROVEN(count >= 0 && row && inline_rows_assignable(spec, &element, row, 1) &&
        xrt_value_row_valid(spec->code.context, row, false) && empty && !*empty,
        "callers reject a negative length; the row is a value of the element");
    size_t length = (size_t)count;
    size_t bytes = (uint64_t)length == (uint64_t)count ? array_bytes(spec->fixed_size, spec->stride, length) : 0;
    if (!bytes) return XRT_MANAGED_OVERFLOW;
    XrtManagedPending pending = {0};
    XrtManagedStatus status = array_prepare(ops, bytes, length, &pending);
    if (status != XRT_MANAGED_OK) return status;
    unsigned char *rows = (unsigned char *)pending.value + spec->fixed_size;
    for (size_t i = 0; i < length && status == XRT_MANAGED_OK; ++i)
        status = xrt_value_copy_empty(spec->code.context, row, rows + i * spec->stride);
    return array_finish(&pending, length, status, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_inline_reserve_create(XrtManagedOps *ops, const XrtManagedHeader *source,
    int64_t capacity, XrtManagedHeader **empty) {
    XrtValuePlanSpec element;
    const XrtRuntimeTypeSpec *spec = array_inline_type(ops, &element);
    XRT_PROVEN(capacity >= 0 && xrt_array_backing_inline_matches(source, spec->code.context) && empty && !*empty,
        "callers reject a negative capacity; the source is an Array of the element");
    const XrtArrayBacking *array = (const XrtArrayBacking *)source;
    if ((uint64_t)capacity > SIZE_MAX) return XRT_MANAGED_OVERFLOW;
    if ((size_t)capacity <= array->capacity) {
        if (!xrt_managed_retain((XrtManagedHeader *)source)) return XRT_MANAGED_REFCOUNT;
        *empty = (XrtManagedHeader *)source;
        return XRT_MANAGED_OK;
    }
    return xrt_array_backing_inline_create(ops, (const unsigned char *)array + spec->fixed_size, array->length,
        (size_t)capacity, empty);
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
        XRT_PROVEN(row, "a JSON projection yields a row for each counted element");
        status = xrt_value_copy_empty(projection->element,row,
            (unsigned char *)array + layout->fixed_size + i * layout->stride);
        if (status != XRT_MANAGED_OK) return status;
        array->length = i + 1;
    }
    const void *row = NULL;
    XrtManagedStatus status = projection->next(projection->context,&row);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(!row, "a JSON projection yields no rows beyond its count");
    return XRT_MANAGED_OK;
}

static void array_json_project_finish(void *context) {
    (void)context;
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_json_project(const XrtJsonArrayProjection *projection,
    XrtManagedHeader **empty) {
    XRT_PROVEN(projection && projection->next && empty && !*empty,
        "a JSON projection names its source iterator and a true-empty output");
    XrtValuePlanSpec element;
    const XrtRuntimeTypeSpec *spec = array_inline_type(projection->ops, &element);
    XRT_PROVEN(spec->code.context == projection->element && element.json_scalar && !element.owned_count,
        "a JSON projection uses the Ops of its exact element");
    size_t bytes = array_bytes(spec->fixed_size,spec->stride,projection->count);
    if (!bytes) return XRT_MANAGED_OVERFLOW;
    JsonArrayConstruction state = {*projection,spec};
    const XrtManagedSlotConstruction construction = {array_json_project_initialize,array_json_project_finish,&state};
    return xrt_managed_construct(projection->ops,bytes,&construction,empty);
}

static const XrtRuntimeTypeSpec *array_inline_spec(const XrtManagedHeader *owner, const XrtValuePlan *element) {
    const XrtRuntimeTypeSpec *spec = xrt_managed_producer_spec(owner, array_element_retain, array_element_drop);
    return element && spec && spec->code.context == element ? spec : NULL;
}
XR_FUNCDEF const XrtValuePlan *xrt_array_backing_inline_element(const XrtManagedHeader *owner) {
    const XrtRuntimeTypeSpec *spec = xrt_managed_producer_spec(owner, array_element_retain, array_element_drop);
    return spec ? spec->code.context : NULL;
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
    XRT_PROVEN(array && empty_borrow && !*empty_borrow, "an inline row read names its Array and output");
    const XrtRuntimeTypeSpec *spec = array_inline_spec(&array->managed, element);
    XRT_PROVEN(spec && array->length <= array->capacity, "the Array holds rows of the element");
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
    XR_UNUSED const XrtRuntimeTypeSpec *layout = array_inline_spec(owner, edit->layout->code.context);
    XrtArrayBacking *array = (XrtArrayBacking *)owner;
    XRT_PROVEN(layout && layout->fixed_size == edit->layout->fixed_size && layout->stride == edit->layout->stride &&
        array->length <= array->capacity && array->capacity <= INT64_MAX &&
        array_bytes(layout->fixed_size, layout->stride, array->capacity),
        "the bound place holds a whole Array of the same rows");
    if (edit->setting) {
        if (edit->index < 0 || (uint64_t)edit->index >= array->length) return XRT_MANAGED_BOUNDS;
    } else if (array->length == INT64_MAX) return XRT_MANAGED_OVERFLOW;
    edit->source = array;

    int32_t references = xr_signed_rc_read(&owner->references);
    if ((references != 1 && references != -1) || (!edit->setting && array->length == array->capacity))
        return XRT_MANAGED_OK;
    unsigned char *tail = (unsigned char *)array + edit->layout->fixed_size;
    size_t index = edit->setting ? (size_t)edit->index : array->length;
    unsigned char *slot = tail + index * edit->layout->stride;
    if (edit->aggregate) {
        if (edit->tag_only) {
            /* An authenticated, owner-free tag cannot invalidate uniqueness.
             * Even a completely full Array permits an aliased replacement. */
            if (!xr_signed_rc_unique(&owner->references)) return XRT_MANAGED_OK;
            memmove(slot, edit->row, layout->stride);
            edit->applied = true;
            return XRT_MANAGED_OK;
        }
        const XrtValuePlan *element = edit->layout->code.context;
        if (edit->setting) {
            /* The new owners are held before the old ones retire. One of them
             * may be the Array itself, which then needs a copy after all. */
            size_t pinned = 0;
            XrtManagedStatus status = xrt_value_pin_owners(element, edit->row, &pinned);
            const bool replace = status == XRT_MANAGED_OK && xr_signed_rc_unique(&owner->references);
            edit->applied = replace;
            if (!replace || edit->row == slot) {
                xrt_value_unpin_prefix(element, edit->row, &pinned);
                return status;
            }
            xrt_value_drop(element, slot);
            memcpy(slot, edit->row, edit->layout->stride);
            return XRT_MANAGED_OK;
        }
        XrtManagedStatus status = xrt_value_copy_empty(element, edit->row, slot);
        if (status != XRT_MANAGED_OK) return status;
        if (!xr_signed_rc_unique(&owner->references)) {
            xrt_value_drop(element, slot);
            return XRT_MANAGED_OK;
        }
        ++array->length;
        edit->applied = true;
        return XRT_MANAGED_OK;
    }
    if (edit->row_owner && !xrt_managed_retain(edit->row_owner)) return XRT_MANAGED_REFCOUNT;
    if (!xr_signed_rc_unique(&owner->references)) {
        xrt_managed_drop(edit->row_owner);
        return XRT_MANAGED_OK;
    }
    /* A replaced nested row holds its collection owner; a replaced JSON row
     * holds an owner only in its active arm. */
    XrtManagedHeader *old = NULL;
    if (edit->setting) {
        if (edit->nested) memcpy(&old, slot, sizeof(old));
        else old = json_array_row_owner(slot);
    }
    memcpy(slot, edit->row, edit->layout->stride);
    if (!edit->setting) ++array->length;
    edit->applied = true;
    xrt_managed_drop(old);
    return XRT_MANAGED_OK;
}

static XrtManagedStatus inline_array_edit_create(XrtManagedOps *ops, const InlineArrayEdit *edit,
    XrtManagedHeader **empty) {
    const XrtRuntimeTypeSpec *layout = edit->layout;
    const XrtArrayBacking *source = edit->source;
    size_t length = source->length + (edit->setting ? 0 : 1), capacity = source->capacity;
    if (!edit->setting) {
        XrtManagedStatus status = xrt_array_backing_growth_capacity(layout->fixed_size,
            source->capacity, length, layout->stride, &capacity);
        if (status != XRT_MANAGED_OK) return status;
    }
    size_t index = edit->setting ? (size_t)edit->index : source->length;
    XrtManagedPending pending = {0};
    XrtManagedStatus status = xrt_managed_prepare(ops, array_bytes(layout->fixed_size, layout->stride, capacity),
        &pending);
    if (status != XRT_MANAGED_OK) return status;

    XrtArrayBacking *array = (XrtArrayBacking *)pending.value;
    XR_CHECK(array->capacity == capacity, "the checked tail extent fixes inline Array capacity");
    const unsigned char *input = (const unsigned char *)source + layout->fixed_size;
    unsigned char *output = (unsigned char *)array + layout->fixed_size;
    for (size_t row = 0; row < length && status == XRT_MANAGED_OK; ++row) {
        size_t offset = row * layout->stride;
        const void *element = row == index ? edit->row : input + offset;
        status = xrt_value_copy_empty(layout->code.context, element, output + offset);
        if (status == XRT_MANAGED_OK) array->length = row + 1;
    }
    if (status == XRT_MANAGED_OK) status = xrt_managed_commit(&pending, empty);
    /* Abort retires the rows this call copied. */
    if (status != XRT_MANAGED_OK) xrt_managed_abort(&pending);
    return status;
}

/* The binding holds the Array through the update. A shared or full Array is
 * replaced by a copy built in its own pending allocation. */
static XrtManagedStatus inline_array_edit(XrtPlace binding, XrtManagedOps *ops, InlineArrayEdit edit) {
    XRT_PROVEN(binding.nulls == XRT_PLACE_NONNULL, "an inline Array edit targets a nonnull Array");
    XrtPlaceUpdate place = {0};
    XrtManagedStatus status = xrt_place_update_begin(binding, &place);
    if (status != XRT_MANAGED_OK) return status;
    status = inline_array_edit_try(xrt_place_update_owner(&place), &edit);
    if (status == XRT_MANAGED_OK && !edit.applied) {
        XrtManagedHeader *made = NULL;
        status = inline_array_edit_create(ops, &edit, &made);
        if (status == XRT_MANAGED_OK) xrt_place_update_publish(&place, made);
    }
    xrt_place_update_end(&place);
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_inline_class_append(XrtPlace binding,
    XrtManagedOps *ops, const XrtValuePlan *element, XrtManagedHeader *item) {
    const XrtRuntimeTypeSpec *layout = xrt_managed_ops_producer_spec(ops, array_element_retain, array_element_drop);
    XRT_PROVEN(layout && layout->code.context == element && layout->stride == sizeof(item) &&
        xrt_class_backing_assignable(item, element), "a class row append names an Array of the item's class");
    return inline_array_edit(binding, ops, (InlineArrayEdit){.layout=layout, .row=&item, .row_owner=item});
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_inline_aggregate_append(XrtPlace binding,
    XrtManagedOps *ops, const XrtValuePlan *element, const void *row) {
    XrtValuePlanSpec shape;
    const XrtRuntimeTypeSpec *layout = array_inline_type(ops, &shape);
    XRT_PROVEN(row && layout->code.context == element && !shape.json_scalar && shape.kind != XRT_VALUE_CLASS &&
        xrt_value_row_valid(element, row, false), "an aggregate append names an admitted row of the Array's element");
    return inline_array_edit(binding, ops, (InlineArrayEdit){.layout=layout, .row=row, .aggregate=true});
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_inline_aggregate_set(XrtPlace binding,
    XrtManagedOps *ops, const XrtValuePlan *element, int64_t index, const void *row) {
    XrtValuePlanSpec shape;
    const XrtRuntimeTypeSpec *layout = array_inline_type(ops, &shape);
    if (!row || layout->code.context != element || (uintptr_t)row % shape.alignment || shape.json_scalar ||
        shape.kind == XRT_VALUE_CLASS || array_inline_owner_row(&shape))
        return XRT_MANAGED_ARGUMENT;
    if (shape.kind == XRT_VALUE_SUM && !xrt_value_row_valid(element, row, true)) return XRT_MANAGED_ARGUMENT;
    XRT_PROVEN(xrt_value_row_valid(element, row, true), "an aggregate replacement is a value of the Array's element");
    const bool tag_only = xrt_value_spec_payloadless_sum(&shape);
    return inline_array_edit(binding, ops,
        (InlineArrayEdit){.layout=layout,.row=row,.index=index,.setting=true,.aggregate=true,.tag_only=tag_only});
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_inline_nested_set(XrtPlace binding,
    XrtManagedOps *ops, int64_t index, XrtManagedHeader *item) {
    XrtValuePlanSpec shape;
    const XrtRuntimeTypeSpec *layout = array_inline_type(ops, &shape);
    if (shape.kind == XRT_VALUE_CLASS) {
        const XrtValuePlan *expected = layout->code.context;
        if (shape.class_storage ||
            !xrt_class_backing_assignable(item, expected)) return XRT_MANAGED_ARGUMENT;
    } else if (!array_inline_owner_row(&shape) || !array_inline_owner_row_valid(layout->code.context, &shape, &item))
        return XRT_MANAGED_ARGUMENT;
    return inline_array_edit(binding, ops, (InlineArrayEdit){.layout=layout,
        .row=&item, .row_owner=item, .setting=true, .nested=true, .index=index});
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_inline_copy_create(const XrtArrayBacking *source, XrtManagedHeader **empty) {
    const XrtRuntimeTypeSpec *layout =
        xrt_managed_producer_spec(&source->managed, array_element_retain, array_element_drop);
    XRT_PROVEN(layout && empty && !*empty, "a repeated Array has inline rows");
    /* No row has this index, so the copy keeps them all. */
    const InlineArrayEdit copy = {.layout=layout, .source=(XrtArrayBacking *)source, .index=-1, .setting=true};
    return inline_array_edit_create((XrtManagedOps *)source->managed.ops, &copy, empty);
}

/* The Array of a place after others stop sharing it. A shared one gives way to
 * a copy that OPS make. The layout is NULL without inline rows. */
static XrtManagedStatus array_place_own(XrtPlaceUpdate *place, XrtManagedOps *ops, XrtBackingArrayKind kind,
    const XrtRuntimeTypeSpec *layout, XrtArrayBacking **array) {
    if (xr_signed_rc_unique(&(*array)->managed.references)) return XRT_MANAGED_OK;
    XrtManagedHeader *made = NULL;
    XrtBackingTypes types = {0};
    if (!layout) types.arrays[kind] = ops;
    /* No row has this index, so the copy keeps them all. */
    const InlineArrayEdit copy = {.layout=layout, .source=*array, .index=-1, .setting=true};
    XrtManagedStatus status = layout ? inline_array_edit_create(ops, &copy, &made) :
        xrt_array_backing_copy_create(&types, kind, *array, (*array)->capacity, &made);
    if (status != XRT_MANAGED_OK) return status;
    xrt_place_update_publish(place, made);
    *array = (XrtArrayBacking *)made;
    return XRT_MANAGED_OK;
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_cut(XrtPlace binding, XrtManagedOps *ops, XrtBackingArrayKind kind,
    int64_t start, int64_t count) {
    XrtPlaceUpdate place = {0};
    XrtManagedStatus status = xrt_place_update_begin(binding, &place);
    if (status != XRT_MANAGED_OK) return status;
    XrtArrayBacking *array = (XrtArrayBacking *)xrt_place_update_owner(&place);
    const XrtRuntimeTypeSpec *layout = xrt_managed_ops_producer_spec(ops, array_element_retain, array_element_drop);
    XRT_PROVEN(layout ? array_inline_spec(&array->managed, layout->code.context) != NULL :
        xrt_backing_array_matches(&array->managed, kind), "the Array holds rows of the bound type");
    if (start < 0 || count < 0 || (uint64_t)start > array->length || (uint64_t)count > array->length - (uint64_t)start)
        status = XRT_MANAGED_BOUNDS;
    else status = array_place_own(&place, ops, kind, layout, &array);
    if (status == XRT_MANAGED_OK) {
        const size_t stride = layout ? layout->stride : xrt_backing_array_stride(kind);
        const size_t removed = (size_t)count, kept = array->length - (size_t)start - removed;
        unsigned char *rows = (unsigned char *)array + (layout ? layout->fixed_size : offsetof(XrtArrayBacking, elements)) +
            (size_t)start * stride;
        for (size_t row = 0; row < removed && layout; ++row) xrt_value_drop(layout->code.context, rows + row * stride);
        for (size_t row = 0; row < removed && !layout && kind == XRT_BACKING_ARRAY_STRING; ++row)
            xrt_managed_drop(array_child(array, (size_t)start + row));
        memmove(rows, rows + removed * stride, kept * stride);
        /* The release of the Array reads every row that it has room for. */
        memset(rows + kept * stride, 0, removed * stride);
        array->length -= removed;
    }
    xrt_place_update_end(&place);
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_vacate(XrtPlace binding, XrtManagedOps *ops, int64_t index) {
    XrtPlaceUpdate place = {0};
    XrtManagedStatus status = xrt_place_update_begin(binding, &place);
    if (status != XRT_MANAGED_OK) return status;
    XrtArrayBacking *array = (XrtArrayBacking *)xrt_place_update_owner(&place);
    const XrtRuntimeTypeSpec *layout = xrt_managed_ops_producer_spec(ops, array_element_retain, array_element_drop);
    XRT_PROVEN(layout ? array_inline_spec(&array->managed, layout->code.context) != NULL :
        xrt_backing_array_matches(&array->managed, XRT_BACKING_ARRAY_STRING), "the Array holds rows of the bound type");
    if (index < 0 || (uint64_t)index >= array->length) status = XRT_MANAGED_BOUNDS;
    else status = array_place_own(&place, ops, XRT_BACKING_ARRAY_STRING, layout, &array);
    if (status == XRT_MANAGED_OK && layout) {
        unsigned char *row = (unsigned char *)array + layout->fixed_size + (size_t)index * layout->stride;
        xrt_value_drop(layout->code.context, row);
        memset(row, 0, layout->stride);
    } else if (status == XRT_MANAGED_OK) {
        unsigned char *row = array->elements + (size_t)index * sizeof(XrtManagedHeader *);
        XrtManagedHeader *text = array_child(array, (size_t)index);
        memset(row, 0, sizeof(text));
        xrt_managed_drop(text);
    }
    xrt_place_update_end(&place);
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_json_edit_pinned(XrtPlace binding,
    XrtManagedOps *ops, const XrtJsonArrayInputs *input, bool setting, int64_t index) {
    XrtValuePlanSpec element;
    const XrtRuntimeTypeSpec *layout = array_inline_type(ops, &element);
    XRT_PROVEN(input && input->count == 1 && element.json_scalar &&
        xrt_value_json_input_valid(layout->code.context, input->rows),
        "a JSON Array edit names one pinned value of the element");
    return inline_array_edit(binding, ops, (InlineArrayEdit){.layout=layout,
        .row=input->rows, .row_owner=json_array_row_owner(input->rows), .setting=setting, .index=index});
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_copy_create(
    const XrtBackingTypes *types, XrtBackingArrayKind kind, const XrtArrayBacking *source, size_t capacity, XrtManagedHeader **empty) {
    XRT_PROVEN(source && (kind != XRT_BACKING_ARRAY_RUNE || xrt_backing_array_matches(&source->managed, kind)),
        "a copy names a source of its family");
    return array_create(types, (ArrayInput){kind, NULL, source, source->length, capacity}, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_capacity(const XrtManagedHeader *owner,
    XrtBackingArrayKind kind, int64_t *capacity) {
    XRT_PROVEN(capacity && xrt_backing_array_matches(owner,kind), "a capacity read names an Array of its family");
    const XrtArrayBacking *array = (const XrtArrayBacking *)owner;
    XRT_PROVEN(array->length <= array->capacity, "a live Array keeps its length within capacity");
    if (array->capacity > INT64_MAX) return XRT_MANAGED_OVERFLOW;
    *capacity = (int64_t)array->capacity;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_reserve_create(
    const XrtBackingTypes *types, XrtBackingArrayKind kind, const XrtManagedHeader *source, int64_t requested, XrtManagedHeader **empty) {
    XRT_PROVEN(types && requested >= 0, "callers reject a negative capacity");
    size_t capacity = (size_t)requested;
    if ((uint64_t)capacity != (uint64_t)requested) return XRT_MANAGED_OVERFLOW;
    int64_t current = 0;
    XrtManagedStatus status = xrt_array_backing_capacity(source,kind,&current);
    if (status != XRT_MANAGED_OK) return status;
    if (requested <= current) {
        XRT_PROVEN(empty && !*empty, "a reserve publishes into a true-empty output");
        if (!xrt_managed_retain((XrtManagedHeader *)source)) return XRT_MANAGED_REFCOUNT;
        *empty = (XrtManagedHeader *)source;
        return XRT_MANAGED_OK;
    }
    return xrt_array_backing_copy_create(types,kind,(const XrtArrayBacking *)source,capacity, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_rune_at(const XrtArrayBacking *array,
    size_t index, uint64_t *output) {
    XRT_PROVEN(array && output && xrt_backing_array_matches(&array->managed, XRT_BACKING_ARRAY_RUNE) &&
        array->length <= array->capacity, "a rune read names a live rune Array");
    if (index >= array->length) return XRT_MANAGED_BOUNDS;
    uint32_t rune;
    memcpy(&rune, array->elements + index * sizeof(rune), sizeof(rune));
    XRT_PROVEN(xr_text_rune_is_scalar(rune), "a rune Array holds scalar values");
    *output = rune;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_read_bits(const XrtArrayBacking *array,
    XrtBackingArrayKind kind, size_t index, uint64_t *output) {
    size_t stride = xrt_backing_array_stride(kind);
    XRT_PROVEN(array && output && stride && kind != XRT_BACKING_ARRAY_STRING &&
        array->length <= array->capacity && index < array->length &&
        (kind != XRT_BACKING_ARRAY_BOOL || xrt_backing_array_matches(&array->managed, kind)),
        "a scalar read names a live row");
    if (kind == XRT_BACKING_ARRAY_RUNE) return xrt_array_backing_rune_at(array, index, output);
    uint64_t bits = 0;
    if (stride == sizeof(bits)) memcpy(&bits, array->elements + index * stride, sizeof(bits));
    else {
        XrtArrayItem item = {.kind = kind};
        memcpy(&item.value, array->elements + index * stride, stride);
        bits = xrt_array_item_lane(&item);
    }
    XRT_PROVEN(kind != XRT_BACKING_ARRAY_BOOL || bits <= 1, "a Bool Array holds Bool values");
    *output = bits;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_string_at(const XrtArrayBacking *array,
    size_t index, const XrtStringBacking **output) {
    XRT_PROVEN(array && output && !*output && array->length <= array->capacity && index < array->length,
        "a String read names a live row and a true-empty output");
    XrtManagedHeader *child = array_child(array, index);
    XRT_PROVEN(child, "a live String row holds a String");
    *output = (const XrtStringBacking *)child;
    return XRT_MANAGED_OK;
}
