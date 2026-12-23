/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_class_hierarchy_internal.h - Complete owned class ancestry validation
 *
 * KEY CONCEPT:
 *   Parent coordinates belong to one verified pool and grant no call permission.
 */
#ifndef XTY_CLASS_HIERARCHY_INTERNAL_H
#define XTY_CLASS_HIERARCHY_INTERNAL_H
#include "xty_pool.h"
XR_FUNC XrXirStatus xir_compile_class_hierarchy_verify(const XrXirCompileContext *context,
    const XrXirTypes *types,XrCompileRequestControl *control);
/* The same admission rules apply to real and prospective subclass edges. */
XR_FUNC XrXirStatus xir_compile_class_declaration_extensible(const XrXirNominalTable *table,
    uint32_t declaration, bool *output, XrCompileRequestControl *control);
/* Both descriptors must belong to the same completely verified owning pool. */
XR_FUNC bool xr_xir_class_is_subtype(const XrXirTypes *types,XrXirType actual,XrXirType expected);
XR_FUNC XrXirStatus xir_compile_class_common_base(const XrXirTypes *types,XrXirType left,
    XrXirType right,XrXirType *output,XrCompileRequestControl *control);
#endif // XTY_CLASS_HIERARCHY_INTERNAL_H
