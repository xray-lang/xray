/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_slice.inc.c - One typed catalog for natural borrowed windows
 */
static const struct { XrLirType element, binding; } lir_readonly_windows[] = {
    {XR_LIR_I64, XR_LIR_ARRAY_CELL}, {XR_LIR_I64, XR_LIR_ARRAY_REF},
    {XR_LIR_U8, XR_LIR_ARRAY_CELL}, {XR_LIR_U8, XR_LIR_ARRAY_REF},
    {XR_LIR_I64, XR_LIR_STATE_REF}, {XR_LIR_U8, XR_LIR_STATE_REF},
    {XR_LIR_U64, XR_LIR_ARRAY_CELL}, {XR_LIR_U32, XR_LIR_ARRAY_CELL},
    {XR_LIR_I64, XR_LIR_ARRAY}, {XR_LIR_U8, XR_LIR_ARRAY}, {XR_LIR_U64, XR_LIR_ARRAY}, {XR_LIR_U32, XR_LIR_ARRAY}
};
static const XrLirType lir_mutable_windows[] = {XR_LIR_U8, XR_LIR_U64, XR_LIR_U32, XR_LIR_I64};
enum { LIR_SLICE_OPERATION_BASE = 65536, LIR_SLICE_ID_BASE = 1024,
    LIR_READONLY_WINDOW_COUNT = sizeof(lir_readonly_windows) / sizeof(*lir_readonly_windows),
    LIR_MUTABLE_WINDOW_COUNT = sizeof(lir_mutable_windows) / sizeof(*lir_mutable_windows),
    LIR_SLICE_ROLE_STRIDE = XR_LIR_SLICE_OP_CLEANUP,
    LIR_SLICE_CATALOG_COUNT = LIR_READONLY_WINDOW_COUNT * (LIR_SLICE_ROLE_STRIDE - 1) + 3,
    LIR_SLICE_STRING_BYTES = LIR_READONLY_WINDOW_COUNT * LIR_SLICE_ROLE_STRIDE,
    LIR_SLICE_LOSSY_UTF8 = LIR_SLICE_STRING_BYTES + 1,
    LIR_SLICE_STRING_VALUE_BYTES = LIR_SLICE_LOSSY_UTF8 + 1,
    LIR_SLICE_STATE_STRING_BYTES = LIR_SLICE_STRING_VALUE_BYTES + 1,
    LIR_MUTABLE_SLICE_BASE = LIR_SLICE_STATE_STRING_BYTES + 1,
    LIR_MUTABLE_SLICE_ROLE_COUNT = XR_LIR_SLICE_OP_MUT_MOVE - XR_LIR_SLICE_OP_MUT_NEW + 1,
    LIR_MUTABLE_SLICE_COUNT = LIR_MUTABLE_WINDOW_COUNT * LIR_MUTABLE_SLICE_ROLE_COUNT,
    LIR_BUFFER_MUT_SLICE = LIR_MUTABLE_SLICE_BASE + LIR_MUTABLE_SLICE_COUNT,
    LIR_BUFFER_SLICE = LIR_BUFFER_MUT_SLICE + 1,
    LIR_PART_SLICE_BASE = LIR_BUFFER_SLICE + 1,
    LIR_LENT_SLICE_BASE = LIR_PART_SLICE_BASE + LIR_MUTABLE_WINDOW_COUNT,
    LIR_SLICE_ENCODING_END = LIR_LENT_SLICE_BASE + LIR_MUTABLE_WINDOW_COUNT,
    /* The operation identifies a recipe. Its concrete nominal types come
     * from the receiving module's signature, never the intrinsic id. */
    LIR_SLICE_FIXED_REF = LIR_SLICE_OPERATION_BASE + LIR_SLICE_ENCODING_END,
    LIR_SLICE_FIXED_STATE = LIR_SLICE_FIXED_REF + 1,
    LIR_SLICE_RECORD_FIRST = LIR_SLICE_FIXED_STATE + 1,
    LIR_SLICE_RECORD_LAST = LIR_SLICE_RECORD_FIRST + XR_LIR_SLICE_OP_GET - XR_LIR_SLICE_OP_REBORROW };
XR_FUNC bool xr_lir_internal_slice_type(const XrLirModule *m, XrLirType type) {
    return m && type >= XR_LIR_TYPE_COUNT && type - XR_LIR_TYPE_COUNT < m->type_count &&
        m->types[type - XR_LIR_TYPE_COUNT].shape.kind == XR_LIR_TYPE_SLICE;
}
XR_FUNC bool xr_lir_internal_result_lender_valid(const XrLirModule *m, XrLirType result, uint32_t lender, uint32_t count) {
    return xr_lir_internal_slice_type(m, result) ? lender && lender <= count : !lender;
}
XR_FUNC uint32_t xr_lir_internal_call_lender(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *call) {
    uint32_t lender = 0;
    XrLirCallableType signature;
    if (call->op == XR_LIR_CALL || call->op == XR_LIR_INVOKE) {
        if (call->callee && call->callee <= m->function_count) lender = m->functions[call->callee - 1].result_lender;
    } else if (xr_lir_indirect_call(call->op) && call->operand_count &&
        xr_lir_callable_type_view(m, f->values[call->operands[0] - 1].type, &signature) == XR_LIR_OK &&
        signature.result_lender) lender = signature.result_lender + 1; /* The function value comes first. */
    return lender && lender <= call->operand_count ? lender - 1 : UINT32_MAX;
}
static bool lir_slice_decode(uint32_t operation, XrLirSliceIntrinsic *output) {
    if (operation < LIR_SLICE_OPERATION_BASE) return false;
    uint32_t encoded = operation - LIR_SLICE_OPERATION_BASE;
    if (encoded >= LIR_MUTABLE_SLICE_BASE && encoded < LIR_MUTABLE_SLICE_BASE + LIR_MUTABLE_SLICE_COUNT) {
        uint32_t index = encoded - LIR_MUTABLE_SLICE_BASE;
        XrLirSliceOperation role = XR_LIR_SLICE_OP_MUT_NEW + index % LIR_MUTABLE_SLICE_ROLE_COUNT;
        *output = (XrLirSliceIntrinsic){.operation=role, .element=lir_mutable_windows[index / LIR_MUTABLE_SLICE_ROLE_COUNT],
            .binding_type=role == XR_LIR_SLICE_OP_MUT_NEW ? XR_LIR_ARRAY_CELL : XR_LIR_TYPE_INVALID};
        return true;
    }
    if (encoded >= LIR_PART_SLICE_BASE && encoded < LIR_SLICE_ENCODING_END) {
        const bool lent = encoded >= LIR_LENT_SLICE_BASE;
        *output = (XrLirSliceIntrinsic){.operation=XR_LIR_SLICE_OP_MUT_NEW, .part=!lent,
            .binding_type=lent ? XR_LIR_ARRAY_REF : XR_LIR_ARRAY_CELL,
            .element=lir_mutable_windows[encoded - (lent ? LIR_LENT_SLICE_BASE : LIR_PART_SLICE_BASE)]};
        return true;
    }
    if (encoded == LIR_BUFFER_MUT_SLICE || encoded == LIR_BUFFER_SLICE) {
        *output = (XrLirSliceIntrinsic){.operation=encoded == LIR_BUFFER_MUT_SLICE ?
            XR_LIR_SLICE_OP_BUFFER_MUT_NEW : XR_LIR_SLICE_OP_BUFFER_NEW, .element=XR_LIR_U8};
        return true;
    }
    if (encoded == LIR_SLICE_LOSSY_UTF8) {
        *output = (XrLirSliceIntrinsic){.operation=XR_LIR_SLICE_OP_LOSSY_UTF8, .element=XR_LIR_U8};
        return true;
    }
    if (encoded == LIR_SLICE_STRING_BYTES) {
        *output = (XrLirSliceIntrinsic){.operation=XR_LIR_SLICE_OP_NEW, .element=XR_LIR_U8,
            .binding_type=XR_LIR_STRING_CELL};
        return true;
    }
    if (encoded == LIR_SLICE_STRING_VALUE_BYTES) {
        *output = (XrLirSliceIntrinsic){.operation=XR_LIR_SLICE_OP_NEW, .element=XR_LIR_U8,
            .binding_type=XR_LIR_STRING};
        return true;
    }
    if (encoded == LIR_SLICE_STATE_STRING_BYTES) {
        *output = (XrLirSliceIntrinsic){.operation=XR_LIR_SLICE_OP_NEW, .element=XR_LIR_U8,
            .binding_type=XR_LIR_STATE_REF, .state_string=true};
        return true;
    }
    uint32_t role = encoded % LIR_SLICE_ROLE_STRIDE, family = encoded / LIR_SLICE_ROLE_STRIDE;
    if (!role || family >= LIR_READONLY_WINDOW_COUNT) return false;
    XrLirType binding = lir_readonly_windows[family].binding;
    if (binding != XR_LIR_ARRAY_CELL && role != XR_LIR_SLICE_OP_NEW) return false;
    *output = (XrLirSliceIntrinsic){.operation=(XrLirSliceOperation)role, .element=lir_readonly_windows[family].element,
        .binding_type=role == XR_LIR_SLICE_OP_NEW ? binding : XR_LIR_TYPE_INVALID};
    return true;
}
static XrLirType lir_slice_find_type(const XrLirModule *m, XrLirType element, bool exclusive) {
    for (uint32_t n = 0; m && n < m->type_count; ++n)
        if (m->types[n].shape.kind == XR_LIR_TYPE_SLICE && m->types[n].shape.element == element &&
            m->types[n].shape.count == (uint32_t)exclusive)
            return XR_LIR_TYPE_COUNT + n;
    return XR_LIR_TYPE_INVALID;
}
static bool lir_slice_entry(const XrLirModule *m, const XrLirIntrinsic *entry, XrLirSliceIntrinsic *output) {
    if (entry->operation < LIR_SLICE_FIXED_REF) return lir_slice_decode(entry->operation, output);
    if (entry->operation > LIR_SLICE_RECORD_LAST || !entry->parameters || !entry->parameter_count) return false;
    const bool create = entry->operation <= LIR_SLICE_FIXED_STATE;
    const XrLirType type = create ? entry->result : entry->parameters[0];
    if (!xr_lir_internal_slice_type(m, type)) return false;
    const XrLirTypeView slice = m->types[type - XR_LIR_TYPE_COUNT].shape;
    if (slice.count) return false;
    if (!create) {
        if (slice.element < XR_LIR_TYPE_COUNT) return false;
        *output = (XrLirSliceIntrinsic){.element=slice.element,
            .operation=XR_LIR_SLICE_OP_REBORROW + (entry->operation - LIR_SLICE_RECORD_FIRST)};
        return true;
    }
    const bool state = entry->operation == LIR_SLICE_FIXED_STATE;
    const XrLirType binding = entry->parameters[0];
    if (state) {
        if (binding != XR_LIR_STATE_REF) return false;
    } else {
        const XrLirType payload = xr_lir_inline_ref_payload(m, binding);
        if (!xr_lir_internal_fixed_array_type(m, payload) ||
            m->types[payload - XR_LIR_TYPE_COUNT].shape.element != slice.element) return false;
    }
    *output = (XrLirSliceIntrinsic){.operation=XR_LIR_SLICE_OP_NEW, .element=slice.element,
        .binding_type=binding, .state_fixed=state};
    return true;
}
static uint32_t lir_slice_signature(XrLirSliceIntrinsic shape, XrLirType slice,
    XrLirType parameters[4], XrLirType *result) {
    parameters[0] = slice; *result = slice;
    switch (shape.operation) {
    case XR_LIR_SLICE_OP_MUT_NEW:
    case XR_LIR_SLICE_OP_NEW:
        parameters[0] = shape.binding_type;
        if (shape.binding_type == XR_LIR_STRING_CELL || shape.binding_type == XR_LIR_STRING ||
            shape.state_string) return 1;
        parameters[1] = parameters[2] = XR_LIR_I64; return 3;
    case XR_LIR_SLICE_OP_REBORROW:
        parameters[1] = parameters[2] = XR_LIR_I64; parameters[3] = XR_LIR_I1; return 4;
    case XR_LIR_SLICE_OP_MUT_MOVE: case XR_LIR_SLICE_OP_BIND: return 1;
    case XR_LIR_SLICE_OP_MUT_LEN: case XR_LIR_SLICE_OP_LEN: *result = XR_LIR_I64; return 1;
    case XR_LIR_SLICE_OP_MUT_GET: case XR_LIR_SLICE_OP_GET: *result = shape.element; parameters[1] = XR_LIR_I64; return 2;
    case XR_LIR_SLICE_OP_MUT_SET:
        *result = XR_LIR_UNIT; parameters[1] = XR_LIR_I64; parameters[2] = shape.element; return 3;
    case XR_LIR_SLICE_OP_COPY: *result = XR_LIR_ARRAY; return 1;
    case XR_LIR_SLICE_OP_LOSSY_UTF8: *result = XR_LIR_STRING; return 1;
    default: return 0;
    }
}
XR_FUNC bool xr_lir_internal_slice_intrinsic_valid(const XrLirModule *m, const XrLirIntrinsic *entry) {
    XrLirSliceIntrinsic shape; XrLirType parameters[4] = {0}, result;
    if (!entry || !entry->scalar_sync || !lir_slice_entry(m, entry, &shape)) return false;
    XrLirType type = lir_slice_find_type(m, shape.element, xr_lir_slice_role_exclusive(shape.operation));
    if (shape.operation == XR_LIR_SLICE_OP_BUFFER_NEW)
        return type && entry->parameters && entry->parameter_count == 1 && entry->result == type &&
            xr_lir_class_storage(m, entry->parameters[0]) == XR_NATIVE_DECLARATION_BUFFER_STORAGE;
    if (shape.operation == XR_LIR_SLICE_OP_BUFFER_MUT_NEW)
        return type && entry->parameters && entry->parameter_count == 3 && entry->result == type &&
            xr_lir_class_storage(m, entry->parameters[0]) == XR_NATIVE_DECLARATION_BUFFER_STORAGE &&
            xr_lir_class_storage(m, entry->parameters[1]) == XR_NATIVE_DECLARATION_BUFFER_MUT_PTR &&
            entry->parameters[2] == XR_LIR_I64;
    uint32_t count = lir_slice_signature(shape, type, parameters, &result);
    if (!type || !count || !entry->parameters || entry->parameter_count != count || entry->result != result) return false;
    for (uint32_t p = 0; p < count; ++p) if (entry->parameters[p] != parameters[p]) return false;
    return true;
}
XR_FUNC const XrLirIntrinsic *xr_lir_internal_slice_intrinsic(const XrLirModule *m, uint32_t id) {
    for (uint32_t n = 0; m && m->failure == XR_LIR_OK && n < m->intrinsic_count; ++n)
        if (m->intrinsics[n].id == id && xr_lir_internal_slice_intrinsic_valid(m, &m->intrinsics[n]))
            return &m->intrinsics[n];
    return NULL;
}
XR_FUNC XrLirStatus xr_lir_slice_intrinsic_view(const XrLirModule *m, uint32_t id, XrLirSliceIntrinsic *output) {
    if (!m || !output || m->failure != XR_LIR_OK) return XR_LIR_INVALID_ARGUMENT;
    const XrLirIntrinsic *entry = xr_lir_internal_slice_intrinsic(m, id);
    XrLirSliceIntrinsic shape;
    if (!entry || !lir_slice_entry(m, entry, &shape)) return XR_LIR_UNSUPPORTED;
    if (shape.operation == XR_LIR_SLICE_OP_BUFFER_MUT_NEW || shape.operation == XR_LIR_SLICE_OP_BUFFER_NEW)
        shape.binding_type = entry->parameters[0];
    shape.id = id; *output = shape; return XR_LIR_OK;
}
static XrLirStatus lir_slice_find(const XrLirModule *m, XrLirSliceIntrinsic wanted, uint32_t *output) {
    if (!m || !output || m->failure != XR_LIR_OK) return XR_LIR_INVALID_ARGUMENT;
    for (uint32_t n = 0; n < m->intrinsic_count; ++n) {
        XrLirSliceIntrinsic shape;
        if (xr_lir_slice_intrinsic_view(m, m->intrinsics[n].id, &shape) == XR_LIR_OK &&
            shape.operation == wanted.operation && shape.element == wanted.element &&
            shape.binding_type == wanted.binding_type && shape.part == wanted.part && !shape.state_string &&
            shape.state_fixed == wanted.state_fixed) {
            *output = shape.id; return XR_LIR_OK;
        }
    }
    return XR_LIR_UNSUPPORTED;
}
XR_FUNC XrLirStatus xr_lir_slice_operation(const XrLirModule *m, XrLirSliceOperation operation,
    XrLirType element, XrLirType binding, uint32_t *output) {
    return lir_slice_find(m, (XrLirSliceIntrinsic){.operation=operation, .element=element, .binding_type=binding}, output);
}
XR_FUNC XrLirStatus xr_lir_slice_fixed_state(const XrLirModule *m, XrLirType element, uint32_t *output) {
    return lir_slice_find(m, (XrLirSliceIntrinsic){.operation=XR_LIR_SLICE_OP_NEW, .element=element,
        .binding_type=XR_LIR_STATE_REF, .state_fixed=true}, output);
}
/* The window over a part that its binding gives back after the view is made. */
XR_FUNC XrLirStatus xr_lir_slice_part_window(const XrLirModule *m, XrLirType element, uint32_t *output) {
    return lir_slice_find(m, (XrLirSliceIntrinsic){.operation=XR_LIR_SLICE_OP_MUT_NEW, .element=element,
        .binding_type=XR_LIR_ARRAY_CELL, .part=true}, output);
}
XR_FUNC XrLirStatus xr_lir_slice_state_string(const XrLirModule *m, uint32_t *id) {
    if (!m || !id || m->failure != XR_LIR_OK) return XR_LIR_INVALID_ARGUMENT;
    uint32_t intrinsic = LIR_SLICE_ID_BASE + LIR_SLICE_STATE_STRING_BYTES;
    XrLirSliceIntrinsic shape;
    if (xr_lir_slice_intrinsic_view(m, intrinsic, &shape) != XR_LIR_OK || !shape.state_string)
        return XR_LIR_UNSUPPORTED;
    *id = intrinsic;
    return XR_LIR_OK;
}
XR_FUNC XrLirStatus xr_lir_slice_library_catalog_install(XrLirModule *m, uint32_t flags) {
    if (flags & ~(XR_LIR_SLICE_LIBRARY_DISPLAY | XR_LIR_SLICE_LIBRARY_STRING |
            XR_LIR_SLICE_LIBRARY_RANGE | XR_LIR_SLICE_LIBRARY_MAP |
            XR_LIR_SLICE_LIBRARY_LOSSY_UTF8)) return XR_LIR_INVALID_ARGUMENT;
    uint32_t catalog = LIR_LIBRARY_SLICE | LIR_LIBRARY_ARRAY;
    if (flags & XR_LIR_SLICE_LIBRARY_DISPLAY) catalog |= LIR_LIBRARY_DISPLAY;
    if (flags & XR_LIR_SLICE_LIBRARY_STRING) catalog |= LIR_LIBRARY_STRING;
    if (flags & XR_LIR_SLICE_LIBRARY_RANGE) catalog |= LIR_LIBRARY_RANGE;
    if (flags & XR_LIR_SLICE_LIBRARY_MAP) catalog |= LIR_LIBRARY_MAP;
    if (flags & XR_LIR_SLICE_LIBRARY_LOSSY_UTF8) catalog |= LIR_LIBRARY_LOSSY_UTF8;
    return lir_library_catalog(m, catalog);
}
XR_FUNC XrLirStatus xr_lir_slice_catalog_install(XrLirModule *m) {
    return xr_lir_slice_library_catalog_install(m, 0);
}
