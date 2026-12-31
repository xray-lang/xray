/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_exact_scalar_registry.h - Exact public scalar semantic identities.
 */

#ifndef XR_EXACT_SCALAR_REGISTRY_H
#define XR_EXACT_SCALAR_REGISTRY_H

#include "../base/xdefs.h"
#include "xr_native_type_core.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef enum XrExactScalarId {
    XR_EXACT_SCALAR_NONE = 0,
#define XR_EXACT_SCALAR(id, stable_id, source_name, native_type, family, range_class, flags)      \
    XR_EXACT_SCALAR_##id = stable_id,
#include "xr_exact_scalar_registry.def"
#undef XR_EXACT_SCALAR
} XrExactScalarId;

typedef enum XrExactScalarFamily {
    XR_EXACT_SCALAR_FAMILY_INTEGER = 1,
    XR_EXACT_SCALAR_FAMILY_FLOAT = 2
} XrExactScalarFamily;

typedef enum XrExactScalarRangeClass {
    XR_EXACT_SCALAR_RANGE_SIGNED = 1,
    XR_EXACT_SCALAR_RANGE_UNSIGNED = 2,
    XR_EXACT_SCALAR_RANGE_FLOATING = 3
} XrExactScalarRangeClass;

enum {
    XR_EXACT_SCALAR_FLAG_NONE = 0,
    XR_EXACT_SCALAR_FLAG_DEFAULT_INTEGER = 1u << 0,
    XR_EXACT_SCALAR_FLAG_DEFAULT_DECIMAL = 1u << 1,
    XR_EXACT_SCALAR_FLAG_BYTE_ELEMENT = 1u << 2,
    XR_EXACT_SCALAR_FLAG_TARGET_WIDTH = 1u << 3
};

typedef struct XrExactScalarDesc {
    XrExactScalarId id;
    const char *source_name;
    uint8_t source_length;
    uint8_t native_type;
    XrExactScalarFamily family;
    XrExactScalarRangeClass range_class;
    uint8_t flags;
} XrExactScalarDesc;

static inline const XrExactScalarDesc *xr_exact_scalar_rows(size_t *count) {
    static const XrExactScalarDesc rows[] = {
#define XR_EXACT_SCALAR(id, stable_id, source_name, native_type, family, range_class, flags)      \
    {XR_EXACT_SCALAR_##id, source_name, (uint8_t) (sizeof(source_name) - 1), native_type,          \
     XR_EXACT_SCALAR_FAMILY_##family, XR_EXACT_SCALAR_RANGE_##range_class,                        \
     XR_EXACT_SCALAR_FLAG_##flags},
#include "xr_exact_scalar_registry.def"
#undef XR_EXACT_SCALAR
    };
    if (count)
        *count = sizeof(rows) / sizeof(rows[0]);
    return rows;
}

static inline const XrExactScalarDesc *xr_exact_scalar_by_native_type(uint8_t native_type) {
    size_t count = 0;
    const XrExactScalarDesc *rows = xr_exact_scalar_rows(&count);
    for (size_t i = 0; i < count; i++) {
        if (rows[i].native_type == native_type)
            return &rows[i];
    }
    return NULL;
}

static inline const char *xr_scalar_rep_name(uint8_t scalar_rep) {
    const XrExactScalarDesc *row = xr_exact_scalar_by_native_type(scalar_rep);
    return row ? row->source_name : NULL;
}

#endif /* XR_EXACT_SCALAR_REGISTRY_H */
