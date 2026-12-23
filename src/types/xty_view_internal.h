/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_view_internal.h - Reading the table of borrowed shapes
 *
 * KEY CONCEPT:
 *   One packed byte per descriptor: two permission bits, then the leaf count.
 */
#ifndef XTY_VIEW_INTERNAL_H
#define XTY_VIEW_INTERNAL_H
#include "xty_pool.h"
#include "xty_view.h"

static inline bool view_pointer(const XrXirTypes *types,XrXirType type) {
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    return node && (node->kind==XR_XIR_TYPE_PTR || node->kind==XR_XIR_TYPE_MUT_PTR);
}
static inline bool view_pointer_result(const XrXirTypes *types,XrXirType type) {
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    return view_pointer(types,type) || (node && node->kind==XR_XIR_TYPE_NULLABLE &&
        view_pointer(types,node->element));
}
static inline uint32_t view_flags_at(const XrXirTypes *types,const uint8_t *flags,XrXirType type) {
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    return node && flags ? flags[(uint32_t)type-XR_XIR_CONSTRUCTED_TYPE_BASE]&3u : 0;
}
static inline uint32_t view_leaves_at(const XrXirTypes *types,const uint8_t *flags,XrXirType type) {
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    return node && flags ? flags[(uint32_t)type-XR_XIR_CONSTRUCTED_TYPE_BASE]>>2 : 0;
}
/* The parameter whose view a signature returns. Requires a table of flags. */
XR_FUNC XrXirStatus xir_view_return_candidate(const XrXirTypes *types, const uint8_t *flags,
    const XrXirTypeNode *node, uint32_t *output);
/* No descriptor stores a view where only an owned value may live. */
XR_FUNC XrXirStatus xir_view_types_verify(const XrXirCompileContext *context, const XrXirTypes *types);
#endif // XTY_VIEW_INTERNAL_H
