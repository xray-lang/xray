/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_display.inc.c - Shared qualification and physical catalog projection
 */
XR_FUNC bool xr_lir_display_type(const XrLirModule *m, XrLirType type, XrLirType array_element) {
    /* f32 carries its exact 4-byte bits through the same POD display path as
     * the other transport scalars; its decimal text comes from the runtime. */
    if (type == XR_LIR_I1 || type == XR_LIR_U8 || type == XR_LIR_U32 ||
        type == XR_LIR_U64 || type == XR_LIR_F32) return true;
    if (xr_lir_format_display_type(m, type, array_element) || xr_lir_json_scalar_type(m, type)) return true;
    bool nullable = false;
    while (type >= XR_LIR_TYPE_COUNT) {
        XrLirTypeView shape = {0};
        if (xr_lir_type_view(m, type, &shape) != XR_LIR_OK ||
            shape.kind != XR_LIR_TYPE_NULLABLE || shape.element >= type) return false;
        nullable = true;
        type = shape.element;
    }
    return nullable && lir_pod_scalar(type) < XR_POD_SCALAR_COUNT;
}
/* A value whose text the runtime writes from the image of its type. An Array
 * of other packed elements and a Nullable of a scalar have shorter ways. */
XR_FUNC bool xr_lir_format_display_type(const XrLirModule *m, XrLirType type, XrLirType array_element) {
    const bool array = type == XR_LIR_ARRAY;
    if (array && array_element == XR_LIR_RUNE) return true;
    const XrLirTypeData *row = xr_lir_internal_constructed_data(m, array ? array_element : type);
    if (!row || !row->inline_display) return false;
    if (array || row->shape.kind != XR_LIR_TYPE_NULLABLE) return array || row->shape.kind != XR_LIR_TYPE_ARRAY_ELEMENT;
    while (row && row->shape.kind == XR_LIR_TYPE_NULLABLE) {
        type = row->shape.element;
        row = xr_lir_internal_constructed_data(m, type);
    }
    return row || lir_pod_scalar(type) >= XR_POD_SCALAR_COUNT;
}
XR_FUNC bool xr_lir_display_intrinsic_valid(const XrLirIntrinsic *entry) {
    return entry && entry->operation == XR_LIR_INTRINSIC_DISPLAY && entry->scalar_sync &&
        entry->result == XR_LIR_STRING && !entry->parameter_count && !entry->parameters;
}
XR_FUNC bool xr_lir_display_point(const XrLirModule *m, const XrLirInstructionView *v) {
    if (!m || !v || v->op != XR_LIR_CALL_INTRINSIC) return false;
    for (uint32_t n = 0; n < m->intrinsic_count; ++n)
        if (m->intrinsics[n].id == v->intrinsic)
            return xr_lir_display_intrinsic_valid(&m->intrinsics[n]);
    return false;
}
XR_FUNC XrLirStatus xr_lir_display_operation(const XrLirModule *m, uint32_t *output) {
    if (!m || !output || m->failure != XR_LIR_OK) return XR_LIR_INVALID_ARGUMENT;
    for (uint32_t n = 0; n < m->intrinsic_count; ++n)
        if (xr_lir_display_intrinsic_valid(&m->intrinsics[n])) {
            *output = m->intrinsics[n].id;
            return XR_LIR_OK;
        }
    return XR_LIR_UNSUPPORTED;
}
XR_FUNC XrLirStatus xr_lir_display_catalog_install(XrLirModule *m, bool slices, bool arrays) {
    return lir_library_catalog(m, (slices ? LIR_LIBRARY_SLICE : 0) | (arrays ? LIR_LIBRARY_ARRAY : 0) |
        LIR_LIBRARY_DISPLAY);
}
XR_FUNC XrLirStatus xr_lir_pod_type(const XrLirModule *m, XrLirType type, XrPodType *output) {
    XrLirTypeView shape = {0};
    XrLirTypeLayout layout = {0};
    if (!output || type < XR_LIR_TYPE_COUNT || xr_lir_type_view(m, type, &shape) != XR_LIR_OK ||
        xr_lir_type_layout(m, type, &layout) != XR_LIR_OK || layout.managed || layout.size > UINT32_MAX ||
        (shape.kind != XR_LIR_TYPE_FIXED_ARRAY && shape.kind != XR_LIR_TYPE_NULLABLE) ||
        xr_lir_inline_aggregate_type(m, type))
        return XR_LIR_UNSUPPORTED;
    uint32_t element = shape.kind == XR_LIR_TYPE_FIXED_ARRAY ? (uint32_t)lir_pod_scalar(shape.element) :
        shape.element >= XR_LIR_TYPE_COUNT ? XR_POD_SCALAR_COUNT + shape.element - XR_LIR_TYPE_COUNT :
        (uint32_t)lir_pod_scalar(shape.element);
    *output = (XrPodType){shape.kind == XR_LIR_TYPE_FIXED_ARRAY ? XR_POD_FIXED_INT : XR_POD_NULLABLE,
        shape.count, element, {(uint32_t)layout.size, layout.alignment, layout.scalar_count}};
    return XR_LIR_OK;
}
