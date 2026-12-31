/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_part_admission.inc.c - Parts of values read where they lie
 *
 * KEY CONCEPT:
 *   A part is the address of a field, an element, the payload of an optional
 *   or what a reference names. A field that is one Header and never changes is
 *   that Header instead. Its register or word owns nothing, and only sealed
 *   code forms one, because the compiler alone proves that the value around
 *   the part neither moves nor changes before the last look at it.
 */
/* The row that the fields of VALUE are in, or NULL. */
static const XrtValueImageType *rbc_value_field_row(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, uint32_t value) {
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    const XrtValueImageType *row = NULL;
    if (rbc_value_binding(code, value)) return rbc_value_lent_row(module, code, function, value, &row) ? row : NULL;
    if (!rbc_value_inline(module, code, value, false)) return NULL;
    const uint32_t type = rbc_value_home(code, value)->type;
    row = &image->types[type - 1];
    if (row->kind != XRT_VALUE_CLASS) return row;
    return !row->class_storage && row->element && xrt_value_image_dependency(image, type - 1, row->element) ?
        &image->types[row->element - 1] : NULL;
}
static bool rbc_value_part_valid(const XrRbcModule *module, const XrRbcValueCode *code, const XrRbcFunction *function,
    XrRbcValueAccess a) {
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    const XrLirValueHome *part = rbc_value_home(code, a.result);
    if (a.first || a.count || a.window || !image || !image->types || !part ||
        !rbc_value_operands_sealed(module, code, function) ||
        !(rbc_value_field_borrow(module, code, function, a.result, a.source, part->type) ||
            (a.operation == XR_RBC_VALUE_PART_FIELD && part->borrow_source == a.source &&
                rbc_value_header_lent(image, code, a.result)))) return false;
    if (a.operation == XR_RBC_VALUE_PART_FIELD) {
        const XrtValueImageType *row = rbc_value_field_row(module, code, function, a.source);
        if (!row || a.other || (!xrt_value_kind_has_fields(row->kind) && row->kind != XRT_VALUE_SUM) ||
            a.index >= row->field_count || !image->slots || row->first_field > image->slot_count ||
            row->field_count > image->slot_count - row->first_field) return false;
        const XrtValueImageSlot *field = &image->slots[row->first_field + a.index];
        return field->type == part->type && field->offset <= row->size && part->size <= row->size - field->offset;
    }
    if (a.index) return false;
    if (a.operation == XR_RBC_VALUE_PART_ITEM) {
        const XrLirValueHome *array = rbc_value_home(code, a.source);
        return rbc_value_kind(module, code, a.source) == XRT_VALUE_ARRAY_INLINE &&
            rbc_value_array(module, code, a.source, false) && array->type && array->type <= image->type_count &&
            image->types[array->type - 1].element == part->type && rbc_value_scalar(code, function, a.other, XR_RBC_BITS);
    }
    if (a.other) return false;
    if (rbc_value_binding(code, a.source)) {
        const XrtValueImageType *row;
        return rbc_value_lent_row(module, code, function, a.source, &row) &&
            rbc_value_binding(code, a.source)->type == part->type;
    }
    if (rbc_value_scalar(code, function, a.source, XR_RBC_STATE_REF)) return true;
    if (!rbc_value_inline(module, code, a.source, false)) return false;
    const XrtValueImageType *optional = &image->types[rbc_value_home(code, a.source)->type - 1];
    return optional->kind == XRT_VALUE_NULLABLE && optional->nullable_element == part->type &&
        optional->nullable_tag < optional->size && optional->nullable_payload <= optional->size &&
        part->size <= optional->size - optional->nullable_payload;
}
