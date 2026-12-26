/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_stored_types.h - What the type of a stored value says about borrows
 *
 * KEY CONCEPT:
 *   The type rules keep views out of collections, declared types and channels,
 *   and every function that a collection, a channel, a field, a nullable value
 *   or a tuple holds met the contract of a stored value when it was put there.
 */
#ifndef XXIR_STORED_TYPES_H
#define XXIR_STORED_TYPES_H
#include "../types/xty_pool.h"

/* Values of these types hold neither a callable nor a borrow. */
static inline bool xir_type_plain(XrXirType type) {
    return type == XR_XIR_UNIT || type == XR_XIR_BOOL || type == XR_XIR_RUNE || type == XR_XIR_STRING ||
        xr_xir_type_is_number(type);
}

/* Whether a value of TYPE lends nothing. */
static inline bool xir_type_lends_nothing(const XrXirTypes *types, XrXirType type) {
    if (xir_type_plain(type) || type == XR_XIR_JSON_VALUE) return true;
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    if (!node || node->parameter_span) return false;
    switch (node->kind) {
    case XR_XIR_TYPE_ARRAY: case XR_XIR_TYPE_FIXED_ARRAY: case XR_XIR_TYPE_MAP: case XR_XIR_TYPE_SET:
    case XR_XIR_TYPE_NOMINAL: case XR_XIR_TYPE_DATA_UNION: case XR_XIR_TYPE_ATOMIC:
    case XR_XIR_TYPE_SENDER: case XR_XIR_TYPE_RECEIVER: return true;
    case XR_XIR_TYPE_NULLABLE: return xir_type_lends_nothing(types, node->element);
    case XR_XIR_TYPE_TUPLE:
        for (uint32_t p = 0; p < node->parameter_count; ++p)
            if (!xir_type_lends_nothing(types, node->parameters[p].type)) return false;
        return true;
    default: return false;
    }
}

/* Whether every write of a value of TYPE to a variable checks that what the
 * value holds may be stored. A type parameter stands for a stored value. A
 * function is only checked as a part of another value, because a variable may
 * also hold a borrowed function. */
static inline bool xir_type_written_storable(const XrXirTypes *types, XrXirType type) {
    if (xir_type_lends_nothing(types, type) || xr_xir_type_is_parameter(type)) return true;
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    if (!node) return false;
    switch (node->kind) {
    case XR_XIR_TYPE_ARRAY: case XR_XIR_TYPE_FIXED_ARRAY: case XR_XIR_TYPE_MAP: case XR_XIR_TYPE_SET:
    case XR_XIR_TYPE_NOMINAL: case XR_XIR_TYPE_DATA_UNION: return true;
    case XR_XIR_TYPE_NULLABLE:
        return xr_xir_callable_signature(types, node->element) || xir_type_written_storable(types, node->element);
    case XR_XIR_TYPE_TUPLE:
        for (uint32_t p = 0; p < node->parameter_count; ++p)
            if (!xr_xir_callable_signature(types, node->parameters[p].type) &&
                !xir_type_written_storable(types, node->parameters[p].type)) return false;
        return true;
    default: return false;
    }
}
#endif // XXIR_STORED_TYPES_H
