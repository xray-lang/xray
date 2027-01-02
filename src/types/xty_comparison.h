/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_comparison.h - Comparison declarations and their operand types
 *
 * KEY CONCEPT:
 *   A library can request a comparison without using it. These bits
 *   preserve that choice. They prove no constraint on a concrete type.
 */
#ifndef XTY_COMPARISON_H
#define XTY_COMPARISON_H
#include "xty_nominal.h"
#include "xty_pool.h"

/* Arrays and optionals compare their elements. Every constructed element
 * is an earlier row in the verified type pool. */
static inline XrXirType xr_xir_comparison_element(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *row;
    while ((row = xr_xir_type_node(types, type)) != NULL &&
           (row->kind == XR_XIR_TYPE_ARRAY || row->kind == XR_XIR_TYPE_NULLABLE))
        type = row->element;
    return type;
}

/* Whether an array has optional elements that hold arrays. The operation
 * that compares whole arrays reads rows of scalars, strings, optionals of
 * those and further arrays, so the library visits these elements. */
static inline bool xr_xir_comparison_optional_arrays(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *row;
    bool inside = false, optional = false;
    for (; (row = xr_xir_type_node(types, type)) != NULL; type = row->element) {
        if (row->kind == XR_XIR_TYPE_NULLABLE) optional = inside;
        else if (row->kind != XR_XIR_TYPE_ARRAY) return false;
        else if (optional) return true;
        else inside = true;
    }
    return false;
}

#define XR_XIR_NOMINAL_DERIVE_EQUAL (1u << 11)
#define XR_XIR_NOMINAL_DERIVE_LESS (1u << 12)
#define XR_XIR_NOMINAL_DERIVE_HASH (1u << 13)
#define XR_XIR_NOMINAL_COMPARISONS (XR_XIR_NOMINAL_DERIVE_EQUAL | XR_XIR_NOMINAL_DERIVE_LESS | XR_XIR_NOMINAL_DERIVE_HASH)

static inline bool xr_xir_nominal_comparisons_valid(uint32_t kind, uint32_t flags, uint32_t parent, uint32_t native) {
    if (!(flags & XR_XIR_NOMINAL_COMPARISONS)) return true;
    return (flags & XR_XIR_NOMINAL_DERIVE_EQUAL) && !native && !parent &&
        !(kind == XR_XIR_NOMINAL_CLASS && (flags & XR_XIR_NOMINAL_OPEN));
}
#endif
