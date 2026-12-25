/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_map.inc.c - One typed catalog for canonical Map operations
 *
 * KEY CONCEPT:
 *   Constructors, observations and mutations share the receiving registry.
 *   Nullable lookup results retain their declared map element type.
 */
enum { LIR_MAP_JSON_CATALOG_OFFSET = 16, LIR_MAP_JSON_CATALOG_COUNT = 12, LIR_MAP_BOOL_CATALOG_OFFSET = 18 };
typedef struct LirMapSignature {
    XrLirMapOperation operation;
    XrLirType result;
    XrLirType parameters[3];
    uint32_t count;
} LirMapSignature;
static const LirMapSignature lir_map_signatures[] = {
    {XR_LIR_MAP_OP_NEW, XR_LIR_MAP_STRING_I64, {0}, 0},
    {XR_LIR_MAP_OP_LEN, XR_LIR_I64, {XR_LIR_MAP_STRING_I64}, 1},
    {XR_LIR_MAP_OP_GET, XR_LIR_I64, {XR_LIR_MAP_STRING_I64, XR_LIR_STRING}, 2},
    {XR_LIR_MAP_OP_INDEX, XR_LIR_I64, {XR_LIR_MAP_STRING_I64, XR_LIR_STRING}, 2},
    {XR_LIR_MAP_OP_CONTAINS, XR_LIR_I1, {XR_LIR_MAP_STRING_I64, XR_LIR_STRING}, 2},
    {XR_LIR_MAP_OP_KEYS, XR_LIR_ARRAY, {XR_LIR_MAP_STRING_I64}, 1},
    {XR_LIR_MAP_OP_VALUES, XR_LIR_ARRAY, {XR_LIR_MAP_STRING_I64}, 1},
    {XR_LIR_MAP_OP_DISPLAY, XR_LIR_STRING, {XR_LIR_MAP_STRING_I64}, 1},
    {XR_LIR_MAP_OP_SET, XR_LIR_UNIT, {XR_LIR_MAP_STRING_I64_CELL, XR_LIR_STRING, XR_LIR_I64}, 3},
    {XR_LIR_MAP_OP_REMOVE, XR_LIR_I1, {XR_LIR_MAP_STRING_I64_CELL, XR_LIR_STRING}, 2},
    {XR_LIR_MAP_OP_CLEAR, XR_LIR_UNIT, {XR_LIR_MAP_STRING_I64_CELL}, 1},
    {XR_LIR_MAP_OP_SET, XR_LIR_UNIT, {XR_LIR_MAP_STRING_I64_REF, XR_LIR_STRING, XR_LIR_I64}, 3},
    {XR_LIR_MAP_OP_REMOVE, XR_LIR_I1, {XR_LIR_MAP_STRING_I64_REF, XR_LIR_STRING}, 2},
    {XR_LIR_MAP_OP_CLEAR, XR_LIR_UNIT, {XR_LIR_MAP_STRING_I64_REF}, 1},
    {XR_LIR_MAP_OP_GET, XR_LIR_STRING, {XR_LIR_MAP_STRING_STRING, XR_LIR_STRING}, 2},
    {XR_LIR_MAP_OP_LEN, XR_LIR_I64, {XR_LIR_MAP_STRING_STRING}, 1},
    {XR_LIR_MAP_OP_KEYS, XR_LIR_ARRAY, {XR_LIR_MAP_STRING_STRING}, 1},
    {XR_LIR_MAP_OP_NEW, XR_LIR_MAP_STRING_STRING, {XR_LIR_ARRAY, XR_LIR_ARRAY}, 2},
    {XR_LIR_MAP_OP_INDEX, XR_LIR_STRING, {XR_LIR_MAP_STRING_STRING, XR_LIR_STRING}, 2},
    {XR_LIR_MAP_OP_LEN, XR_LIR_I64, {XR_LIR_MAP_STRING_BOOL}, 1},
    {XR_LIR_MAP_OP_GET, XR_LIR_I1, {XR_LIR_MAP_STRING_BOOL, XR_LIR_STRING}, 2},
    {XR_LIR_MAP_OP_INDEX, XR_LIR_I1, {XR_LIR_MAP_STRING_BOOL, XR_LIR_STRING}, 2},
    {XR_LIR_MAP_OP_CONTAINS, XR_LIR_I1, {XR_LIR_MAP_STRING_BOOL, XR_LIR_STRING}, 2},
    {XR_LIR_MAP_OP_KEYS, XR_LIR_ARRAY, {XR_LIR_MAP_STRING_BOOL}, 1},
    {XR_LIR_MAP_OP_VALUES, XR_LIR_ARRAY, {XR_LIR_MAP_STRING_BOOL}, 1},
    {XR_LIR_MAP_OP_NEW, XR_LIR_MAP_STRING_BOOL, {XR_LIR_ARRAY, XR_LIR_ARRAY}, 2},
    {XR_LIR_MAP_OP_LEN, XR_LIR_I64, {XR_LIR_MAP_STRING_F64}, 1},
    {XR_LIR_MAP_OP_GET, XR_LIR_F64, {XR_LIR_MAP_STRING_F64, XR_LIR_STRING}, 2},
    {XR_LIR_MAP_OP_INDEX, XR_LIR_F64, {XR_LIR_MAP_STRING_F64, XR_LIR_STRING}, 2},
    {XR_LIR_MAP_OP_CONTAINS, XR_LIR_I1, {XR_LIR_MAP_STRING_F64, XR_LIR_STRING}, 2},
    {XR_LIR_MAP_OP_KEYS, XR_LIR_ARRAY, {XR_LIR_MAP_STRING_F64}, 1},
    {XR_LIR_MAP_OP_VALUES, XR_LIR_ARRAY, {XR_LIR_MAP_STRING_F64}, 1},
    {XR_LIR_MAP_OP_NEW, XR_LIR_MAP_STRING_F64, {XR_LIR_ARRAY, XR_LIR_ARRAY}, 2},
    {XR_LIR_MAP_OP_VALUES, XR_LIR_ARRAY, {XR_LIR_MAP_STRING_STRING}, 1}
};
enum { LIR_MAP_CATALOG_COUNT = sizeof(lir_map_signatures) / sizeof(*lir_map_signatures) };
static bool lir_json_map_intrinsic(const XrLirModule *m, const XrLirIntrinsic *entry) {
    if (entry->operation == XR_LIR_MAP_OP_NEW)
        return !entry->parameter_count && xr_lir_json_map_element(m,entry->result);
    if (!entry->parameter_count) return false;
    if (entry->parameters[0] == XR_LIR_STATE_REF || xr_lir_json_map_element(m, xr_lir_map_ref_payload(m, entry->parameters[0]))) {
        switch (entry->operation) {
        case XR_LIR_MAP_OP_SET:
            return entry->parameter_count == 3 && entry->parameters[1] == XR_LIR_STRING &&
                xr_lir_json_scalar_type(m,entry->parameters[2]) && entry->result == XR_LIR_UNIT;
        case XR_LIR_MAP_OP_REMOVE:
            return entry->parameter_count == 2 && entry->parameters[1] == XR_LIR_STRING && entry->result == XR_LIR_I1;
        case XR_LIR_MAP_OP_CLEAR: return entry->parameter_count == 1 && entry->result == XR_LIR_UNIT;
        default: return false;
        }
    }
    XrLirType element = xr_lir_json_map_element(m,entry->parameters[0]);
    if (!element) return false;
    if (entry->operation == XR_LIR_MAP_OP_LEN)
        return entry->parameter_count == 1 && entry->result == XR_LIR_I64;
    if (xr_lir_map_is_snapshot(entry->operation))
        return entry->parameter_count == 1 && entry->result == XR_LIR_ARRAY;
    if (xr_lir_map_reads_position(entry->operation))
        return entry->parameter_count == 2 && entry->parameters[1] == XR_LIR_I64 &&
            entry->result == (entry->operation == XR_LIR_MAP_OP_KEY_AT ? XR_LIR_STRING : element);
    if (entry->parameter_count != 2 || entry->parameters[1] != XR_LIR_STRING) return false;
    switch (entry->operation) {
    case XR_LIR_MAP_OP_CONTAINS: return entry->result == XR_LIR_I1;
    case XR_LIR_MAP_OP_INDEX: return entry->result == element;
    case XR_LIR_MAP_OP_GET: {
        XrLirTypeView result;
        return xr_lir_type_view(m,entry->result,&result) == XR_LIR_OK &&
            result.kind == XR_LIR_TYPE_NULLABLE && result.element == element;
    }
    default: return false;
    }
}

/* Lowering also needs this role while the module is still under construction. */
XR_FUNC uint32_t xr_lir_internal_map_role(const XrLirModule *m, const XrLirInstructionView *v) {
    if (!m || !v || v->op != XR_LIR_CALL_INTRINSIC) return 0;
    for (uint32_t i = 0; i < m->intrinsic_count; ++i) {
        const XrLirIntrinsic *entry = &m->intrinsics[i];
        if (entry->id == v->intrinsic)
            return xr_lir_map_intrinsic_valid(m, entry) ? entry->operation : 0;
    }
    return 0;
}

XR_FUNC bool xr_lir_map_intrinsic_valid(const XrLirModule *m, const XrLirIntrinsic *entry) {
    if (!m || !entry || !entry->scalar_sync || (entry->parameter_count && !entry->parameters)) return false;
    if (lir_json_map_intrinsic(m, entry)) return true;
    XrLirType binding = entry->parameter_count ? xr_lir_map_ref_payload(m, entry->parameters[0]) : 0;
    if (binding) return entry->operation == XR_LIR_MAP_OP_SET && entry->result == XR_LIR_UNIT &&
        entry->parameter_count == 3 && entry->parameters[1] == XR_LIR_STRING &&
        entry->parameters[2] == xr_lir_map_value_type(m, binding);
    XrLirType record = entry->parameter_count ? xr_lir_record_map_element(m, entry->parameters[0]) : 0;
    if (record) {
        switch (entry->operation) {
        case XR_LIR_MAP_OP_LEN: return entry->parameter_count == 1 && entry->result == XR_LIR_I64;
        case XR_LIR_MAP_OP_KEYS: return entry->parameter_count == 1 && entry->result == XR_LIR_ARRAY;
        case XR_LIR_MAP_OP_INDEX: return entry->parameter_count == 2 && entry->parameters[1] == XR_LIR_STRING &&
            entry->result == record;
        default: return false;
        }
    }
    for (uint32_t n = 0; n < LIR_MAP_CATALOG_COUNT; ++n) {
        const LirMapSignature *shape = &lir_map_signatures[n];
        if (entry->operation != (uint32_t)shape->operation || entry->parameter_count != shape->count) continue;
        if (shape->operation == XR_LIR_MAP_OP_GET) {
            XrLirTypeView result = {0};
            if (xr_lir_type_view(m, entry->result, &result) != XR_LIR_OK ||
                result.kind != XR_LIR_TYPE_NULLABLE || result.element != shape->result) continue;
        } else if (entry->result != shape->result) continue;
        bool same = true;
        for (uint32_t p = 0; p < shape->count; ++p)
            same &= entry->parameters[p] == shape->parameters[p];
        if (same) return true;
    }
    return false;
}
XR_FUNC XrLirStatus xr_lir_map_operation(const XrLirModule *m, XrLirMapOperation operation,
    XrLirType receiver, uint32_t *output) {
    if (!m || !output || m->failure != XR_LIR_OK) return XR_LIR_INVALID_ARGUMENT;
    *output = 0;
    if (operation == XR_LIR_MAP_OP_NEW && !receiver) receiver = XR_LIR_MAP_STRING_I64;
    for (uint32_t n = 0; n < m->intrinsic_count; ++n) {
        const XrLirIntrinsic *entry = &m->intrinsics[n];
        if (entry->operation == (uint32_t)operation && xr_lir_map_intrinsic_valid(m, entry) &&
            (operation == XR_LIR_MAP_OP_NEW ? entry->result == receiver : entry->parameters[0] == receiver)) {
            *output = entry->id; return XR_LIR_OK;
        }
    }
    return XR_LIR_UNSUPPORTED;
}
XR_FUNC XrLirStatus xr_lir_map_catalog_install(XrLirModule *m, bool slices, bool arrays,
    bool display, bool strings, bool ranges) {
    return lir_library_catalog(m, (slices ? LIR_LIBRARY_SLICE : 0) | (arrays ? LIR_LIBRARY_ARRAY : 0) |
        (display ? LIR_LIBRARY_DISPLAY : 0) | (strings ? LIR_LIBRARY_STRING : 0) |
        (ranges ? LIR_LIBRARY_RANGE : 0) | LIR_LIBRARY_MAP);
}
XR_FUNC bool xr_lir_string_read_operand(const XrLirModule *m, const XrLirInstructionView *v, uint32_t a) {
    if (!m || !v || a >= v->operand_count) return false;
    switch (v->op) {
    /* PRINT only reads each operand, a String among them. */
    case XR_LIR_STRING_LEN: case XR_LIR_STRING_BYTE_LEN: case XR_LIR_PRINT:
    case XR_LIR_STRING_EQUAL: case XR_LIR_STRING_ORDER: case XR_LIR_STRING_TEST:
    case XR_LIR_STRING_INDEX_OF: case XR_LIR_STRING_LAST_INDEX_OF:
        return true;
    case XR_LIR_CALL_INTRINSIC:
        if (a != 1) return false;
        for (uint32_t n = 0; n < m->intrinsic_count; ++n)
            if (m->intrinsics[n].id == v->intrinsic)
                return xr_lir_map_intrinsic_valid(m, &m->intrinsics[n]) &&
                    xr_lir_map_reads_key(m->intrinsics[n].operation);
        return false;
    default:
        return false;
    }
}
