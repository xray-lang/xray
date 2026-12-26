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
#include "xty_declarations.h"
/* Whether code of the class CALLER may use a member that OWNER declares. Both
 * are one-based, as in a function identity; zero is code outside every type. A
 * protected member is open to each class below its owner, whatever the static
 * type of the object is. */
XR_FUNC bool xr_xir_member_visible(const XrXirNominalTable *table, uint32_t owner,
    XrXirMemberAccess access, uint32_t caller);
/* The type that declares a field of DECLARATION, which may have inherited it. */
XR_FUNC uint32_t xr_xir_field_declarer(const XrXirNominalTable *table, uint32_t declaration, uint32_t field);
/* The same question as for a member, about a field of DECLARATION. */
XR_FUNC bool xr_xir_field_visible(const XrXirNominalTable *table, uint32_t declaration,
    uint32_t field, uint32_t caller);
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
