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
