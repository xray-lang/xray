/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_exact_scalar_registry.h - Names of the exact public scalar types.
 */

#ifndef XR_EXACT_SCALAR_REGISTRY_H
#define XR_EXACT_SCALAR_REGISTRY_H

#include "xr_native_type_core.h"
#include <stddef.h>
#include <stdint.h>

/* The public spelling of a scalar representation, or NULL. */
static inline const char *xr_scalar_rep_name(uint8_t scalar_rep) {
    switch (scalar_rep) {
#define XR_EXACT_SCALAR(id, source_name, native_type)                                              \
    case native_type:                                                                              \
        return source_name;
#include "xr_exact_scalar_registry.def"
#undef XR_EXACT_SCALAR
        default:
            return NULL;
    }
}

#endif /* XR_EXACT_SCALAR_REGISTRY_H */
