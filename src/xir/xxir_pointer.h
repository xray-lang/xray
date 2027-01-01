/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_pointer.h - Typed raw byte pointers with independent origin lifetime
 *
 * KEY CONCEPT:
 *   A pointer retains its origin record, never the origin's payload. Readonly
 *   conversion preserves the actual origin and cannot grant write permission.
 */
#ifndef XXIR_POINTER_H
#define XXIR_POINTER_H
#include "xxir_type_arena.h"
#include "../types/xty_pool.h"
static inline bool xr_xir_type_is_pointer(const XrXirTypes *types,XrXirType type) {
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    return node && (node->kind==XR_XIR_TYPE_PTR || node->kind==XR_XIR_TYPE_MUT_PTR) &&
        node->element==XR_XIR_U8 && !node->parameter_span;
}
static inline bool xr_xir_pointer_writable(const XrXirTypes *types,XrXirType type) {
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    return xr_xir_type_is_pointer(types,type) && node->kind==XR_XIR_TYPE_MUT_PTR;
}
#endif // XXIR_POINTER_H
