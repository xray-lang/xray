/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_panic_value.inc.c - Format allocation-free intrinsic fault facts
 */
XR_FUNCDEF size_t xr_xir_panic_message_format(XrXirFaultDetail detail, char *buffer, size_t capacity) {
    if (!buffer || !capacity || !xr_xir_fault_panic_valid(detail) ||
        detail.code == XR_XIR_PANIC_ASSERTION) return 0;
    int written;
    switch (detail.code) {
    case XR_XIR_PANIC_DIVIDE: written = snprintf(buffer, capacity, "division by zero"); break;
    case XR_XIR_PANIC_REMAINDER: written = snprintf(buffer, capacity, "modulo by zero"); break;
    case XR_XIR_PANIC_RANGE: written = snprintf(buffer, capacity, "numeric conversion is out of range"); break;
    case XR_XIR_PANIC_STRING_SLICE_RANGE: written = snprintf(buffer, capacity, XR_ERROR_CORE_STRING_SLICE_RANGE_MSG); break;
    case XR_XIR_PANIC_DEFER_ASYNC: written = snprintf(buffer, capacity, "defer cleanup cannot suspend or create tasks"); break;
    case XR_XIR_PANIC_BOUNDS:
        written = snprintf(buffer, capacity, "array index out of range: %" PRId64 " (length %" PRId64 ")",
            detail.index, detail.length);
        break;
    case XR_XIR_PANIC_MATCH: written = snprintf(buffer, capacity, "non-exhaustive match"); break;
    case XR_XIR_PANIC_ITERATOR_EXHAUSTED: written = snprintf(buffer, capacity, "iterator is exhausted"); break;
    case XR_XIR_PANIC_NULL_UNWRAP: written = snprintf(buffer, capacity, "cannot unwrap a null value"); break;
    case XR_XIR_PANIC_KEY_NOT_FOUND: written = snprintf(buffer, capacity, "map key not found"); break;
    case XR_XIR_PANIC_CHANNEL_CLOSED: written = snprintf(buffer, capacity, "cannot send on a closed channel"); break;
    default: return 0;
    }
    return written > 0 && (size_t) written < capacity ? (size_t) written : 0;
}
