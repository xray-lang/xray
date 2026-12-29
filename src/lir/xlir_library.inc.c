/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_library.inc.c - One receiving catalog for closed runtime library roles
 */
/* Declared Slice types contribute one State constructor each. A fixed
 * reference additionally supplies the exact array length at a local NEW.
 * Integer windows already have the four shared roles in the static table. */
static uint32_t lir_typed_window_rows(const XrLirModule *m, uint32_t t) {
    const XrLirTypeView shape = m->types[t].shape;
    if (shape.kind == XR_LIR_TYPE_SLICE && !shape.count)
        return shape.element < XR_LIR_TYPE_COUNT ? 1 : 1 + LIR_SLICE_RECORD_LAST - LIR_SLICE_FIXED_STATE;
    return shape.kind == XR_LIR_TYPE_VALUE_REF && xr_lir_internal_fixed_array_type(m, shape.element);
}
typedef struct LirLibraryRows {
    XrLirIntrinsic *entries;
    XrLirType *parameters;
    uint32_t count, next_id;
} LirLibraryRows;
static void lir_typed_windows(const XrLirModule *m, LirLibraryRows *rows) {
    for (uint32_t t = 0; t < m->type_count; ++t) {
        const uint32_t count = lir_typed_window_rows(m, t);
        if (!count) continue;
        const XrLirTypeView shape = m->types[t].shape;
        const bool state = shape.kind == XR_LIR_TYPE_SLICE;
        const XrLirType element = state ? shape.element : m->types[shape.element - XR_LIR_TYPE_COUNT].shape.element;
        const XrLirType slice = state ? XR_LIR_TYPE_COUNT + t : lir_slice_find_type(m, element, false);
        if (!slice) continue;
        for (uint32_t n = 0; n < count; ++n) {
            XrLirSliceIntrinsic role = {.element=element, .operation=XR_LIR_SLICE_OP_NEW};
            if (!n) role.binding_type = state ? XR_LIR_STATE_REF : XR_LIR_TYPE_COUNT + t;
            else role.operation = XR_LIR_SLICE_OP_REBORROW + n - 1;
            XrLirType result;
            uint32_t arity = lir_slice_signature(role, slice, rows->parameters, &result);
            rows->entries[rows->count++] = (XrLirIntrinsic){rows->next_id++, rows->parameters, arity,
                result, true, state ? LIR_SLICE_FIXED_STATE + n : LIR_SLICE_FIXED_REF};
            rows->parameters += 4;
        }
    }
}
static XrLirStatus lir_library_rows(XrLirModule *m, uint32_t flags, size_t fixed, LirLibraryRows *output) {
    enum { first_id = LIR_SLICE_ID_BASE + LIR_SLICE_ENCODING_END };
    uint64_t rows = 0;
    for (uint32_t t = 0; t < m->type_count; ++t) {
        const XrLirType type = XR_LIR_TYPE_COUNT + t;
        if ((flags & LIR_LIBRARY_MAP) && (xr_lir_hash_table_type(m, type) || xr_lir_hash_ref_payload(m, type)))
            rows += LIR_HASH_TYPE_ROWS;
        if (flags & LIR_LIBRARY_SLICE) rows += lir_typed_window_rows(m, t);
    }
    if (!rows && !(flags & LIR_LIBRARY_MAP)) return XR_LIR_OK;
    const size_t row = sizeof(*output->entries) + 4 * sizeof(*output->parameters);
    if (rows > UINT32_MAX - first_id || rows > SIZE_MAX / row - fixed) return lir_fail(m, XR_LIR_UNSUPPORTED);
    output->entries = xr_malloc((fixed + (size_t)rows) * row);
    if (!output->entries) return lir_fail(m, XR_LIR_OUT_OF_MEMORY);
    output->parameters = (XrLirType *)(output->entries + fixed + (size_t)rows);
    output->next_id = first_id;
    if (flags & LIR_LIBRARY_SLICE) lir_typed_windows(m, output);
    return XR_LIR_OK;
}
static XrLirStatus lir_library_catalog(XrLirModule *m, uint32_t flags) {
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK) return status;
    enum { string_count = sizeof(lir_string_signatures) / sizeof(*lir_string_signatures), library_id_base = 512,
        mutable_count = LIR_MUTABLE_SLICE_COUNT + LIR_SLICE_ENCODING_END - LIR_PART_SLICE_BASE };
    XrLirIntrinsic local[string_count + 6 + LIR_SLICE_CATALOG_COUNT + mutable_count] = {{0}};
    LirLibraryRows rows = {.entries=local};
    status = lir_library_rows(m, flags, sizeof(local) / sizeof(*local) + LIR_MAP_CATALOG_COUNT, &rows);
    if (status != XR_LIR_OK) return status;
    XrLirIntrinsic *entries = rows.entries;
    uint32_t count = rows.count;
    XrLirType slice_parameters[LIR_SLICE_CATALOG_COUNT][4] = {{0}};
    XrLirType mutable_parameters[mutable_count][4] = {{0}};
    XrLirType buffer_parameters[3] = {0, 0, XR_LIR_I64};
    if (flags & LIR_LIBRARY_SLICE) {
        uint32_t added = 0;
        for (uint32_t family = 0; family < LIR_READONLY_WINDOW_COUNT; ++family) {
            XrLirType element = lir_readonly_windows[family].element, slice = 0;
            if (xr_lir_unsigned_window_element(element) && element != XR_LIR_U8 && !lir_slice_find_type(m, element, false))
                continue;
            status = xr_lir_slice_type(m, element, &slice);
            if (status != XR_LIR_OK) { if (entries != local) xr_free(entries); return status; }
            for (uint32_t role = 1; role < XR_LIR_SLICE_OP_CLEANUP; ++role) {
                uint32_t encoded = family * LIR_SLICE_ROLE_STRIDE + role;
                XrLirSliceIntrinsic shape;
                if (!lir_slice_decode(LIR_SLICE_OPERATION_BASE + encoded, &shape)) continue;
                XR_CHECK(added < LIR_SLICE_CATALOG_COUNT, "the closed readonly catalog has bounded exact roles");
                XrLirType result;
                uint32_t arity = lir_slice_signature(shape, slice, slice_parameters[added], &result);
                entries[count++] = (XrLirIntrinsic){LIR_SLICE_ID_BASE + encoded,
                    slice_parameters[added++], arity, result, true, LIR_SLICE_OPERATION_BASE + encoded};
            }
        }
        XrLirType slice = XR_LIR_TYPE_INVALID;
        status = xr_lir_slice_type(m, XR_LIR_U8, &slice);
        if (status != XR_LIR_OK) { if (entries != local) xr_free(entries); return status; }
        XR_CHECK(added + 3 <= LIR_SLICE_CATALOG_COUNT, "String roots fit within the Slice catalog");
        slice_parameters[added][0] = XR_LIR_STRING_CELL;
        entries[count++] = (XrLirIntrinsic){LIR_SLICE_ID_BASE + LIR_SLICE_STRING_BYTES,
            slice_parameters[added++], 1, slice, true, LIR_SLICE_OPERATION_BASE + LIR_SLICE_STRING_BYTES};
        slice_parameters[added][0] = XR_LIR_STRING;
        entries[count++] = (XrLirIntrinsic){LIR_SLICE_ID_BASE + LIR_SLICE_STRING_VALUE_BYTES,
            slice_parameters[added++], 1, slice, true, LIR_SLICE_OPERATION_BASE + LIR_SLICE_STRING_VALUE_BYTES};
        slice_parameters[added][0] = XR_LIR_STATE_REF;
        entries[count++] = (XrLirIntrinsic){LIR_SLICE_ID_BASE + LIR_SLICE_STATE_STRING_BYTES,
            slice_parameters[added], 1, slice, true, LIR_SLICE_OPERATION_BASE + LIR_SLICE_STATE_STRING_BYTES};
        for (uint32_t n = 0; n < mutable_count; ++n) {
            uint32_t encoded = n < LIR_MUTABLE_SLICE_COUNT ? LIR_MUTABLE_SLICE_BASE + n :
                LIR_PART_SLICE_BASE + n - LIR_MUTABLE_SLICE_COUNT;
            XrLirSliceIntrinsic shape;
            bool decoded = lir_slice_decode(LIR_SLICE_OPERATION_BASE + encoded, &shape);
            XR_CHECK(decoded, "exact mutable window role");
            XrLirType mutable = lir_slice_find_type(m, shape.element, true);
            if (!mutable) continue;
            XrLirType result;
            uint32_t arity = lir_slice_signature(shape, mutable, mutable_parameters[n], &result);
            entries[count++] = (XrLirIntrinsic){LIR_SLICE_ID_BASE + encoded,
                mutable_parameters[n], arity, result, true, LIR_SLICE_OPERATION_BASE + encoded};
        }
        for (uint32_t t = 0; t < m->type_count; ++t) {
            XrLirType type = XR_LIR_TYPE_COUNT + t;
            uint32_t storage = xr_lir_class_storage(m, type);
            if (storage == XR_NATIVE_DECLARATION_BUFFER_STORAGE) buffer_parameters[0] = type;
            if (storage == XR_NATIVE_DECLARATION_BUFFER_MUT_PTR) buffer_parameters[1] = type;
        }
        if (buffer_parameters[0])
            entries[count++] = (XrLirIntrinsic){LIR_SLICE_ID_BASE + LIR_BUFFER_SLICE,
                buffer_parameters, 1, slice, true, LIR_SLICE_OPERATION_BASE + LIR_BUFFER_SLICE};
        XrLirType mutable_bytes = lir_slice_find_type(m, XR_LIR_U8, true);
        if (mutable_bytes && buffer_parameters[0] && buffer_parameters[1])
            entries[count++] = (XrLirIntrinsic){LIR_SLICE_ID_BASE + LIR_BUFFER_MUT_SLICE,
                buffer_parameters, 3, mutable_bytes, true, LIR_SLICE_OPERATION_BASE + LIR_BUFFER_MUT_SLICE};
    }
    XrLirType bytes = XR_LIR_TYPE_INVALID;
    if (flags & LIR_LIBRARY_LOSSY_UTF8) {
        status = xr_lir_slice_type(m, XR_LIR_U8, &bytes);
        if (status != XR_LIR_OK) { if (entries != local) xr_free(entries); return status; }
        entries[count++] = (XrLirIntrinsic){LIR_SLICE_ID_BASE + LIR_SLICE_LOSSY_UTF8,
            &bytes, 1, XR_LIR_STRING, true, LIR_SLICE_OPERATION_BASE + LIR_SLICE_LOSSY_UTF8};
    }
    if (flags & LIR_LIBRARY_DISPLAY)
        entries[count++] = (XrLirIntrinsic){library_id_base,
            NULL, 0, XR_LIR_STRING, true, XR_LIR_INTRINSIC_DISPLAY};
    for (uint32_t n = 0; (flags & LIR_LIBRARY_STRING) && n < string_count; ++n) {
        const LirStringSignature *shape = &lir_string_signatures[n];
        entries[count++] = (XrLirIntrinsic){library_id_base + 1 + n,
            shape->parameters, shape->count, shape->result, true, XR_LIR_STRING_OP_APPEND_OWNED + n};
    }
    static const XrLirType range_parameters[] = {XR_LIR_I64, XR_LIR_I64, XR_LIR_I64};
    if (flags & LIR_LIBRARY_RANGE) {
        entries[count++] = (XrLirIntrinsic){library_id_base + 1 + string_count,
            range_parameters, 3, XR_LIR_UNIT, true, XR_LIR_RANGE_OP_CHECK};
        entries[count++] = (XrLirIntrinsic){library_id_base + 2 + string_count,
            range_parameters, 2, XR_LIR_UNIT, true, XR_LIR_RANGE_OP_INDEX};
    }
    if (flags & LIR_LIBRARY_MAP) {
        for (uint32_t n = 0; n < LIR_MAP_CATALOG_COUNT; ++n) {
            const LirMapSignature *shape = &lir_map_signatures[n];
            XrLirType result = shape->result;
            if (shape->operation == XR_LIR_MAP_OP_GET) {
                status = xr_lir_nullable_type(m, shape->result, &result);
                if (status != XR_LIR_OK) { xr_free(entries); return status; }
            }
            entries[count++] = (XrLirIntrinsic){library_id_base + 3 + string_count + n, shape->parameters,
                shape->count, result, true, (uint32_t)shape->operation};
        }
        uint32_t id = rows.next_id;
        XrLirType *hash_parameters = rows.parameters;
        for (uint32_t t = 0; t < m->type_count; ++t) {
            const XrLirType type = XR_LIR_TYPE_COUNT + t;
            const bool table = xr_lir_hash_table_type(m, type);
            if (!table && !xr_lir_hash_ref_payload(m, type)) continue;
            for (uint32_t n = 0; n < LIR_HASH_TYPE_ROWS; ++n, ++id) {
                const XrLirMapOperation operation = (XrLirMapOperation)(XR_LIR_MAP_OP_NEW + n);
                LirMapSignature shape;
                if (table == xr_lir_map_changes(operation) ||
                    !lir_hash_signature(m, operation, type, &shape)) continue;
                memcpy(hash_parameters, shape.parameters, sizeof(shape.parameters));
                entries[count++] = (XrLirIntrinsic){id, hash_parameters, shape.count, shape.result, true, (uint32_t)operation};
                hash_parameters += LIR_HASH_PARAMETERS;
            }
        }
    }
    XrLirRegistry registry = {entries, count};
    status = flags & (LIR_LIBRARY_ARRAY | LIR_LIBRARY_SLICE) ? lir_array_catalog(m, &registry) :
        xr_lir_set_registry(m, &registry);
    if (entries != local) xr_free(entries);
    return status == XR_LIR_OK ? status : lir_fail(m, status);
}
