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
#include "xnative_status.h"
#include "base/xchecks.h"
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
    if (input.kind != XRT_BACKING_ARRAY_STRING) {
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
XR_UNUSED static bool input_rows_present(ArrayInput input) {
    if (input.copy) return input.copy->length <= input.copy->capacity;
    if (input.count && !input.values) return false;
    if (input.kind != XRT_BACKING_ARRAY_STRING) return true;
    XrtStringBacking *const *strings = input.values;
    for (size_t i = 0; i < input.count; ++i)
        if (!strings[i]) return false;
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
XR_FUNCDEF XrtManagedStatus xrt_array_backing_u8_create(
    const XrtBackingTypes *types, const uint8_t *values, size_t count, size_t capacity, XrtManagedHeader **empty) {
    return array_create(types, (ArrayInput){XRT_BACKING_ARRAY_U8, values, NULL, count, capacity}, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_u64_create(
    const XrtBackingTypes *types, const uint64_t *values, size_t count, size_t capacity, XrtManagedHeader **empty) {
    return array_create(types, (ArrayInput){XRT_BACKING_ARRAY_U64, values, NULL, count, capacity}, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_f64_create(
    const XrtBackingTypes *types, const double *values, size_t count, size_t capacity, XrtManagedHeader **empty) {
    return array_create(types, (ArrayInput){XRT_BACKING_ARRAY_F64, values, NULL, count, capacity}, empty);
}

/* These callbacks identify the Array producer, even when another physical
 * object independently owns a lease on the same inline plan. */
static bool array_element_retain(void *element) { return xrt_value_plan_retain(element); }
static void array_element_drop(void *element) { xrt_value_plan_drop(element); }

XR_FUNCDEF XrtManagedStatus xrt_array_backing_inline_bind(XrtBillingOwner *billing,
    const XrtValuePlan *element, XrtManagedOps **empty) {
    XRT_PROVEN(billing && element && empty && !*empty, "an inline Array binding names its element and output");
    XrtValuePlanSpec shape;
    (void)xrt_value_plan_view(element, &shape);
    XRT_PROVEN(xrt_value_inline_array_element_supported(shape.kind, shape.class_storage) && shape.size,
        "an inline Array element is an admitted row");
    size_t alignment = shape.alignment > alignof(XrtArrayBacking) ? shape.alignment : alignof(XrtArrayBacking);
    XrtRuntimeTypeSpec spec = {
        .fixed_size = (sizeof(XrtArrayBacking) + alignment - 1) & ~(alignment - 1), .alignment = alignment,
        .capacity_offset = offsetof(XrtArrayBacking, capacity), .stride = shape.size,
        .code = {(void *)element, array_element_retain, array_element_drop},
        .tail_child_offsets = shape.owned_offsets, .tail_child_count = shape.owned_count
    };
    XrtRuntimeTypePlan *plan = NULL;
    XrtManagedStatus status = xrt_runtime_type_plan_new_value(billing, &spec, SIZE_MAX, &plan);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(billing, plan, empty);
    xrt_runtime_type_plan_drop(plan);
    return status;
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
    const XrtRuntimeTypeSpec *spec = xrt_managed_ops_producer_spec(ops, array_element_retain, array_element_drop);
    XRT_PROVEN(spec, "the ops bind an inline Array");
    XrtValuePlanSpec element;
    XrtManagedStatus status = xrt_value_plan_view(spec->code.context, &element);
    XRT_PROVEN(count <= capacity && (!count || (rows && !((uintptr_t)rows % element.alignment))) &&
        inline_rows_assignable(spec, &element, rows, count) && empty && !*empty,
        "inline Array rows are aligned rows of the element and the output is true-empty");
    size_t bytes = array_bytes(spec->fixed_size, spec->stride, capacity);
    if (!bytes) return XRT_MANAGED_OVERFLOW;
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

static const XrtRuntimeTypeSpec *array_inline_spec(const XrtManagedHeader *owner, const XrtValuePlan *element) {
    const XrtRuntimeTypeSpec *spec = xrt_managed_producer_spec(owner, array_element_retain, array_element_drop);
    return element && spec && spec->code.context == element ? spec : NULL;
}
XR_FUNCDEF bool xrt_array_backing_inline_matches(const XrtManagedHeader *owner, const XrtValuePlan *element) {
    return array_inline_spec(owner, element) != NULL;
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

typedef struct InlineClassAppend {
    const XrtRuntimeTypeSpec *layout;
    XrtManagedHeader *item;
    XrtArrayBacking *source;
    bool applied;
} InlineClassAppend;

static XrtManagedStatus inline_class_append_try(XrtManagedHeader *owner, void *context) {
    InlineClassAppend *edit = context;
    XR_UNUSED const XrtRuntimeTypeSpec *layout = array_inline_spec(owner, edit->layout->code.context);
    XrtArrayBacking *array = (XrtArrayBacking *)owner;
    XRT_PROVEN(layout && layout->fixed_size == edit->layout->fixed_size && layout->stride == edit->layout->stride &&
        array->length <= array->capacity && array->capacity <= INT64_MAX &&
        array_bytes(layout->fixed_size, layout->stride, array->capacity),
        "the bound place holds a whole Array of the same class rows");
    if (array->length == INT64_MAX) return XRT_MANAGED_OVERFLOW;
    edit->source = array;

    int32_t references = xr_signed_rc_read(&owner->references);
    if ((references != 1 && references != -1) || array->length == array->capacity)
        return XRT_MANAGED_OK;
    if (!xrt_managed_retain(edit->item)) return XRT_MANAGED_REFCOUNT;
    if (!xr_signed_rc_unique(&owner->references)) {
        xrt_managed_drop(edit->item);
        return XRT_MANAGED_OK;
    }
    unsigned char *tail = (unsigned char *)array + edit->layout->fixed_size;
    memcpy(tail + array->length * edit->layout->stride, &edit->item, sizeof(edit->item));
    ++array->length;
    edit->applied = true;
    return XRT_MANAGED_OK;
}

static XrtManagedStatus inline_class_append_create(XrtManagedOps *ops, const InlineClassAppend *edit,
    XrtManagedHeader **empty) {
    const XrtRuntimeTypeSpec *layout = edit->layout;
    const XrtArrayBacking *source = edit->source;
    size_t length = source->length + 1, capacity = 0;
    XrtManagedStatus status = xrt_array_backing_growth_capacity(layout->fixed_size,
        source->capacity, length, layout->stride, &capacity);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedPending pending = {0};
    status = xrt_managed_prepare(ops, array_bytes(layout->fixed_size, layout->stride, capacity), &pending);
    if (status != XRT_MANAGED_OK) return status;

    XrtArrayBacking *array = (XrtArrayBacking *)pending.value;
    XR_CHECK(array->capacity == capacity, "the checked tail extent fixes inline Array capacity");
    const unsigned char *input = (const unsigned char *)source + layout->fixed_size;
    unsigned char *output = (unsigned char *)array + layout->fixed_size;
    for (size_t row = 0; row < length && status == XRT_MANAGED_OK; ++row) {
        size_t offset = row * layout->stride;
        const void *element = row < source->length ? input + offset : (const void *)&edit->item;
        status = xrt_value_copy_empty(layout->code.context, element, output + offset);
        if (status == XRT_MANAGED_OK) array->length = row + 1;
    }
    if (status == XRT_MANAGED_OK) status = xrt_managed_commit(&pending, empty);
    /* Abort retires the rows this call copied. */
    if (status != XRT_MANAGED_OK) xrt_managed_abort(&pending);
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_inline_class_append(XrtPlace binding,
    XrtManagedOps *ops, const XrtValuePlan *element, XrtManagedHeader *item) {
    const XrtRuntimeTypeSpec *layout = xrt_managed_ops_producer_spec(ops, array_element_retain, array_element_drop);
    XRT_PROVEN(binding.frame && !binding.external && binding.nulls == XRT_PLACE_NONNULL &&
        layout && layout->code.context == element && layout->stride == sizeof(item) &&
        xrt_class_backing_assignable(item, element),
        "a class row append targets a nonnull frame Array of the item's class");

    XrtPlaceUpdate place = {0};
    XrtManagedStatus status = xrt_place_update_begin(binding, &place);
    if (status != XRT_MANAGED_OK) return status;
    InlineClassAppend edit = {.layout=layout, .item=item};
    status = inline_class_append_try(xrt_place_update_owner(&place), &edit);
    if (status == XRT_MANAGED_OK && !edit.applied) {
        XrtManagedHeader *made = NULL;
        status = inline_class_append_create(ops, &edit, &made);
        if (status == XRT_MANAGED_OK) xrt_place_update_publish(&place, made);
    }
    xrt_place_update_end(&place);
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_copy_create(
    const XrtBackingTypes *types, XrtBackingArrayKind kind, const XrtArrayBacking *source, size_t capacity, XrtManagedHeader **empty) {
    XRT_PROVEN(source, "a copy names its source");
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
XR_FUNCDEF XrtManagedStatus xrt_array_backing_read_bits(const XrtArrayBacking *array,
    XrtBackingArrayKind kind, size_t index, uint64_t *output) {
    size_t stride = xrt_backing_array_stride(kind);
    XRT_PROVEN(array && output && stride && kind != XRT_BACKING_ARRAY_STRING &&
        array->length <= array->capacity && index < array->length, "a scalar read names a live row");
    uint64_t bits = 0;
    if (kind == XRT_BACKING_ARRAY_U8) bits = array->elements[index];
    else memcpy(&bits, array->elements + index * stride, sizeof(bits));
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
