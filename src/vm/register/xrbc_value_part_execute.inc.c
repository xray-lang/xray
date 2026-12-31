/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_part_execute.inc.c - Parts of values read where they lie
 */
static XR_AINLINE XrtManagedStatus rbc_value_part_publish(XrRbcStack *stack, RbcValueActivation *activation,
    uint32_t part, XrtManagedStatus status, const void *address) {
    if (XR_UNLIKELY(status != XRT_MANAGED_OK)) return status;
    const XrRbcValuePlace *at = &activation->places[part];
    if (at->kind == XR_RBC_PLACE_FRAME) memcpy(activation->payload + at->at, address, sizeof(XrtManagedHeader *));
    else rbc_value_register(stack, activation, part)->bits = (uint64_t)(uintptr_t)address;
    return XRT_MANAGED_OK;
}
static XrtManagedStatus rbc_value_part_field(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access) {
    const XrtValueImage *image = activation->image;
    const XrLirHomeBinding *lent = rbc_value_binding(activation->code, access.source);
    const uint32_t type = lent ? lent->type : rbc_value_home(activation->code, access.source)->type;
    const XrtValueImageType *row = &image->types[type - 1];
    const void *address = NULL;
    XrtManagedStatus status;
    if (row->kind == XRT_VALUE_CLASS && !lent) {
        status = rbc_value_class_field(module, stack, activation, access.source, access.index, &address);
    } else if (row->kind == XRT_VALUE_SUM) {
        status = rbc_value_sum_field(module, stack, activation, access.source, access.index, &address);
    } else {
        uint8_t *whole = NULL;
        RbcValuePayload payload;
        if (lent) status = rbc_value_lent_place(stack, activation, access.source, &whole);
        else {
            status = rbc_value_payload(module, stack, rbc_value_origin(activation, access.source), &payload);
            if (status == XRT_MANAGED_OK) whole = payload.address;
        }
        if (status == XRT_MANAGED_OK) address = whole + image->slots[row->first_field + access.index].offset;
    }
    return rbc_value_part_publish(stack, activation, access.result, status, address);
}
static XrtManagedStatus rbc_value_part_item(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, uint32_t source) {
    const XrtManagedHeader *owner = NULL;
    XrtManagedStatus status = rbc_value_array_borrow(stack, activation, access.source, &owner);
    if (status == XRT_MANAGED_OK) status = rbc_value_plan_set(module, stack);
    XrtBoundInlineArray binding = {0};
    if (status == XRT_MANAGED_OK)
        status = rbc_value_inline_array_plan(stack, rbc_value_home(activation->code, access.source)->type, &binding);
    if (status != XRT_MANAGED_OK) return status;
    const XrtArrayBacking *array = (const XrtArrayBacking *)owner;
    const int64_t at = xr_rbc_signed(rbc_value_register(stack, activation, access.other)->bits);
    const void *item = NULL;
    status = xrt_array_backing_inline_at(array, binding.element, at, &item);
    if (status == XRT_MANAGED_BOUNDS) xrt_fatal_index(xrt_exec_current(), source, at, array->length);
    return rbc_value_part_publish(stack, activation, access.result, status, item);
}
static XrtManagedStatus rbc_value_part_whole(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, uint32_t source) {
    if (rbc_value_binding(activation->code, access.source)) {
        uint8_t *whole = NULL;
        const XrtManagedStatus lent = rbc_value_lent_place(stack, activation, access.source, &whole);
        return rbc_value_part_publish(stack, activation, access.result, lent, whole);
    }
    const XrLirValueHome *optional = rbc_value_home(activation->code, access.source);
    if (!optional || !optional->type) {
        const XrtModuleAccess *state = rbc_value_register(stack, activation, access.source)->state_ref;
        if (!state || state->type != rbc_value_home(activation->code, access.result)->type) return XRT_MANAGED_ARGUMENT;
        if (!xrt_module_reference_ready(state->reference)) return XRT_MANAGED_UNINITIALIZED;
        const void *stored = NULL;
        const XrtManagedStatus borrowed = xrt_module_borrow(state->reference, &stored);
        return rbc_value_part_publish(stack, activation, access.result, borrowed, stored);
    }
    RbcValuePayload input;
    XrtManagedStatus status = rbc_value_payload(module, stack, rbc_value_origin(activation, access.source), &input);
    if (status != XRT_MANAGED_OK) return status;
    const XrtValueImageType *type = &activation->image->types[optional->type - 1];
    if (input.address[type->nullable_tag] > 1) return XRT_MANAGED_ARGUMENT;
    if (!input.address[type->nullable_tag]) xrt_fatal_null_unwrap(xrt_exec_current(), source);
    return rbc_value_part_publish(stack, activation, access.result, status, input.address + type->nullable_payload);
}
