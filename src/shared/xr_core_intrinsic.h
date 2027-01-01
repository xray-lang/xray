/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_core_intrinsic.h - Stable source identities for core intrinsics
 *
 * KEY CONCEPT:
 *   A core builtin ID is resolved once during source binding. Display names
 *   and diagnostics never participate in semantic identity.
 */

#ifndef XR_CORE_INTRINSIC_H
#define XR_CORE_INTRINSIC_H

#include "../base/xdefs.h"

#include <stddef.h>
#include <stdint.h>

typedef enum XrCoreBuiltinId {
    XR_CORE_BUILTIN_NONE = 0,
#define XR_CORE_INTRINSIC(id, stable_id, source_name, category, max_arity) XR_CORE_BUILTIN_##id = stable_id,
#include "xr_core_intrinsic.def"
#undef XR_CORE_INTRINSIC
    XR_CORE_BUILTIN_ID_LIMIT = 7,
    XR_CORE_BUILTIN_COUNT = 6,
} XrCoreBuiltinId;

typedef enum XrCoreIntrinsicCategory {
    XR_CORE_INTRINSIC_CATEGORY_ASSERTION,
    XR_CORE_INTRINSIC_CATEGORY_OUTPUT,
    XR_CORE_INTRINSIC_CATEGORY_LENGTH,
} XrCoreIntrinsicCategory;

typedef struct XrCoreIntrinsicDesc {
    XrCoreBuiltinId id;
    const char *source_name;
    XrCoreIntrinsicCategory category;
    uint16_t max_arity;
} XrCoreIntrinsicDesc;

/* Borrowed lookup reads at most length input bytes and stops at the static
 * candidate's terminator. Input need not be NUL-terminated. No owner or mutable
 * accounting state is created. Invalid or unmatched input returns NULL. */
XR_FUNC const XrCoreIntrinsicDesc *xr_core_intrinsic_by_id(XrCoreBuiltinId id);
XR_FUNC const XrCoreIntrinsicDesc *xr_core_intrinsic_by_source_name(const char *name,
                                                                    size_t length);
/* The names of the parameters, which a call may write in front of its
 * arguments: COUNT of them, or NULL and zero when they have none. */
XR_FUNC const char *const *xr_core_intrinsic_parameter_names(XrCoreBuiltinId id, uint32_t *count);
XR_FUNC size_t xr_core_intrinsic_count(void);
XR_FUNC const XrCoreIntrinsicDesc *xr_core_intrinsic_at(size_t index);

#endif  // XR_CORE_INTRINSIC_H
