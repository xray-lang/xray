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
 *   A Set is a table of keys without values, so one catalog serves both. The
 *   IDs of its operations belong to the receiving module.
 */
#ifndef XLIR_MAP_H
#define XLIR_MAP_H
#include "xlir_builder.h"
#include "xlir_display.h"
#include "xlir_types.h"

/* A Set takes the operations that name no value: SET adds its key, KEYS lists
 * its elements and KEY_AT reads one. NEW makes an empty table, and only the
 * builtin Map takes pairs there; a literal has an instruction of its own. */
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
    /* Leaves an empty owner where the value of a present key was. The builtin
     * Map has no such operation, because an i64 has no owner. */
    XR_LIR_MAP_OP_VACATE,
    XR_LIR_MAP_OP_KEY_AT,
    XR_LIR_MAP_OP_VALUE_AT
} XrLirMapOperation;
/* VALUE_ARRAY names the element when the values are Arrays. */
XR_FUNC XrLirStatus xr_lir_map_type(XrLirModule *, XrLirType key, XrLirType value, XrLirType value_array, XrLirType *);
XR_FUNC XrLirStatus xr_lir_set_type(XrLirModule *, XrLirType element, XrLirType *);
/* What can be hashed: a String, a scalar other than unit, or an enum without
 * payloads. */
XR_FUNC bool xr_lir_hash_key_valid(const XrLirModule *, XrLirType);
XR_FUNC XrLirType xr_lir_map_value_array(const XrLirModule *, XrLirType);
/* The Maps and Sets that share one table layout, which is all of them except
 * the builtin Map from String to i64. */
static inline bool xr_lir_hash_table_type(const XrLirModule *module, XrLirType type) {
    XrLirTypeView shape;
    return type >= XR_LIR_TYPE_COUNT && xr_lir_type_view(module, type, &shape) == XR_LIR_OK &&
        (shape.kind == XR_LIR_TYPE_MAP || shape.kind == XR_LIR_TYPE_SET);
}
static inline bool xr_lir_hash_type(const XrLirModule *module, XrLirType type) {
    return type == XR_LIR_MAP_STRING_I64 || xr_lir_hash_table_type(module, type);
}
static inline XrLirType xr_lir_map_value_type(const XrLirModule *module, XrLirType type) {
    XrLirTypeView shape;
    if (type == XR_LIR_MAP_STRING_I64) return XR_LIR_I64;
    return type >= XR_LIR_TYPE_COUNT && xr_lir_type_view(module, type, &shape) == XR_LIR_OK &&
        shape.kind == XR_LIR_TYPE_MAP ? shape.element : XR_LIR_TYPE_INVALID;
}
static inline XrLirType xr_lir_hash_key_type(const XrLirModule *module, XrLirType type) {
    XrLirTypeView shape;
    if (type == XR_LIR_MAP_STRING_I64) return XR_LIR_STRING;
    if (type < XR_LIR_TYPE_COUNT || xr_lir_type_view(module, type, &shape) != XR_LIR_OK) return XR_LIR_TYPE_INVALID;
    return shape.kind == XR_LIR_TYPE_MAP ? (XrLirType)shape.count :
        shape.kind == XR_LIR_TYPE_SET ? shape.element : XR_LIR_TYPE_INVALID;
}
/* The JSON value type when TYPE is the Map of a JSON object. */
static inline XrLirType xr_lir_json_map_element(const XrLirModule *module, XrLirType type) {
    XrLirType value = xr_lir_map_value_type(module, type);
    return value && xr_lir_json_scalar_type(module, value) && xr_lir_hash_key_type(module, type) == XR_LIR_STRING ?
        value : XR_LIR_TYPE_INVALID;
}
/* The Map or Set that TYPE is the storage of or a reference to. An i64 Map has
 * a Cell type and a reference type of its own instead. */
static inline XrLirType xr_lir_hash_ref_payload(const XrLirModule *module, XrLirType type) {
    XrLirType payload = xr_lir_value_ref_payload(module, type);
    return payload && xr_lir_hash_table_type(module, payload) ? payload : XR_LIR_TYPE_INVALID;
}
/* A reference to a whole Map or Set, which a call takes the way it takes one
 * to an Array. */
static inline bool xr_lir_collection_ref(const XrLirModule *module, XrLirType type) {
    return type == XR_LIR_MAP_STRING_I64_REF || xr_lir_hash_ref_payload(module, type);
}
static inline bool xr_lir_map_reads_key(uint32_t operation) {
    return operation == XR_LIR_MAP_OP_GET || operation == XR_LIR_MAP_OP_INDEX || operation == XR_LIR_MAP_OP_CONTAINS;
}
/* These operations edit the table of the binding in argument 0. */
static inline bool xr_lir_map_changes(uint32_t operation) {
    return operation >= XR_LIR_MAP_OP_SET && operation <= XR_LIR_MAP_OP_VACATE;
}
/* These operations take one borrowed key in argument 1. */
static inline bool xr_lir_map_borrows_key(uint32_t operation) {
    return xr_lir_map_reads_key(operation) || (xr_lir_map_changes(operation) && operation != XR_LIR_MAP_OP_CLEAR);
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
