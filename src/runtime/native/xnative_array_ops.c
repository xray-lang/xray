/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_array_ops.c - Checked in-place edits and complete pending replacements
 *
 * KEY CONCEPT:
 *   All failing work precedes publication. Pending String owners occupy real
 *   tail slots so rollback uses the same iterative capacity walk as final drop.
 */
#include "xnative_array_ops.h"
#include "xnative_string_backing.h"
#include "xray_native_task.h"
#include "base/xchecks.h"
#include "os/os_random.h"
#include "shared/xr_byte_compare_core.h"
#include "shared/xr_byte_array_repeat_core.h"
#include "shared/xr_float_to_decimal.h"
#include "shared/xr_text_kernel.h"
#include <string.h>

XRAY_API XrtManagedStatus xrt_native_array_timing_equal(const XrtManagedHeader *left,
    const XrtManagedHeader *right, bool *equal) {
    if (!equal) return XRT_MANAGED_ARGUMENT;
    int64_t capacity = 0;
    XrtManagedStatus status = xrt_array_backing_capacity(left, XRT_BACKING_ARRAY_U8, &capacity);
    if (status != XRT_MANAGED_OK) return status;
    status = xrt_array_backing_capacity(right, XRT_BACKING_ARRAY_U8, &capacity);
    if (status != XRT_MANAGED_OK) return status;
    const XrtArrayBacking *a = (const XrtArrayBacking *)left;
    const XrtArrayBacking *b = (const XrtArrayBacking *)right;
    *equal = xr_crypto_core_timing_safe_equal(a->elements, a->length, 1u,
                                             b->elements, b->length, 1u);
    return XRT_MANAGED_OK;
}

static bool array_item_valid(const XrtArrayItem *item) {
    return item && xrt_backing_array_stride(item->kind) &&
        (item->kind != XRT_BACKING_ARRAY_STRING || item->value.string) &&
        (item->kind != XRT_BACKING_ARRAY_BOOL || item->value.u8 <= 1) &&
        (item->kind != XRT_BACKING_ARRAY_RUNE || xr_text_rune_is_scalar(item->value.rune));
}
static XrtManagedStatus array_update_check(const XrtArrayBacking *array,
    const XrtArrayUpdate *update, size_t *length) {
    if (!array || !update || !xrt_backing_array_matches(&array->managed, update->item.kind))
        return XRT_MANAGED_ARGUMENT;
    if (update->operation == XRT_ARRAY_UPDATE_REPEAT_BYTES) {
        if (update->item.kind != XRT_BACKING_ARRAY_U8 || array->length > array->capacity)
            return XRT_MANAGED_ARGUMENT;
        int64_t count = update->item.value.i64;
        if (update->index <= 0 || (uint64_t)update->index > array->length || count < 0)
            return XRT_MANAGED_BOUNDS;
        if (count > INT32_MAX || array->length > (size_t)(INT32_MAX - count))
            return XRT_MANAGED_OVERFLOW;
        *length = array->length + (size_t)count;
        return XRT_MANAGED_OK;
    }
    if (update->operation == XRT_ARRAY_UPDATE_RANDOM_BYTES) {
        if (update->item.kind != XRT_BACKING_ARRAY_U8 || update->index != 0 ||
            array->length > array->capacity)
            return XRT_MANAGED_ARGUMENT;
        if (array->capacity > (size_t)INT64_MAX || array->capacity > SIZE_MAX - sizeof(*array))
            return XRT_MANAGED_OVERFLOW;
        *length = array->length;
        return XRT_MANAGED_OK;
    }
    if (update->operation == XRT_ARRAY_UPDATE_UNSHARE) {
        if (update->index != 0 || array->length > array->capacity)
            return XRT_MANAGED_ARGUMENT;
        *length = array->length;
        return XRT_MANAGED_OK;
    }
    if (array->length > array->capacity || !array_item_valid(&update->item))
        return XRT_MANAGED_ARGUMENT;
    if (update->operation == XRT_ARRAY_UPDATE_SET) {
        if (update->index < 0 || (uint64_t)update->index >= array->length) return XRT_MANAGED_BOUNDS;
        *length = array->length;
    } else if (update->operation == XRT_ARRAY_UPDATE_PUSH) {
        size_t stride = xrt_backing_array_stride(update->item.kind);
        size_t maximum = (SIZE_MAX - sizeof(XrtArrayBacking)) / stride;
        if (array->length >= maximum || array->length >= INT64_MAX) return XRT_MANAGED_OVERFLOW;
        *length = array->length + 1;
    } else return XRT_MANAGED_ARGUMENT;
    return XRT_MANAGED_OK;
}
static XrtManagedHeader *array_owned_child(const XrtArrayBacking *array, size_t index) {
    XrtManagedHeader *child = NULL;
    memcpy(&child, array->elements + index * sizeof(child), sizeof(child));
    return child;
}
static void array_store_scalar(unsigned char *destination, const XrtArrayItem *item) {
    switch (item->kind) {
    case XRT_BACKING_ARRAY_I64: memcpy(destination, &item->value.i64, sizeof(item->value.i64)); break;
    case XRT_BACKING_ARRAY_BOOL: case XRT_BACKING_ARRAY_U8:
        memcpy(destination, &item->value.u8, sizeof(item->value.u8)); break;
    case XRT_BACKING_ARRAY_U32: memcpy(destination, &item->value.u32, sizeof(item->value.u32)); break;
    case XRT_BACKING_ARRAY_U64: memcpy(destination, &item->value.u64, sizeof(item->value.u64)); break;
    case XRT_BACKING_ARRAY_F64: memcpy(destination, &item->value.f64, sizeof(item->value.f64)); break;
    case XRT_BACKING_ARRAY_RUNE: {
        uint32_t rune = (uint32_t)item->value.rune;
        memcpy(destination, &rune, sizeof(rune));
        break;
    }
    default: XR_CHECK(false, "only an admitted scalar item reaches scalar storage"); break;
    }
}
static void array_repeat_bytes(XrtArrayBacking *array, size_t prefix, const XrtArrayUpdate *update) {
    XrByteArrayRepeatView view = {array->elements, (int64_t)prefix, (int64_t)array->capacity, XR_ELEM_U8, true};
    XrByteArrayRepeatResult result = xr_byte_array_repeat_tail_core(&view,
        update->index, update->item.value.i64, NULL, NULL);
    XR_CHECK(result.status == XR_BYTE_ARRAY_REPEAT_OK, "checked repeat range fits the backing");
}
static XrtManagedStatus array_finish(XrtManagedFrame *frame, size_t slot, XrtManagedStatus status) {
    if (status == XRT_MANAGED_OK) status = xrt_managed_slot_commit(frame, slot);
    if (status != XRT_MANAGED_OK)
        XR_CHECK(xrt_managed_slot_abort(frame, slot) == XRT_MANAGED_OK, "only this factory's prepared candidate is aborted");
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_try_update(XrtArrayBacking *array,
    const XrtArrayUpdate *update, bool *applied) {
    if (!applied) return XRT_MANAGED_ARGUMENT;
    *applied = false;
    size_t length = 0;
    XrtManagedStatus status = array_update_check(array, update, &length);
    if (status != XRT_MANAGED_OK) return status;
    if (update->operation == XRT_ARRAY_UPDATE_UNSHARE) {
        *applied = xr_signed_rc_unique(&array->managed.references);
        return XRT_MANAGED_OK;
    }
    if (update->operation == XRT_ARRAY_UPDATE_RANDOM_BYTES) {
        if (!length) {
            *applied = true;
        } else if (xr_signed_rc_unique(&array->managed.references)) {
            xr_random_bytes(array->elements, length);
            *applied = true;
        }
        return XRT_MANAGED_OK;
    }
    if (update->operation == XRT_ARRAY_UPDATE_REPEAT_BYTES) {
        if (length == array->length) {
            *applied = true;
            return XRT_MANAGED_OK;
        }
        if (length <= array->capacity && xr_signed_rc_unique(&array->managed.references)) {
            array_repeat_bytes(array, array->length, update);
            array->length = length;
            *applied = true;
        }
        return XRT_MANAGED_OK;
    }
    int32_t references = xr_signed_rc_read(&array->managed.references);
    if ((references != 1 && references != -1) || length > array->capacity) return XRT_MANAGED_OK;
    XrtManagedHeader *child = update->item.kind == XRT_BACKING_ARRAY_STRING ? &update->item.value.string->managed : NULL;
    if (child && !xrt_managed_retain(child)) return XRT_MANAGED_REFCOUNT;
    if (!xr_signed_rc_unique(&array->managed.references)) { xrt_managed_drop(child); return XRT_MANAGED_OK; }
    size_t index = update->operation == XRT_ARRAY_UPDATE_PUSH ? array->length : (size_t)update->index;
    size_t stride = xrt_backing_array_stride(update->item.kind);
    XrtManagedHeader *old = child && update->operation == XRT_ARRAY_UPDATE_SET ? array_owned_child(array, index) : NULL;
    if (child) memcpy(array->elements + index * stride, &child, sizeof(child));
    else array_store_scalar(array->elements + index * stride, &update->item);
    array->length = length;
    *applied = true;
    xrt_managed_drop(old);
    return XRT_MANAGED_OK;
}
static XrtManagedStatus array_update_create(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, const XrtArrayBacking *source, const XrtArrayUpdate *update,
    const XrtManagedSlotReservation *reservation) {
    size_t length = 0, capacity = 0;
    XrtManagedStatus status = array_update_check(source, update, &length);
    if (status != XRT_MANAGED_OK) return status;
    size_t stride = xrt_backing_array_stride(update->item.kind);
    if (!types || !types->arrays[update->item.kind]) return XRT_MANAGED_ARGUMENT;
    status = xrt_array_backing_growth_capacity(sizeof(XrtArrayBacking), source->capacity, length, stride, &capacity);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader *payload = NULL;
    size_t bytes=sizeof(XrtArrayBacking)+capacity*stride;
    XrtManagedOps *ops = types->arrays[update->item.kind];
    bool scalar = update->item.kind != XRT_BACKING_ARRAY_STRING;
    if (!reservation) status = xrt_managed_slot_prepare(frame, slot, ops, bytes, &payload);
    else if (scalar) status = xrt_managed_slot_reserved_prepare_scalar_tail(reservation, ops, bytes, &payload);
    else status = xrt_managed_slot_reserved_prepare(reservation, ops, bytes, &payload);
    if (status != XRT_MANAGED_OK) return status;
    XrtArrayBacking *array = (XrtArrayBacking *)payload;
    /* An unshare copies every element and changes none. */
    size_t changed = update->operation == XRT_ARRAY_UPDATE_PUSH ? source->length :
        update->operation == XRT_ARRAY_UPDATE_UNSHARE ? SIZE_MAX : (size_t)update->index;
    if (!scalar) {
        for (size_t i = 0; i < length; ++i) {
            XrtManagedHeader *child = i == changed ? &update->item.value.string->managed : array_owned_child(source, i);
            if (!xrt_managed_retain(child)) { status = XRT_MANAGED_REFCOUNT; break; }
            memcpy(array->elements + i * stride, &child, sizeof(child));
            array->length = i + 1;
        }
    } else if (update->operation == XRT_ARRAY_UPDATE_RANDOM_BYTES) {
        if (length) xr_random_bytes(array->elements, length);
    } else {
        /* Both extents were bounded above. Only initialized scalar elements
         * cross to the still-private replacement. */
        memcpy(array->elements, source->elements, source->length * stride);
        if (update->operation == XRT_ARRAY_UPDATE_REPEAT_BYTES) array_repeat_bytes(array, source->length, update);
        else if (changed != SIZE_MAX) array_store_scalar(array->elements + changed * stride, &update->item);
    }
    if (status == XRT_MANAGED_OK) array->length = length;
    if (!reservation) return array_finish(frame,slot,status);
    if (status==XRT_MANAGED_OK) status=xrt_managed_slot_reserved_commit(reservation);
    if (status!=XRT_MANAGED_OK)
        XR_CHECK(xrt_managed_slot_reserved_abort(reservation)==XRT_MANAGED_OK,
            "the registered factory aborts only its own prepared candidate");
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_update_create(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, const XrtArrayBacking *source, const XrtArrayUpdate *update) {
    return array_update_create(frame,slot,types,source,update,NULL);
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_repeat_bytes_create(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, const XrtManagedHeader *source, int64_t distance, int64_t count) {
    if (!types || !types->arrays[XRT_BACKING_ARRAY_U8] ||
        !xrt_backing_array_matches(source, XRT_BACKING_ARRAY_U8)) return XRT_MANAGED_ARGUMENT;
    const XrtArrayBacking *array = (const XrtArrayBacking *)source;
    const XrtArrayUpdate update = {.operation=XRT_ARRAY_UPDATE_REPEAT_BYTES, .index=distance,
        .item={.kind=XRT_BACKING_ARRAY_U8, .value.i64=count}};
    if (count) return xrt_array_backing_update_create(frame, slot, types, array, &update);
    size_t length = 0;
    XrtManagedStatus status = array_update_check(array, &update, &length);
    return status == XRT_MANAGED_OK ? xrt_backing_slot_copy(frame, slot, source) : status;
}
typedef struct ArrayBindingUpdate {
    const XrtArrayUpdate *update;
    XrtArrayBacking *source;
    bool applied;
} ArrayBindingUpdate;
static XrtManagedStatus array_binding_try(XrtManagedHeader *value, void *context) {
    ArrayBindingUpdate *binding=context;
    binding->source=(XrtArrayBacking *)value;
    return xrt_array_backing_try_update(binding->source,binding->update,&binding->applied);
}
/* A unique scalar backing grows in place: the allocation may move, so every
 * borrow of the old backing must already have ended. A shared or String
 * backing returns without growing and takes the copying replacement. */
static XrtManagedStatus array_grow_local_scalar(const XrtManagedSlotReservation *reservation,
    XrtBackingArrayKind kind, const XrtBackingTypes *types, ArrayBindingUpdate *edit) {
    size_t length = edit->source->length, capacity = 0, stride = xrt_backing_array_stride(kind);
    if (kind == XRT_BACKING_ARRAY_STRING || edit->update->operation != XRT_ARRAY_UPDATE_PUSH) return XRT_MANAGED_OK;
    XrtManagedStatus status = xrt_array_backing_growth_capacity(sizeof(XrtArrayBacking),
        edit->source->capacity, length + 1, stride, &capacity);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader *grown = NULL;
    status = xrt_managed_slot_reserved_grow_scalar_tail(reservation, types->arrays[kind],
        sizeof(XrtArrayBacking) + capacity * stride, &grown);
    if (status != XRT_MANAGED_OK || !grown) return status;
    XrtArrayBacking *array = (XrtArrayBacking *)grown;
    array_store_scalar(array->elements + length * stride, &edit->update->item);
    array->length = length + 1;
    edit->source = NULL;
    edit->applied = true;
    return XRT_MANAGED_OK;
}
static XrtManagedStatus array_update_place(XrtPlace binding, XrtBackingArrayKind kind,
    XrtManagedFrame *frame, size_t temporary, const XrtBackingTypes *types, const XrtArrayUpdate *update,
    bool allow_growth) {
    if (!xrt_backing_array_stride(kind) || !update || kind!=update->item.kind ||
        !types || !types->arrays[kind]) return XRT_MANAGED_ARGUMENT;
    XrtPlaceReplacement replacement={0};
    XrtManagedStatus status=xrt_place_replacement_begin(binding,frame,temporary,&replacement);
    if (status!=XRT_MANAGED_OK) return status;
    ArrayBindingUpdate edit={.update=update};
    status=xrt_managed_slot_reserved_apply(&replacement,array_binding_try,&edit);
    if (status == XRT_MANAGED_OK && !edit.applied && allow_growth &&
        edit.source->length == edit.source->capacity)
        status = array_grow_local_scalar(&replacement, kind, types, &edit);
    if (status==XRT_MANAGED_OK && !edit.applied) {
        status=array_update_create(frame,temporary,types,edit.source,update,&replacement);
        if (status==XRT_MANAGED_OK) status=xrt_place_replacement_publish(&replacement);
    }
    XR_CHECK(xrt_place_replacement_end(&replacement)==XRT_MANAGED_OK,
        "every registered update releases its actual domains after cleanup");
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_array_update_place(XrtPlace binding, XrtBackingArrayKind kind,
    XrtManagedFrame *frame, size_t temporary, const XrtBackingTypes *types, const XrtArrayUpdate *update) {
    return array_update_place(binding, kind, frame, temporary, types, update, false);
}
XR_FUNCDEF XrtManagedStatus xrt_array_held_update_place(XrtPlace binding, XrtBackingArrayKind kind,
    XrtManagedFrame *frame, size_t temporary, const XrtBackingTypes *types, const XrtArrayUpdate *update) {
    if (!binding.frame || binding.external || kind == XRT_BACKING_ARRAY_STRING) return XRT_MANAGED_ARGUMENT;
    return array_update_place(binding, kind, frame, temporary, types, update, true);
}
typedef struct ArrayShiftI64 {
    const XrtArrayBacking *source;
    XrtArrayI64Shift result;
} ArrayShiftI64;
static XrtManagedStatus array_shift_read(XrtManagedHeader *value, void *context) {
    if (!xrt_backing_array_matches(value, XRT_BACKING_ARRAY_I64)) return XRT_MANAGED_ARGUMENT;
    const XrtArrayBacking *array = (const XrtArrayBacking *)value;
    if (array->length > array->capacity || array->capacity > (SIZE_MAX - sizeof(*array)) / sizeof(int64_t) ||
        array->length > (size_t)INT64_MAX) return XRT_MANAGED_ARGUMENT;
    ArrayShiftI64 *shift = context;
    shift->source = array;
    shift->result.present = array->length != 0;
    if (shift->result.present) memcpy(&shift->result.value, array->elements, sizeof(int64_t));
    return XRT_MANAGED_OK;
}

XR_FUNCDEF XrtManagedStatus xrt_array_shift_i64_place(XrtPlace place, XrtManagedFrame *frame, size_t workspace,
    const XrtBackingTypes *types, XrtArrayI64Shift *output, uint32_t source) {
    if (!types || !types->arrays[XRT_BACKING_ARRAY_I64] || !output) return XRT_MANAGED_ARGUMENT;
    XrtPlaceReplacement replacement = {0};
    XrtManagedStatus status = xrt_place_replacement_begin(place, frame, workspace, &replacement);
    if (status != XRT_MANAGED_OK) return status;
    ArrayShiftI64 shift = {0};
    status = xrt_managed_slot_reserved_apply(&replacement, array_shift_read, &shift);
    if (status == XRT_MANAGED_OK) shift.result.cancelled = xrt_native_task_begin_cancel_unwind(source);
    if (status == XRT_MANAGED_OK && shift.result.present && !shift.result.cancelled) {
        XrtManagedHeader *payload = NULL;
        size_t remaining = shift.source->length - 1;
        size_t bytes = sizeof(XrtArrayBacking) + shift.source->capacity * sizeof(int64_t);
        status = xrt_managed_slot_reserved_prepare_scalar_tail(&replacement, types->arrays[XRT_BACKING_ARRAY_I64],
            bytes, &payload);
        if (status == XRT_MANAGED_OK) {
            XrtArrayBacking *tail = (XrtArrayBacking *)payload;
            memcpy(tail->elements, shift.source->elements + sizeof(int64_t), remaining * sizeof(int64_t));
            tail->length = remaining;
            status = xrt_managed_slot_reserved_commit(&replacement);
        }
        if (status == XRT_MANAGED_OK) {
            /* Latch cancellation without unwinding either reserved domain. The
             * verified failure edge runs the caller's cleanup after retirement. */
            shift.result.cancelled = xrt_native_task_begin_cancel_unwind(source);
            if (!shift.result.cancelled) status = xrt_place_replacement_publish(&replacement);
        }
    }
    XR_CHECK(xrt_place_replacement_end(&replacement) == XRT_MANAGED_OK,
        "shift releases the same field and staging domains after retirement");
    if (status == XRT_MANAGED_OK)
        *output = shift.result.cancelled ? (XrtArrayI64Shift){.cancelled=true} : shift.result;
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_array_backing_get(const XrtArrayBacking *array,
    XrtBackingArrayKind kind, int64_t index, XrtArrayItem *output) {
    if (kind == XRT_BACKING_ARRAY_RUNE) {
        XrtArrayItem rune = {.kind = kind};
        if (!output) return XRT_MANAGED_ARGUMENT;
        XrtManagedStatus status = xrt_array_backing_rune_at(array, index < 0 ? SIZE_MAX : (size_t)index,
            &rune.value.rune);
        if (status == XRT_MANAGED_OK) *output = rune;
        return status;
    }
    size_t stride = xrt_backing_array_stride(kind);
    if (!array || !stride || !output || array->length > array->capacity) return XRT_MANAGED_ARGUMENT;
    if (kind == XRT_BACKING_ARRAY_BOOL && !xrt_backing_array_matches(&array->managed, kind))
        return XRT_MANAGED_ARGUMENT;
    if (index < 0 || (uint64_t)index >= array->length) return XRT_MANAGED_BOUNDS;
    XrtArrayItem item = {.kind=kind};
    const unsigned char *element = array->elements + (size_t)index * stride;
    switch (kind) {
    case XRT_BACKING_ARRAY_I64: memcpy(&item.value.i64, element, sizeof(item.value.i64)); break;
    case XRT_BACKING_ARRAY_U8: memcpy(&item.value.u8, element, sizeof(item.value.u8)); break;
    case XRT_BACKING_ARRAY_BOOL:
        if (*element > 1) return XRT_MANAGED_ARGUMENT;
        item.value.u8 = *element;
        break;
    case XRT_BACKING_ARRAY_U32: memcpy(&item.value.u32, element, sizeof(item.value.u32)); break;
    case XRT_BACKING_ARRAY_U64: memcpy(&item.value.u64, element, sizeof(item.value.u64)); break;
    case XRT_BACKING_ARRAY_F64: memcpy(&item.value.f64, element, sizeof(item.value.f64)); break;
    case XRT_BACKING_ARRAY_STRING:
        item.value.string = (XrtStringBacking *)array_owned_child(array, (size_t)index);
        if (!item.value.string) return XRT_MANAGED_ARGUMENT;
        break;
    default: XR_CHECK(false, "an admitted Array kind has one read representation"); break;
    }
    *output = item;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_repeat_create(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, const XrtArrayItem *fill, int64_t count) {
    if (!types || !array_item_valid(fill) || !types->arrays[fill->kind] || count < 0) return XRT_MANAGED_ARGUMENT;
    size_t stride = xrt_backing_array_stride(fill->kind), capacity = 0;
    XrtManagedStatus status = xrt_array_backing_growth_capacity(sizeof(XrtArrayBacking), 0, (size_t)count, stride, &capacity);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader *payload = NULL;
    status = xrt_managed_slot_prepare(frame, slot, types->arrays[fill->kind],
        sizeof(XrtArrayBacking) + capacity * stride, &payload);
    if (status != XRT_MANAGED_OK) return status;
    XrtArrayBacking *array = (XrtArrayBacking *)payload;
    for (size_t i = 0; i < (size_t)count; ++i) {
        if (fill->kind == XRT_BACKING_ARRAY_STRING) {
            XrtManagedHeader *child = &fill->value.string->managed;
            if (!xrt_managed_retain(child)) { status = XRT_MANAGED_REFCOUNT; break; }
            memcpy(array->elements + i * stride, &child, sizeof(child));
            array->length = i + 1;
        } else array_store_scalar(array->elements + i * stride, fill);
    }
    if (status == XRT_MANAGED_OK) array->length = (size_t)count;
    return array_finish(frame, slot, status);
}

typedef struct ArrayFormat {
    const XrtArrayBacking *array;
    XrtBackingArrayKind kind;
} ArrayFormat;
static int array_format_read(const void *context, XrValueFormatNode node, XrValueFormatView *view) {
    const ArrayFormat *format = context;
    if (node.type == XRT_BACKING_ARRAY_COUNT) {
        view->kind = XR_VALUE_FORMAT_ARRAY;
        view->unsigned_value = format->array->length;
    } else if (node.type == XRT_BACKING_ARRAY_STRING) {
        const XrtStringBacking *string = NULL;
        memcpy(&string, node.value, sizeof(string));
        if (!string) return 0;
        view->kind = XR_VALUE_FORMAT_BYTES;
        view->bytes = (const unsigned char *)string->bytes;
        view->size = string->length;
        view->quote = '"';
    } else if (node.type == XRT_BACKING_ARRAY_I64) {
        view->kind = XR_VALUE_FORMAT_SIGNED;
        memcpy(&view->signed_value, node.value, sizeof(view->signed_value));
    } else if (node.type == XRT_BACKING_ARRAY_F64) {
        uint64_t bits;
        memcpy(&bits, node.value, sizeof(bits));
        view->kind = XR_VALUE_FORMAT_BYTES;
        view->bytes = view->scalar_bytes;
        return xr_float_to_decimal(64, bits, (char *)view->scalar_bytes, sizeof(view->scalar_bytes), &view->size);
    } else if (node.type == XRT_BACKING_ARRAY_BOOL) {
        view->kind = XR_VALUE_FORMAT_BOOL;
        view->unsigned_value = *(const uint8_t *)node.value;
        return view->unsigned_value <= 1;
    } else {
        view->kind = XR_VALUE_FORMAT_UNSIGNED;
        if (node.type == XRT_BACKING_ARRAY_U8) view->unsigned_value = *(const uint8_t *)node.value;
        else if (node.type == XRT_BACKING_ARRAY_U32) {
            uint32_t word;
            memcpy(&word, node.value, sizeof(word));
            view->unsigned_value = word;
        } else memcpy(&view->unsigned_value, node.value, sizeof(view->unsigned_value));
    }
    return 1;
}
static int array_format_child(const void *context, XrValueFormatNode node, uint32_t index, XrValueFormatNode *child) {
    const ArrayFormat *format = context;
    if (node.type != XRT_BACKING_ARRAY_COUNT || index >= format->array->length) return 0;
    *child = (XrValueFormatNode){format->array->elements + (size_t)index * xrt_backing_array_stride(format->kind),
        (uint16_t)format->kind};
    return 1;
}
XR_FUNCDEF XrtManagedStatus xrt_array_backing_display_create(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, const XrtArrayBacking *array, XrtBackingArrayKind kind) {
    if (!types || !types->string || !array || kind == XRT_BACKING_ARRAY_RUNE ||
        !xrt_backing_array_stride(kind) || array->length > array->capacity)
        return XRT_MANAGED_ARGUMENT;
    if (array->length > INT64_MAX) return XRT_MANAGED_OVERFLOW;
    ArrayFormat format = {array, kind};
    XrValueFormatReader reader = {&format, array_format_read, array_format_child};
    return xrt_string_backing_format_create(frame, slot, types, reader,
        (XrValueFormatNode){array, XRT_BACKING_ARRAY_COUNT});
}
