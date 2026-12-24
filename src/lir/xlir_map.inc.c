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
 *   Constructors, observations and changes share the receiving registry. The
 *   builtin Map has fixed signatures; every other Map or Set type derives its
 *   own from its key and its value.
 */
/* The largest number of parameters, and the rows one Map or Set type can add:
 * each operation once and the second form of NEW. */
enum { LIR_HASH_PARAMETERS = 3, LIR_HASH_TYPE_ROWS = XR_LIR_MAP_OP_VALUE_AT - XR_LIR_MAP_OP_NEW + 2 };
typedef struct LirMapSignature {
    XrLirMapOperation operation;
    XrLirType result;
    XrLirType parameters[LIR_HASH_PARAMETERS];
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
    {XR_LIR_MAP_OP_KEY_AT, XR_LIR_STRING, {XR_LIR_MAP_STRING_I64, XR_LIR_I64}, 2},
    {XR_LIR_MAP_OP_VALUE_AT, XR_LIR_I64, {XR_LIR_MAP_STRING_I64, XR_LIR_I64}, 2}
};
enum { LIR_MAP_CATALOG_COUNT = sizeof(lir_map_signatures) / sizeof(*lir_map_signatures) };
/* The nullable form of a value, when the module has it. */
static XrLirType lir_find_nullable(const XrLirModule *m, XrLirType value, XrLirType array_element) {
    if (!m->type_index_capacity) return XR_LIR_TYPE_INVALID;
    uint32_t found = m->type_index[lir_type_slot(m, (XrLirTypeView){XR_LIR_TYPE_NULLABLE, value, 0},
        NULL, array_element, NULL, NULL, NULL)];
    return found ? XR_LIR_TYPE_COUNT + found - 1 : XR_LIR_TYPE_INVALID;
}
/* The signature of an operation on a Map or Set that has no builtin number.
 * RECEIVER is the value for a read, a reference to it for a change and the
 * result for NEW. PAIR selects the form of NEW that takes Arrays. */
static bool lir_hash_signature(const XrLirModule *m, XrLirMapOperation operation, XrLirType receiver, bool pair,
    LirMapSignature *output) {
    const bool change = operation >= XR_LIR_MAP_OP_SET && operation <= XR_LIR_MAP_OP_CLEAR;
    const XrLirType table = change ? xr_lir_hash_ref_payload(m, receiver) : receiver;
    if (!xr_lir_hash_table_type(m, table)) return false;
    const XrLirType key = xr_lir_hash_key_type(m, table), value = xr_lir_map_value_type(m, table);
    LirMapSignature shape = {operation, XR_LIR_UNIT, {receiver, key, value}, 2};
    switch (operation) {
    case XR_LIR_MAP_OP_NEW:
        shape = (LirMapSignature){operation, table, {XR_LIR_ARRAY, XR_LIR_ARRAY}, !pair ? 0 : value ? 2 : 1};
        break;
    case XR_LIR_MAP_OP_LEN: shape.result = XR_LIR_I64; shape.count = 1; break;
    case XR_LIR_MAP_OP_GET: shape.result = value ? lir_find_nullable(m, value, xr_lir_map_value_array(m, table)) : 0; break;
    case XR_LIR_MAP_OP_INDEX: shape.result = value; break;
    case XR_LIR_MAP_OP_CONTAINS: case XR_LIR_MAP_OP_REMOVE: shape.result = XR_LIR_I1; break;
    case XR_LIR_MAP_OP_KEYS: shape.result = XR_LIR_ARRAY; shape.count = 1; break;
    case XR_LIR_MAP_OP_VALUES: shape.result = value ? XR_LIR_ARRAY : 0; shape.count = 1; break;
    case XR_LIR_MAP_OP_DISPLAY: shape.result = XR_LIR_STRING; shape.count = 1; break;
    case XR_LIR_MAP_OP_SET: shape.count = value ? 3 : 2; break;
    case XR_LIR_MAP_OP_CLEAR: shape.count = 1; break;
    case XR_LIR_MAP_OP_KEY_AT: shape.result = key; shape.parameters[1] = XR_LIR_I64; break;
    case XR_LIR_MAP_OP_VALUE_AT: shape.result = value; shape.parameters[1] = XR_LIR_I64; break;
    }
    *output = shape;
    return shape.result != XR_LIR_TYPE_INVALID;
}
static bool lir_signature_equal(const XrLirIntrinsic *entry, const LirMapSignature *shape, XrLirType result) {
    if (entry->parameter_count != shape->count || entry->result != result) return false;
    for (uint32_t p = 0; p < shape->count; ++p)
        if (entry->parameters[p] != shape->parameters[p]) return false;
    return true;
}
static bool lir_hash_intrinsic(const XrLirModule *m, const XrLirIntrinsic *entry) {
    if (entry->operation < XR_LIR_MAP_OP_NEW || entry->operation > XR_LIR_MAP_OP_VALUE_AT) return false;
    const XrLirMapOperation operation = (XrLirMapOperation)entry->operation;
    if (operation != XR_LIR_MAP_OP_NEW && !entry->parameter_count) return false;
    LirMapSignature shape;
    return lir_hash_signature(m, operation, operation == XR_LIR_MAP_OP_NEW ? entry->result : entry->parameters[0],
        operation == XR_LIR_MAP_OP_NEW && entry->parameter_count, &shape) && lir_signature_equal(entry, &shape, shape.result);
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
    if (lir_hash_intrinsic(m, entry)) return true;
    for (uint32_t n = 0; n < LIR_MAP_CATALOG_COUNT; ++n) {
        const LirMapSignature *shape = &lir_map_signatures[n];
        if (entry->operation != (uint32_t)shape->operation) continue;
        XrLirType result = shape->result;
        if (shape->operation == XR_LIR_MAP_OP_GET) result = lir_find_nullable(m, result, 0);
        if (result && lir_signature_equal(entry, shape, result)) return true;
    }
    return false;
}
/* COUNT operands select between the two forms of NEW. */
XR_FUNC XrLirStatus xr_lir_map_operation(const XrLirModule *m, XrLirMapOperation operation,
    XrLirType receiver, uint32_t count, uint32_t *output) {
    if (!m || !output || m->failure != XR_LIR_OK) return XR_LIR_INVALID_ARGUMENT;
    *output = 0;
    if (operation == XR_LIR_MAP_OP_NEW && !receiver) receiver = XR_LIR_MAP_STRING_I64;
    for (uint32_t n = 0; n < m->intrinsic_count; ++n) {
        const XrLirIntrinsic *entry = &m->intrinsics[n];
        if (entry->operation == (uint32_t)operation && xr_lir_map_intrinsic_valid(m, entry) &&
            (operation == XR_LIR_MAP_OP_NEW ? entry->result == receiver && (receiver == XR_LIR_MAP_STRING_I64 ||
                entry->parameter_count == count) : entry->parameters[0] == receiver)) {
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
