/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_map.h - Receiving-owned Map roles and exact physical signatures
 *
 * KEY CONCEPT:
 *   Intrinsic IDs belong to the receiving module. Queries preserve the closed
 *   String/I64 family and the actual mutation receiver type.
 */
#ifndef XLIR_MAP_H
#define XLIR_MAP_H
#include "xlir_builder.h"
#include "xlir_types.h"

/* These roles carry the exact closed String/I64 physical family. Intrinsic
 * IDs are local to the receiving module and are obtained by this query. */
typedef enum XrLirMapOperation {
    XR_LIR_MAP_OP_NEW = 1024,
    XR_LIR_MAP_OP_LEN,
    XR_LIR_MAP_OP_GET,
    XR_LIR_MAP_OP_INDEX,
    XR_LIR_MAP_OP_CONTAINS,
    XR_LIR_MAP_OP_KEYS,
    XR_LIR_MAP_OP_VALUES,
    XR_LIR_MAP_OP_DISPLAY,
    XR_LIR_MAP_OP_SET,
    XR_LIR_MAP_OP_REMOVE,
    XR_LIR_MAP_OP_CLEAR,
    XR_LIR_MAP_OP_KEY_AT,
    XR_LIR_MAP_OP_VALUE_AT
} XrLirMapOperation;
static inline XrLirType xr_lir_map_element(XrLirType type) {
    if (type == XR_LIR_MAP_STRING_I64) return XR_LIR_I64;
    if (type == XR_LIR_MAP_STRING_STRING) return XR_LIR_STRING;
    if (type == XR_LIR_MAP_STRING_BOOL) return XR_LIR_I1;
    if (type == XR_LIR_MAP_STRING_F64) return XR_LIR_F64;
    return XR_LIR_TYPE_INVALID;
}
XR_FUNC XrLirStatus xr_lir_json_map_type(XrLirModule *, XrLirType element, XrLirType *);
XR_FUNC XrLirStatus xr_lir_record_map_type(XrLirModule *, XrLirType element, XrLirType *);
static inline XrLirType xr_lir_json_map_element(const XrLirModule *module, XrLirType type) {
    XrLirTypeView shape;
    return type >= XR_LIR_TYPE_COUNT && xr_lir_type_view(module, type, &shape) == XR_LIR_OK &&
        shape.kind == XR_LIR_TYPE_JSON_SCALAR_MAP ? shape.element : XR_LIR_TYPE_INVALID;
}
static inline bool xr_lir_class_map_field(const XrLirModule *module, XrLirType type) {
    return xr_lir_map_element(type) || xr_lir_json_map_element(module, type);
}
static inline XrLirType xr_lir_record_map_element(const XrLirModule *module, XrLirType type) {
    XrLirTypeView shape;
    return type >= XR_LIR_TYPE_COUNT && xr_lir_type_view(module, type, &shape) == XR_LIR_OK &&
        shape.kind == XR_LIR_TYPE_RECORD_MAP ? shape.element : XR_LIR_TYPE_INVALID;
}
static inline XrLirType xr_lir_map_value_type(const XrLirModule *module, XrLirType type) {
    XrLirType builtin = xr_lir_map_element(type);
    if (builtin) return builtin;
    XrLirType json = xr_lir_json_map_element(module, type);
    return json ? json : xr_lir_record_map_element(module, type);
}
/* The Map that TYPE is the storage of or a reference to. An i64 Map has a Cell
 * type and a reference type of its own instead. */
static inline XrLirType xr_lir_map_ref_payload(const XrLirModule *module, XrLirType type) {
    XrLirType payload = xr_lir_value_ref_payload(module, type);
    return payload && xr_lir_map_value_type(module, payload) ? payload : XR_LIR_TYPE_INVALID;
}
static inline bool xr_lir_map_binding(const XrLirModule *module, XrLirType type) {
    return type == XR_LIR_MAP_STRING_I64_CELL || xr_lir_map_ref_payload(module, type);
}
/* A reference to a whole Map or Set, which a call takes the way it takes one
 * to an Array. */
static inline bool xr_lir_collection_ref(const XrLirModule *module, XrLirType type) {
    return type == XR_LIR_MAP_STRING_I64_REF || type == XR_LIR_SET_I64_REF || xr_lir_map_ref_payload(module, type);
}
static inline bool xr_lir_map_reads_key(uint32_t operation) {
    return operation == XR_LIR_MAP_OP_GET || operation == XR_LIR_MAP_OP_INDEX || operation == XR_LIR_MAP_OP_CONTAINS;
}
/* These operations take one borrowed key in argument 1. */
static inline bool xr_lir_map_borrows_key(uint32_t operation) {
    return xr_lir_map_reads_key(operation) || operation == XR_LIR_MAP_OP_SET || operation == XR_LIR_MAP_OP_REMOVE;
}
static inline bool xr_lir_map_reads_position(uint32_t operation) {
    return operation == XR_LIR_MAP_OP_KEY_AT || operation == XR_LIR_MAP_OP_VALUE_AT;
}
static inline bool xr_lir_map_is_snapshot(uint32_t operation) {
    return operation == XR_LIR_MAP_OP_KEYS || operation == XR_LIR_MAP_OP_VALUES;
}
typedef struct XrLirMapLiteralOrigin { uint32_t kind,line,column; } XrLirMapLiteralOrigin;
typedef struct XrLirMapLiteral {
    const char *path;
    uint32_t path_length;
    const XrLirMapLiteralOrigin *items;
    uint32_t count;
} XrLirMapLiteral;
/* Ordinals start at one. All spans are copied into the module; views return
 * separately owned spans, independent of the descriptor vector's growth. */
XR_FUNC XrLirStatus xr_lir_map_literal_add(XrLirModule *,const XrLirMapLiteral *,uint32_t *);
XR_FUNC uint32_t xr_lir_map_literal_count(const XrLirModule *);
XR_FUNC XrLirStatus xr_lir_map_literal_view(const XrLirModule *,uint32_t,XrLirMapLiteral *);
XR_FUNC XrLirStatus xr_lir_map_literals_copy(XrLirModule *,const XrLirModule *);
XR_FUNC XrLirStatus xr_lir_map_operation(const XrLirModule *, XrLirMapOperation,
    XrLirType receiver, uint32_t *id);
XR_FUNC bool xr_lir_map_intrinsic_valid(const XrLirModule *, const XrLirIntrinsic *);
XR_FUNC XrLirStatus xr_lir_map_catalog_install(XrLirModule *, bool slices, bool arrays,
    bool display, bool strings, bool ranges);
#endif // XLIR_MAP_H
