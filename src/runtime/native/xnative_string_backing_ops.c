/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_string_backing_ops.c - Shared text algorithms with real slot owners
 *
 * KEY CONCEPT:
 *   Admitted sources need no UTF-8 revalidation. Complete derived bytes and
 *   cached scalar counts precede publication and release of the old owner.
 */
#include "xnative_string_backing_ops.h"
#include "xnative_array_backing.h"
#include "xnative_place.h"
#include "xnative_status.h"
#include "xray_native_values.h"
#include "base/xchecks.h"
#include "shared/xr_string_core.h"
#include "shared/xr_string_parse_core.h"
#include "shared/xr_text_kernel.h"
#include "shared/xr_float_to_decimal.h"
#include <limits.h>

XRAY_API bool xrt_native_string_try_parse_i64(const XrtStringBacking *string, int64_t *output) {
    XR_DCHECK(string && output, "integer conversion requires a live String and scalar destination");
    XrStringParseIntResult parsed = xr_string_parse_int64(string->bytes, string->length);
    if (parsed.failure != XR_NUMBER_PARSE_OK) return false;
    *output = parsed.value;
    return true;
}
XRAY_API bool xrt_native_string_try_parse_f64(const XrtStringBacking *string, double *output) {
    XR_DCHECK(string && output, "float conversion requires a live String and scalar destination");
    XrStringParseFloatResult parsed = xr_string_parse_float64(string->bytes, string->length);
    if (parsed.failure != XR_NUMBER_PARSE_OK) return false;
    *output = parsed.value;
    return true;
}
XRAY_API bool xrt_native_string_try_parse_bool(const XrtStringBacking *string, bool *output) {
    XR_DCHECK(string && output, "boolean conversion requires a live String and scalar destination");
    XrStringParseBoolResult parsed = xr_string_parse_bool(string->bytes, string->length);
    if (parsed.failure != XR_NUMBER_PARSE_OK) return false;
    *output = parsed.value;
    return true;
}

static XrtManagedStatus string_prepare(const XrtBackingTypes *types, size_t length, size_t runes,
    XrtManagedPending *pending, XrtStringBacking **output) {
    XRT_PROVEN(types && types->string, "derived Strings use bound backing types");
    if (length > SIZE_MAX - sizeof(XrtStringBacking) - 1) return XRT_MANAGED_OVERFLOW;
    XrtStringBacking *string = NULL;
    XrtManagedStatus status = xrt_string_backing_prepare(types->string,
        sizeof(XrtStringBacking) + length + 1, pending, &string);
    if (status == XRT_MANAGED_OK) {
        XR_CHECK(string->capacity == length + 1, "derived bytes use the actual pending extent");
        string->length = length;
        string->runes = runes;
        string->bytes[length] = 0;
        *output = string;
    }
    return status;
}
static XrtManagedStatus string_bytes_create(
    const XrtBackingTypes *types, const char *bytes, size_t length, size_t runes, XrtManagedHeader **empty) {
    XrtStringBacking *string = NULL;
    XrtManagedPending pending = {0};
    XrtManagedStatus status = string_prepare(types, length, runes, &pending, &string);
    if (status != XRT_MANAGED_OK) return status;
    if (length) memcpy(string->bytes, bytes, length);
    return xrt_string_backing_publish(&pending, empty);
}
static XrtManagedStatus search_extent(const XrtStringBacking *text, const XrtStringBacking *search) {
    XRT_PROVEN(text && search, "a search receives two Strings");
    if (text->runes > INT64_MAX || text->length > PTRDIFF_MAX || search->length > PTRDIFF_MAX)
        return XRT_MANAGED_OVERFLOW;
    return XRT_MANAGED_OK;
}
/* A scalar ordinal and the byte offset where that scalar begins. */
typedef struct ScalarBoundary { size_t scalar, offset; } ScalarBoundary;
/* A boundary closer than this to a known one is cheaper to find again than to
 * publish to other readers of the String. */
enum { SCALAR_BOUNDARY_STEP = 32 };
static void scalar_boundary_record(const XrtStringBacking *text, ScalarBoundary at) {
    if (text->length > UINT32_MAX) return;
    atomic_store_explicit(&((XrtStringBacking *)text)->cached_boundary, (uint64_t)at.scalar << 32 | at.offset, memory_order_relaxed);
}
/* Finds a scalar from the nearest boundary among the start, the end, the last
 * recorded one and `known`. Reading a String front to back or back to front
 * therefore visits each byte once in all, not once for every read. */
static size_t scalar_offset_near(const XrtStringBacking *text, size_t index, ScalarBoundary known) {
    if (text->length == text->runes) return index;
    uint64_t cached = atomic_load_explicit(&((XrtStringBacking *)text)->cached_boundary, memory_order_relaxed);
    ScalarBoundary choices[] = {{0, 0}, {text->runes, text->length}, {(size_t)(cached >> 32), (size_t)(uint32_t)cached}, known};
    ScalarBoundary from = choices[0];
    size_t distance = index;
    for (size_t i = 1; i < sizeof(choices) / sizeof(choices[0]); ++i) {
        size_t away = choices[i].scalar > index ? choices[i].scalar - index : index - choices[i].scalar;
        if (away < distance) { distance = away; from = choices[i]; }
    }
    const uint8_t *bytes = (const uint8_t *)text->bytes;
    size_t offset = from.scalar > index ? xr_text_scalar_backward(bytes, from.offset, distance) :
        xr_text_scalar_forward(bytes, text->length, from.offset, distance);
    if (distance >= SCALAR_BOUNDARY_STEP) scalar_boundary_record(text, (ScalarBoundary){index, offset});
    return offset;
}
static size_t scalar_offset(const XrtStringBacking *text, size_t index) {
    return scalar_offset_near(text, index, (ScalarBoundary){0, 0});
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_counts(const XrtStringBacking *text, size_t *bytes, size_t *runes) {
    XRT_PROVEN(text && bytes && runes, "String counts have a source and destinations");
    *bytes = text->length;
    *runes = text->runes;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_compare(const XrtStringBacking *left, const XrtStringBacking *right, int *order) {
    XRT_PROVEN(left && right && order, "String comparison has two sources and a destination");
    *order = xr_text_compare((const uint8_t *)left->bytes, left->length, (const uint8_t *)right->bytes, right->length);
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_test(const XrtStringBacking *text, const XrtStringBacking *pattern,
    XrtStringTest test, bool *output) {
    XRT_PROVEN(text && pattern && output && test <= XRT_STRING_ENDS_WITH, "compiled String tests name a known test");
    bool result;
    switch (test) {
        case XRT_STRING_CONTAINS:
            if (text->length > PTRDIFF_MAX || pattern->length > PTRDIFF_MAX) return XRT_MANAGED_OVERFLOW;
            result = xr_string_core_contains(text->bytes, text->length, pattern->bytes, pattern->length); break;
        case XRT_STRING_STARTS_WITH:
            result = xr_string_core_starts_with(text->bytes, text->length, pattern->bytes, pattern->length); break;
        default:
            result = xr_string_core_ends_with(text->bytes, text->length, pattern->bytes, pattern->length); break;
    }
    *output = result;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_index_of(const XrtStringBacking *text, const XrtStringBacking *search,
    int64_t start, int64_t *output) {
    XRT_PROVEN(output, "a search has a destination");
    XrtManagedStatus status = search_extent(text, search);
    if (status != XRT_MANAGED_OK) return status;
    if (start < 0 || (uint64_t)start > text->runes) return XRT_MANAGED_BOUNDS;
    if (!search->length) { *output = start; return XRT_MANAGED_OK; }
    size_t offset = scalar_offset(text, (size_t)start);
    ptrdiff_t found = xr_string_core_index_of(text->bytes + offset, text->length - offset, search->bytes, search->length);
    if (found < 0) { *output = -1; return XRT_MANAGED_OK; }
    size_t skipped = xr_text_scalar_count((const uint8_t *)text->bytes + offset, (size_t)found);
    if (text->length != text->runes && skipped >= SCALAR_BOUNDARY_STEP)
        scalar_boundary_record(text, (ScalarBoundary){(size_t)start + skipped, offset + (size_t)found});
    *output = start + (int64_t)skipped;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_last_index_of(const XrtStringBacking *text,
    const XrtStringBacking *search, int64_t *output) {
    XRT_PROVEN(output, "a search has a destination");
    XrtManagedStatus status = search_extent(text, search);
    if (status != XRT_MANAGED_OK) return status;
    ptrdiff_t found = xr_string_core_last_index_of(text->bytes, text->length, search->bytes, search->length);
    *output = found < 0 ? -1 : (int64_t)xr_text_scalar_count((const uint8_t *)text->bytes, (size_t)found);
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_rune_at(const XrtStringBacking *text, int64_t index, uint32_t *output) {
    XRT_PROVEN(text && output, "a rune read has a source and destination");
    if (index < 0 || (uint64_t)index >= text->runes) return XRT_MANAGED_BOUNDS;
    uint32_t rune = 0;
    size_t offset = scalar_offset(text, (size_t)index);
    XR_CHECK(offset < text->length, "an admitted scalar index has a byte boundary");
    (void)xr_string_core_utf8_decode(text->bytes + offset, text->length - offset, &rune);
    *output = rune;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_rune_next(const XrtStringBacking *text, size_t *cursor,
    uint32_t *rune, bool *has) {
    XRT_PROVEN(text && cursor && rune && has, "rune iteration has a source, cursor and destinations");
    if (*cursor > text->length) return XRT_MANAGED_BOUNDS;
    if (*cursor == text->length) { *has = false; return XRT_MANAGED_OK; }
    if (((uint8_t)text->bytes[*cursor] & UINT8_C(0xc0)) == UINT8_C(0x80)) return XRT_MANAGED_BOUNDS;
    uint32_t value = 0;
    size_t width = (size_t)xr_string_core_utf8_decode(text->bytes + *cursor, text->length - *cursor, &value);
    XR_CHECK(width && width <= text->length - *cursor, "an admitted cursor advances by one complete scalar");
    *cursor += width;
    *rune = value;
    *has = true;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_copy_into(const XrtStringBacking *source, XrtManagedHeader **empty) {
    XRT_PROVEN(source && empty && !*empty, "a String copy has a source and an empty destination");
    XrtManagedHeader *owned = (XrtManagedHeader *)&source->managed;
    if (!xrt_managed_retain(owned)) return XRT_MANAGED_REFCOUNT;
    *empty = owned;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_slice_create(
    const XrtBackingTypes *types, const XrtStringBacking *text, int64_t start, int64_t end, XrtManagedHeader **empty) {
    XRT_PROVEN(text && types && types->string, "a String slice has bound types and a source");
    if (start < 0 || end < start || (uint64_t)end > text->runes) return XRT_MANAGED_BOUNDS;
    size_t first = scalar_offset(text, (size_t)start);
    size_t last = scalar_offset_near(text, (size_t)end, (ScalarBoundary){(size_t)start, first});
    return string_bytes_create(types, text->bytes + first, last - first, (size_t)(end - start), empty);
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_repeat_create(
    const XrtBackingTypes *types, const XrtStringBacking *text, int64_t count, XrtManagedHeader **empty) {
    XRT_PROVEN(text && types && types->string, "String repetition has bound types and a source");
    XrStringCoreRepeatPlan plan = xr_string_core_repeat_plan(text->bytes, text->length, count);
    if (plan.kind == XR_STRING_CORE_REPEAT_INVALID) return XRT_MANAGED_OVERFLOW;
    if (plan.kind == XR_STRING_CORE_REPEAT_ORIGINAL) return xrt_string_backing_copy_into(text, empty);
    size_t runes = 0;
    if (count > 0 && text->runes) {
        if ((uint64_t)count > SIZE_MAX / text->runes) return XRT_MANAGED_OVERFLOW;
        runes = text->runes * (size_t)count;
    }
    XrtStringBacking *string = NULL;
    XrtManagedPending pending = {0};
    XrtManagedStatus status = string_prepare(types, plan.len, runes, &pending, &string);
    if (status != XRT_MANAGED_OK) return status;
    XR_CHECK(xr_string_core_repeat_write(string->bytes, text->bytes, text->length, count) == plan.len,
        "the shared repetition plan and writer agree");
    return xrt_string_backing_publish(&pending, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_replace_create(
    const XrtBackingTypes *types, const XrtStringBacking *text, XrtStringReplacement request, XrtManagedHeader **empty) {
    XRT_PROVEN(types && types->string && request.replacement, "String replacement has bound types and a replacement");
    XrtManagedStatus status = search_extent(text, request.search);
    if (status != XRT_MANAGED_OK) return status;
    const XrtStringBacking *search = request.search, *replacement = request.replacement;
    XrStringCoreReplacePlan plan = xr_string_core_replace_plan(text->bytes, text->length,
        search->bytes, search->length, replacement->bytes, replacement->length, request.all);
    if (plan.kind == XR_STRING_CORE_REPLACE_INVALID) return XRT_MANAGED_OVERFLOW;
    if (plan.kind == XR_STRING_CORE_REPLACE_ORIGINAL) return xrt_string_backing_copy_into(text, empty);
    XR_CHECK(search->runes && plan.count <= text->runes / search->runes, "nonoverlapping matches consume admitted scalars");
    size_t runes = text->runes - plan.count * search->runes;
    if (replacement->runes && plan.count > (SIZE_MAX - runes) / replacement->runes) return XRT_MANAGED_OVERFLOW;
    runes += plan.count * replacement->runes;
    XrtStringBacking *string = NULL;
    XrtManagedPending pending = {0};
    status = string_prepare(types, plan.len, runes, &pending, &string);
    if (status != XRT_MANAGED_OK) return status;
    XR_CHECK(xr_string_core_replace_write(string->bytes, text->bytes, text->length, search->bytes,
        search->length, replacement->bytes, replacement->length, plan, request.all) == plan.len,
        "the shared replacement plan and writer agree");
    return xrt_string_backing_publish(&pending, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_copy_bytes_create(
    const XrtBackingTypes *types, const XrtStringBacking *text, XrtManagedHeader **empty) {
    XRT_PROVEN(text, "a byte copy has a source String");
    return xrt_array_backing_u8_create(types, (const uint8_t *)text->bytes, text->length, text->length, empty);
}
XR_FUNCDEF XrtStringSplitResult xrt_string_backing_split_create(const XrtBackingTypes *types,
    const XrtStringBacking *text, const XrtStringBacking *separator, XrtManagedHeader **empty) {
    XrtStringSplitResult result = {XRT_MANAGED_OK, false};
    XRT_PROVEN(types && types->string && types->arrays[XRT_BACKING_ARRAY_STRING] && text && separator &&
        empty && !*empty, "String split has bound types, two sources and an empty destination");
    XrtManagedHeader *borrowed = NULL;
    if (!separator->length) return (XrtStringSplitResult){XRT_MANAGED_OK, true};
    result.status = search_extent(text, separator);
    if (result.status != XRT_MANAGED_OK) return result;
    XrStringCoreSplitPlan plan = xr_string_core_split_plan(text->bytes, text->length, separator->bytes, separator->length);
    if (plan.kind == XR_STRING_CORE_SPLIT_INVALID || plan.count > (SIZE_MAX - sizeof(XrtArrayBacking)) / sizeof(borrowed))
        return (XrtStringSplitResult){XRT_MANAGED_OVERFLOW, false};
    XrtManagedPending pending = {0};
    result.status = xrt_managed_prepare(types->arrays[XRT_BACKING_ARRAY_STRING],
        sizeof(XrtArrayBacking) + plan.count * sizeof(borrowed), &pending);
    if (result.status != XRT_MANAGED_OK) return result;
    XrtArrayBacking *array = (XrtArrayBacking *)pending.value;
    size_t position = 0;
    for (size_t i = 0; i < plan.count; ++i) {
        ptrdiff_t found = xr_string_core_index_of(text->bytes + position, text->length - position,
            separator->bytes, separator->length);
        size_t length = found < 0 ? text->length - position : (size_t)found;
        size_t runes = xr_text_scalar_count((const uint8_t *)text->bytes + position, length);
        XrtManagedHeader *owned = NULL;
        result.status = string_bytes_create(types, text->bytes + position, length, runes, &owned);
        if (result.status != XRT_MANAGED_OK) {
            xrt_managed_abort(&pending);
            return result;
        }
        memcpy(array->elements + i * sizeof(owned), &owned, sizeof(owned));
        array->length = i + 1;
        if (found >= 0) position += length + separator->length;
    }
    result.status = xrt_string_backing_publish(&pending, empty);
    return result;
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_try_append_exclusive(XrtStringBacking *text,
    const XrtStringBacking *suffix, bool *appended) {
    XRT_PROVEN(text && suffix && appended, "an exclusive append has a target, suffix and destination");
    if (suffix->length > SIZE_MAX - text->length || suffix->runes > SIZE_MAX - text->runes)
        return XRT_MANAGED_OVERFLOW;
    size_t length = text->length + suffix->length, runes = text->runes + suffix->runes;
    if (length == SIZE_MAX) return XRT_MANAGED_OVERFLOW;
    if (length >= text->capacity || !xr_signed_rc_unique(&text->managed.references)) {
        *appended = false;
        return XRT_MANAGED_OK;
    }
    if (suffix->length) {
        memmove(text->bytes + text->length, suffix->bytes, suffix->length);
        atomic_store_explicit(&text->cached_hash, 0, memory_order_relaxed);
    }
    text->bytes[length] = 0;
    text->length = length;
    text->runes = runes;
    *appended = true;
    return XRT_MANAGED_OK;
}
typedef struct StringAppend {
    const XrtStringBacking *suffix;
    XrtStringBacking *source;
    bool appended;
} StringAppend;
static XrtManagedStatus string_append_apply(XrtManagedHeader *source, StringAppend *append) {
    append->source = (XrtStringBacking *)source;
    XRT_PROVEN(append->source->length < append->source->capacity &&
        append->source->runes <= append->source->length &&
        append->suffix->length < append->suffix->capacity &&
        append->suffix->runes <= append->suffix->length, "published Strings keep their terminator and counts");
    return xrt_string_backing_try_append_exclusive(append->source, append->suffix, &append->appended);
}
/* A unique source with a distinct suffix of a local binding grows in place;
 * resized says the binding already holds the grown String, which then needs
 * no publication. Otherwise made receives the committed replacement. */
static XrtManagedStatus string_append_grow(XrtManagedHeader **growable, const XrtBackingTypes *types,
    const StringAppend *append, bool *resized_out, XrtManagedHeader **made) {
    const XrtStringBacking *left = append->source, *right = append->suffix;
    if (right->length > SIZE_MAX - left->length || right->runes > SIZE_MAX - left->runes)
        return XRT_MANAGED_OVERFLOW;
    size_t prefix = left->length, length = prefix + right->length, runes = left->runes + right->runes;
    size_t maximum = SIZE_MAX - sizeof(XrtStringBacking);
    if (length >= maximum) return XRT_MANAGED_OVERFLOW;
    size_t required = length + 1, capacity = left->capacity;
    if (capacity < 64) capacity = 64;
    if (capacity > maximum) return XRT_MANAGED_OVERFLOW;
    while (capacity < required) {
        if (capacity > maximum / 2) { capacity = required; break; }
        capacity *= 2;
    }
    XrtManagedHeader *storage = NULL;
    size_t bytes = sizeof(XrtStringBacking) + capacity;
    XrtManagedStatus status = XRT_MANAGED_OK;
    /* A self suffix still borrows the old address. Only a distinct suffix
     * survives a successful resize of the source. */
    if (growable && left != right && required > left->capacity)
        status = xrt_managed_grow_unique_scalar_tail(growable, types->string, bytes, &storage);
    if (status != XRT_MANAGED_OK) return status;
    bool resized = storage != NULL;
    *resized_out = resized;
    /* The initialized byte span ends at the terminator. Future appends
     * write their own suffix before making that part of the tail readable. */
    XrtManagedPending pending = {0};
    if (!resized) {
        status = xrt_managed_prepare_scalar_tail(types->string, bytes, &pending);
        if (status != XRT_MANAGED_OK) return status;
        storage = pending.value;
    }
    XrtStringBacking *value = (XrtStringBacking *)storage;
    /* A newly allocated or resized object has no readers until publication. */
    atomic_init(&value->cached_hash, 0);
    if (!resized) atomic_init(&value->cached_boundary, 0);
    XR_CHECK(value->capacity == capacity, "String growth charges its actual complete capacity");
    if (!resized && prefix) memcpy(value->bytes, left->bytes, prefix);
    if (right->length) memcpy(value->bytes + prefix, right->bytes, right->length);
    value->bytes[length] = 0;
    value->length = length;
    value->runes = runes;
    if (resized) return XRT_MANAGED_OK;
    status = xrt_managed_commit(&pending, made);
    if (status != XRT_MANAGED_OK) xrt_managed_abort(&pending);
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_append_owned(const XrtBackingTypes *types,
    XrtManagedHeader **source, const XrtStringBacking *suffix, XrtManagedHeader **empty) {
    XRT_PROVEN(types && types->string && source && *source && suffix && empty && !*empty,
        "an owned append has one source owner, a live suffix and an empty result");
    StringAppend append = {.suffix=suffix};
    XrtManagedStatus status = string_append_apply(*source, &append);
    if (status != XRT_MANAGED_OK) return status;
    if (!append.appended) {
        bool resized = false;
        status = string_append_grow(source, types, &append, &resized, empty);
        if (status != XRT_MANAGED_OK || !resized) return status;
    }
    *empty = xrt_managed_home_take(source);
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_append_place(XrtPlace binding,
    const XrtBackingTypes *types, const XrtStringBacking *suffix) {
    XRT_PROVEN(types && types->string && suffix, "a place append has bound types and a suffix");
    XrtPlaceUpdate place = {0};
    XrtManagedStatus status = xrt_place_update_begin(binding, &place);
    if (status != XRT_MANAGED_OK) return status;
    StringAppend append = {.suffix=suffix};
    status = string_append_apply(xrt_place_update_owner(&place), &append);
    XrtManagedHeader *suffix_pin = NULL;
    if (status == XRT_MANAGED_OK && !append.appended) {
        /* The allocation-free attempt made no change on a miss. Only growth
         * can invoke a provider; keep its distinct suffix alive first without
         * making the actual left binding look shared. Self borrows use the
         * source reference already held by this guarded binding. */
        if (suffix != append.source) {
            suffix_pin = (XrtManagedHeader *)&suffix->managed;
            if (!xrt_managed_retain(suffix_pin)) { suffix_pin = NULL; status = XRT_MANAGED_REFCOUNT; }
        }
        bool resized = false;
        XrtManagedHeader *made = NULL;
        if (status == XRT_MANAGED_OK)
            status = string_append_grow(place.local ? place.domain.owner : NULL, types, &append, &resized, &made);
        if (status == XRT_MANAGED_OK && !resized) xrt_place_update_publish(&place, made);
    }
    xrt_managed_drop(suffix_pin);
    xrt_place_update_end(&place);
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_i64_create(
    const XrtBackingTypes *types, int64_t value, XrtManagedHeader **empty) {
    uint8_t bytes[XR_TEXT_I64_DISPLAY_MAX];
    size_t length = xr_text_display_i64(value, bytes);
    return string_bytes_create(types, (const char *)bytes, length, length, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_u64_create(
    const XrtBackingTypes *types, uint64_t value, XrtManagedHeader **empty) {
    uint8_t bytes[XR_TEXT_U64_DISPLAY_MAX];
    size_t length = xr_text_display_u64(value, bytes);
    return string_bytes_create(types, (const char *)bytes, length, length, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_f64_create(
    const XrtBackingTypes *types, uint64_t bits, XrtManagedHeader **empty) {
    char bytes[32]; size_t length = 0;
    XR_CHECK(xr_float_to_decimal(64, bits, bytes, sizeof(bytes), &length), "every binary64 pattern has canonical text");
    return string_bytes_create(types, bytes, length, length, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_bool_create(
    const XrtBackingTypes *types, bool value, XrtManagedHeader **empty) {
    return string_bytes_create(types, value ? "true" : "false", value ? 4 : 5, value ? 4 : 5, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_rune_create(
    const XrtBackingTypes *types, uint32_t value, XrtManagedHeader **empty) {
    uint8_t bytes[XR_TEXT_RUNE_UTF8_MAX];
    size_t length = xr_text_encode_rune(value, bytes);
    XRT_PROVEN(length, "a Rune holds a Unicode scalar value");
    return string_bytes_create(types, (const char *)bytes, length, 1, empty);
}
static XrtManagedStatus pod_scalar_display(
    const XrtBackingTypes *types, XrPodScalar scalar, const void *value, XrtManagedHeader **empty) {
    int64_t signed_value = 0;
    uint64_t unsigned_value = 0;
    uint32_t float_width = 0;
    switch (scalar) {
    case XR_POD_UNIT: return string_bytes_create(types, "()", 2, 2, empty);
    case XR_POD_BOOL: {
        uint8_t byte = 0; memcpy(&byte, value, sizeof(byte));
        XRT_PROVEN(byte <= 1, "an admitted Bool is zero or one");
        return xrt_string_backing_bool_create(types, byte != 0, empty);
    }
    case XR_POD_RUNE: {
        uint64_t rune;
        memcpy(&rune, value, sizeof(rune));
        XRT_PROVEN(xr_text_rune_is_scalar(rune), "an admitted Rune is a Unicode scalar value");
        return xrt_string_backing_rune_create(types, (uint32_t)rune, empty);
    }
#define POD_SIGNED(kind, type) case kind: { type bits; memcpy(&bits, value, sizeof(bits)); signed_value = bits; break; }
    POD_SIGNED(XR_POD_I8, int8_t)
    POD_SIGNED(XR_POD_I16, int16_t)
    POD_SIGNED(XR_POD_I32, int32_t)
    POD_SIGNED(XR_POD_I64, int64_t)
#undef POD_SIGNED
#define POD_UNSIGNED(kind, type) case kind: { type bits; memcpy(&bits, value, sizeof(bits)); unsigned_value = bits; break; }
    POD_UNSIGNED(XR_POD_U8, uint8_t)
    POD_UNSIGNED(XR_POD_U16, uint16_t)
    POD_UNSIGNED(XR_POD_U32, uint32_t)
    POD_UNSIGNED(XR_POD_U64, uint64_t)
#undef POD_UNSIGNED
    case XR_POD_F32: { uint32_t bits; memcpy(&bits, value, sizeof(bits)); unsigned_value = bits; float_width = 32; break; }
    default:
        XRT_PROVEN(scalar == XR_POD_F64, "display descriptions name an admitted POD scalar");
        memcpy(&unsigned_value, value, sizeof(unsigned_value)); float_width = 64; break;
    }
    if (float_width) {
        char bytes[32]; size_t length = 0;
        XR_CHECK(xr_float_to_decimal(float_width, unsigned_value, bytes, sizeof(bytes), &length),
            "every admitted POD float bit pattern has canonical text");
        return string_bytes_create(types, bytes, length, length, empty);
    }
    if (scalar >= XR_POD_I8 && scalar <= XR_POD_I64)
        return xrt_string_backing_i64_create(types, signed_value, empty);
    return xrt_string_backing_u64_create(types, unsigned_value, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_string_backing_pod_display_create(
    const XrtBackingTypes *types, const XrtPodDisplay *description, const void *value, XrtManagedHeader **empty) {
    XRT_PROVEN(description, "POD display has a compiled description");
    XrPodLayout scalar = {0};
    bool known = xr_pod_scalar_layout(description->scalar, &scalar);
    XRT_PROVEN(known, "display descriptions name an admitted POD scalar");
    (void)known;
    XRT_PROVEN(scalar.size + (uint64_t)description->nullable_depth * scalar.alignment == description->physical.size &&
        scalar.alignment == description->physical.alignment &&
        (uint64_t)scalar.scalar_count + description->nullable_depth == description->physical.scalar_count &&
        (!description->physical.size || value), "a compiled POD display matches its physical layout");
    const unsigned char *bytes = value;
    for (uint32_t depth = 0; depth < description->nullable_depth; ++depth) {
        XRT_PROVEN(*bytes <= 1, "an admitted Nullable tag is zero or one");
        if (!*bytes) return string_bytes_create(types, "null", 4, 4, empty);
        bytes += scalar.alignment;
    }
    return pod_scalar_display(types, description->scalar, bytes, empty);
}
