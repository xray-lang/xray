/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_lent_admission.inc.c - Inline values that are changed through a reference
 *
 * KEY CONCEPT:
 *   A record, tuple, sum, Nullable, fixed array or narrow scalar that a
 *   function lends has one place with its natural bytes: a home of the lender
 *   or a module slot. Every function that receives it reads and changes that
 *   place, so no value is copied in and out.
 */
static bool rbc_value_operands_sealed(const XrRbcModule *module, const XrRbcValueCode *code, const XrRbcFunction *function) {
    const XrRbcCodeOwner *owner = xr_rbc_module_code_owner(module);
    size_t ordinal = (size_t)(function - module->functions);
    return owner && ordinal < owner->function_count && owner->value_homes && owner->value_codes &&
        owner->value_homes[ordinal] == code->homes && owner->value_codes[ordinal] == code &&
        owner->values == xr_rbc_module_value_image(module);
}
/* The place in the lender's own payload, and what retires its owners there. */
static bool rbc_value_lent_home_valid(const XrRbcValueCode *code, const XrLirHomeBinding *binding,
    const XrtValueImage *image) {
    const XrtValueImageType *type = &image->types[binding->type - 1];
    const XrtManagedFrameSpec *frame = &code->homes->frame;
    if (binding->parameter || binding->source || !type->alignment || binding->offset % type->alignment ||
        binding->offset > frame->payload_size || type->size > frame->payload_size - binding->offset) return false;
    if (type->dynamic_owners) {
        if (binding->first_owner != SIZE_MAX || !frame->value_homes || !code->homes->value_home_types) return false;
        for (size_t n = 0; n < frame->value_home_count; ++n)
            if (frame->value_homes[n].offset == binding->offset && frame->value_homes[n].size == type->size &&
                code->homes->value_home_types[n] == binding->type) return true;
        return false;
    }
    if (!type->owned_count) return binding->first_owner == SIZE_MAX;
    if (binding->first_owner >= frame->slot_count || type->owned_count > frame->slot_count - binding->first_owner ||
        !frame->owned_offsets || !image->owned_offsets || type->first_owned > image->owned_count ||
        type->owned_count > image->owned_count - type->first_owned) return false;
    for (uint32_t leaf = 0; leaf < type->owned_count; ++leaf)
        if (frame->owned_offsets[binding->first_owner + leaf] !=
            binding->offset + image->owned_offsets[type->first_owned + leaf]) return false;
    return true;
}
static bool rbc_value_lent_valid(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, uint32_t value) {
    const XrLirHomeBinding *binding = rbc_value_binding(code, value);
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    if (!binding || !binding->inline_value || !rbc_value_operands_sealed(module, code, function) || !image->types ||
        binding->type > image->type_count || code->locations[value].kind != XR_RBC_VALUE_NOWHERE) return false;
    if (binding->kind == XR_LIR_HOME_BINDING_LOCAL) return rbc_value_lent_home_valid(code, binding, image);
    if (binding->offset != SIZE_MAX || binding->first_owner != SIZE_MAX) return false;
    if (binding->kind == XR_LIR_HOME_BINDING_PARAMETER)
        return binding->parameter && binding->parameter <= code->parameter_count &&
            code->parameters[binding->parameter - 1] == value;
    return binding->kind == XR_LIR_HOME_BINDING_STATE_BORROW && binding->source != value &&
        rbc_value_scalar(code, function, binding->source, XR_RBC_STATE_REF);
}
static bool rbc_value_lent_row(const XrRbcModule *module, const XrRbcValueCode *code, const XrRbcFunction *function,
    uint32_t value, const XrtValueImageType **row) {
    if (!rbc_value_lent_valid(module, code, function, value)) return false;
    *row = &xr_rbc_module_value_image(module)->types[rbc_value_binding(code, value)->type - 1];
    return true;
}
/* A value that owns something in this frame, and no other value reads it. */
static bool rbc_value_lent_gift(const XrRbcValueCode *code, uint32_t value) {
    const XrLirValueHome *home = rbc_value_home(code, value);
    return home && !home->parameter && !home->borrow_source && !home->literal_borrow && !home->landing &&
        code->locations[value].kind == XR_RBC_VALUE_NOWHERE && home->offset != SIZE_MAX &&
        (home->owner_count || home->value_home);
}
static bool rbc_value_lent_access_valid(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, XrRbcValueAccess a) {
    const bool create = a.operation == XR_RBC_VALUE_BINDING_NEW, read = a.operation == XR_RBC_VALUE_BINDING_READ;
    const uint32_t place = create ? a.result : a.source;
    const XrLirHomeBinding *binding = rbc_value_binding(code, place);
    if (!rbc_value_lent_valid(module, code, function, place)) return false;
    const bool local = binding->kind == XR_LIR_HOME_BINDING_LOCAL;
    if (a.operation == XR_RBC_VALUE_BINDING_DROP) return local && !a.index && !a.window && !a.result && !a.other;
    if (read) {
        if (a.other || a.window || !rbc_value_inline_operand(module, code, function, a.result, binding->type, true)) return false;
        if (!a.index) return true;
        /* A take ends the loan and leaves the place empty. */
        if (!local || !code->homes->events || a.index > code->homes->event_count) return false;
        const XrLirHomeEvent *event = &code->homes->events[a.index - 1];
        return event->kind == XR_LIR_OWNERSHIP_BINDING_READ && event->source == place && event->target == a.result &&
            event->transfer_mode == XR_LIR_OWNERSHIP_TRANSFER_MOVE;
    }
    const uint32_t value = create ? a.source : a.other;
    return (create ? local && !a.other : !a.result) && !a.index && a.window <= rbc_value_lent_gift(code, value) &&
        rbc_value_inline_operand(module, code, function, value, binding->type, false);
}
static bool rbc_value_lent_field_valid(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, XrRbcValueAccess a) {
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    const XrtValueImageType *row;
    if (!rbc_value_lent_row(module, code, function, a.source, &row) || row->kind != XRT_VALUE_RECORD ||
        a.index >= row->field_count || !image->slots || row->first_field > image->slot_count ||
        row->field_count > image->slot_count - row->first_field) return false;
    const XrtValueImageSlot *field = &image->slots[row->first_field + a.index];
    if (!field->type || field->type > image->type_count) return false;
    const XrtValueImageType *type = &image->types[field->type - 1];
    if (field->offset > row->size || type->size > row->size - field->offset) return false;
    if (a.operation == XR_RBC_VALUE_CLASS_WRITE)
        return !a.result && a.window <= rbc_value_lent_gift(code, a.other) && (type->kind == XRT_VALUE_STRING ?
            rbc_value_string_borrow_operand(module, code, a.other) :
            rbc_value_inline_operand(module, code, function, a.other, field->type, false));
    return !a.other && (a.operation != XR_RBC_VALUE_CLASS_TAKE || !xrt_value_image_type_owner_free(type)) &&
        rbc_value_inline_operand(module, code, function, a.result, field->type, true);
}
/* A dynamic index must reach the same record plan at every position. The
 * common image stores the exact tuple of fields, including owner offsets. */
static bool rbc_value_record_items(const XrtValueImage *image, const XrtValueImageType *row, uint32_t *item) {
    if (!row->field_count || row->field_count > UINT16_MAX || !image->slots ||
        row->first_field > image->slot_count || row->field_count > image->slot_count - row->first_field) return false;
    const XrtValueImageSlot *fields = image->slots + row->first_field;
    *item = fields[0].type;
    if (!*item || *item > image->type_count) return false;
    const XrtValueImageType *element = &image->types[*item - 1];
    if (element->kind != XRT_VALUE_RECORD || element->size > SIZE_MAX / row->field_count ||
        row->size != row->field_count * element->size || row->alignment != element->alignment) return false;
    for (uint32_t i = 0; i < row->field_count; ++i)
        if (fields[i].type != *item || fields[i].offset != i * element->size) return false;
    return true;
}
static bool rbc_value_lent_item_valid(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, XrRbcValueAccess a) {
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    const XrtValueImageType *row;
    const XrLirValueHome *part = rbc_value_home(code, a.source);
    const bool read = a.operation == XR_RBC_VALUE_FIXED_GET;
    if (a.first || a.count || a.index || !rbc_value_scalar(code, function, a.other, XR_RBC_BITS)) return false;
    const bool lent = rbc_value_binding(code, a.source) != NULL;
    if (lent) {
        if (!rbc_value_lent_row(module, code, function, a.source, &row)) return false;
    } else {
        if (!rbc_value_inline(module, code, a.source, false)) return false;
        row = &image->types[part->type - 1];
    }
    if (row->kind == XRT_VALUE_TUPLE) {
        uint32_t item;
        if (!rbc_value_operands_sealed(module, code, function) || !rbc_value_record_items(image, row, &item)) return false;
        if (read) return !a.window && rbc_value_exact_home(module, code, a.result, item, true);
        return rbc_value_exact_home(module, code, a.window, item, false) &&
            (lent ? !a.result : a.result != a.source && rbc_value_exact_home(module, code, a.result, part->type, true));
    }
    if ((!lent && (!read || !part->borrow_source)) || row->kind != XRT_VALUE_FIXED_INT ||
        !row->element || row->element > image->type_count || !row->count ||
        row->size / row->count != image->types[row->element - 1].size) return false;
    return read ? !a.window && rbc_value_scalar(code, function, a.result, XR_RBC_BITS) :
        !a.result && rbc_value_scalar(code, function, a.window, XR_RBC_BITS);
}
