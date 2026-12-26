/* Copyright (c) 2026 Xinglei Xu. MIT License. */
XR_FUNC bool xr_lir_range_intrinsic_valid(const XrLirIntrinsic *entry) {
    if (!entry || (entry->operation != XR_LIR_RANGE_OP_CHECK && entry->operation != XR_LIR_RANGE_OP_INDEX) ||
        !entry->scalar_sync || entry->result != XR_LIR_UNIT || !entry->parameters ||
        entry->parameter_count != (entry->operation == XR_LIR_RANGE_OP_CHECK ? 3u : 2u)) return false;
    for (uint32_t p = 0; p < entry->parameter_count; ++p)
        if (entry->parameters[p] != XR_LIR_I64) return false;
    return true;
}
XR_FUNC bool xr_lir_range_point(const XrLirModule *m, const XrLirInstructionView *v) {
    if (!m || !v || v->op != XR_LIR_CALL_INTRINSIC) return false;
    for (uint32_t n = 0; n < m->intrinsic_count; ++n)
        if (m->intrinsics[n].id == v->intrinsic)
            return xr_lir_range_intrinsic_valid(&m->intrinsics[n]);
    return false;
}
XR_FUNC XrLirStatus xr_lir_range_operation(const XrLirModule *m, uint32_t operation, uint32_t *output) {
    if (!m || !output || m->failure != XR_LIR_OK) return XR_LIR_INVALID_ARGUMENT;
    for (uint32_t n = 0; n < m->intrinsic_count; ++n)
        if (xr_lir_range_intrinsic_valid(&m->intrinsics[n]) && m->intrinsics[n].operation == operation) {
            *output = m->intrinsics[n].id;
            return XR_LIR_OK;
        }
    return XR_LIR_UNSUPPORTED;
}
XR_FUNC XrLirStatus xr_lir_range_catalog_install(XrLirModule *m, bool slices,
    bool arrays, bool display, bool strings) {
    return lir_library_catalog(m, (slices ? LIR_LIBRARY_SLICE : 0) | (arrays ? LIR_LIBRARY_ARRAY : 0) |
        (display ? LIR_LIBRARY_DISPLAY : 0) | (strings ? LIR_LIBRARY_STRING : 0) | LIR_LIBRARY_RANGE);
}
