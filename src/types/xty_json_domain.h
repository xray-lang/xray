/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * The folded JSON domain has seven exact arms, independently of any carrier.
 */
#ifndef XTY_JSON_DOMAIN_H
#define XTY_JSON_DOMAIN_H
#include "../shared/xr_json_arms.h"
#include "xty_data_union.h"
#include "xty_pool.h"
#include "xty_description.h"
/* The recursive edge is the unique builtin atom. Ordinary ARRAY/MAP nodes
 * point to it; no arbitrary cyclic descriptor graph is admitted. */
static inline bool xr_xir_json_string_map_type(const XrXirTypes *types,XrXirType type,XrXirType element) {
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    return node && node->kind==XR_XIR_TYPE_MAP && node->element==XR_XIR_STRING &&
        node->result==element && !node->parameters && !node->parameter_count &&
        !node->flags && !node->parameter_span && !node->nominal.declaration &&
        !node->nominal.arguments && !node->nominal.argument_count &&
        !node->nominal.fields && !node->nominal.field_count;
}
static inline bool xr_xir_json_object_type(const XrXirTypes *types,XrXirType type) {
    return xr_xir_json_string_map_type(types,type,XR_XIR_JSON_VALUE);
}
static inline XrXirType xr_xir_json_scalar_map_element(const XrXirTypes *types, XrXirType type) {
    if (xr_xir_json_string_map_type(types, type, XR_XIR_BOOL)) return XR_XIR_BOOL;
    if (xr_xir_json_string_map_type(types, type, XR_XIR_F64)) return XR_XIR_F64;
    if (xr_xir_json_string_map_type(types, type, XR_XIR_I64)) return XR_XIR_I64;
    if (xr_xir_json_string_map_type(types, type, XR_XIR_STRING)) return XR_XIR_STRING;
    return XR_XIR_UNIT;
}
static inline XrXirType xir_json_array_element(const XrXirTypes *types,XrXirType type) {
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    return node && node->kind==XR_XIR_TYPE_ARRAY &&
        !node->result && !node->parameters && !node->parameter_count &&
        !node->flags && !node->parameter_span && !node->nominal.declaration &&
        !node->nominal.arguments && !node->nominal.argument_count &&
        !node->nominal.fields && !node->nominal.field_count ? node->element : XR_XIR_UNIT;
}
static inline bool xr_xir_json_array_type(const XrXirTypes *types,XrXirType type) {
    return xir_json_array_element(types,type)==XR_XIR_JSON_VALUE;
}
/* Scalar widening is exact. Unit is never JSON null; JSON_NULL constructs that
 * arm directly. Typed composites require the explicit JSON.value API. */
static inline bool xr_xir_json_implicit_scalar(XrXirType type) {
    return type==XR_XIR_BOOL || type==XR_XIR_I64 || type==XR_XIR_F64 || type==XR_XIR_STRING;
}
static inline XrXirType xir_json_nullable_scalar_array_element(const XrXirTypes *types, XrXirType type) {
    XrXirType element = xir_json_array_element(types, type);
    return xr_xir_json_implicit_scalar(xr_xir_nullable_element(types, element)) ? element : XR_XIR_UNIT;
}
/* Nullable leaves and non-integer trees use the direct scalar reader. */
static inline XrXirType xir_json_direct_array_tree_leaf(const XrXirTypes *types, XrXirType type) {
    XrXirType row = xir_json_array_element(types, type);
    for (uint32_t depth = 0; depth < 128 && row != XR_XIR_UNIT; ++depth) {
        XrXirType leaf = xir_json_array_element(types, row);
        if (leaf == XR_XIR_BOOL || leaf == XR_XIR_F64 || leaf == XR_XIR_STRING ||
            xr_xir_json_implicit_scalar(xr_xir_nullable_element(types, leaf))) return leaf;
        row = leaf;
    }
    return XR_XIR_UNIT;
}
static inline XrXirType xir_json_scalar_tree_leaf(const XrXirTypes *types, XrXirType type) {
    XrXirType nullable = xir_json_nullable_scalar_array_element(types, type);
    if (nullable != XR_XIR_UNIT) return nullable;
    XrXirType leaf = xir_json_direct_array_tree_leaf(types, type);
    if (leaf != XR_XIR_UNIT) return leaf;
    return xr_xir_nested_i64_array_element(types, type) ? XR_XIR_I64 : XR_XIR_UNIT;
}
static inline XrXirType xir_json_nested_scalar_array_element(const XrXirTypes *types, XrXirType type) {
    XrXirType element = xir_json_array_element(types, type);
    return xr_xir_type_is_array(types, element) &&
        xir_json_scalar_tree_leaf(types, type) != XR_XIR_UNIT ? element : XR_XIR_UNIT;
}
static inline XrXirType xir_json_scalar_map_array_element(const XrXirTypes *types, XrXirType type) {
    XrXirType element = xir_json_array_element(types, type);
    return xr_xir_json_scalar_map_element(types, element) ? element : XR_XIR_UNIT;
}
/* Common injection authenticates an exact governed member. This relation does
 * not grant Source implicit conversion of composite values or codec authority. */
static inline XrXirJsonArm xr_xir_json_inject_arm(const XrXirTypes *types,XrXirType type) {
    if(type==XR_XIR_BOOL)return XR_XIR_JSON_BOOL_ARM;
    if(type==XR_XIR_I64)return XR_XIR_JSON_I64_ARM;
    if(type==XR_XIR_F64)return XR_XIR_JSON_F64_ARM;
    if(type==XR_XIR_STRING)return XR_XIR_JSON_STRING_ARM;
    if(xr_xir_json_array_type(types,type))return XR_XIR_JSON_ARRAY_ARM;
    if(xr_xir_json_object_type(types,type))return XR_XIR_JSON_OBJECT_ARM;
    return XR_XIR_JSON_ARM_COUNT;
}

typedef enum XirJsonFieldAccess {
    XIR_JSON_FIELD_INCLUDE,
    XIR_JSON_FIELD_OMIT,
    XIR_JSON_FIELD_DENY,
} XirJsonFieldAccess;

static inline XirJsonFieldAccess xir_json_encoding_field(uint32_t record_flags, uint32_t field_flags) {
    if (!(field_flags & (XR_XIR_FIELD_PRIVATE | XR_XIR_FIELD_PROTECTED))) return XIR_JSON_FIELD_INCLUDE;
    return (record_flags & XR_XIR_NOMINAL_DERIVE_JSON) ? XIR_JSON_FIELD_OMIT : XIR_JSON_FIELD_DENY;
}

#endif
