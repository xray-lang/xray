/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_lent_execute.inc.c - Inline values that are changed through a reference
 */
static XrtManagedStatus rbc_value_inline_pack(const XrRbcModule *, XrRbcStack *, RbcValueActivation *,
    uint32_t value, uint32_t type, uint8_t *bytes);
static XrtManagedStatus rbc_value_inline_extract(const XrRbcModule *, XrRbcStack *, RbcValueActivation *,
    uint32_t value, uint32_t type, const uint8_t *bytes);
/* Where the lent value is. A home keeps its address until its activation
 * leaves, and a module slot keeps its address for the whole execution. */
static XrtManagedStatus rbc_value_lent_place(XrRbcStack *stack, RbcValueActivation *activation,
    uint32_t reference, uint8_t **address) {
    *address = rbc_value_bytes(activation, reference);
    if (XR_LIKELY(*address != NULL)) return XRT_MANAGED_OK;
    RbcValueOrigin origin = rbc_value_origin(activation, reference);
    const XrLirHomeBinding *binding = origin.activation ? rbc_value_binding(origin.activation->code, origin.value) : NULL;
    if (!binding || !binding->inline_value || binding->kind != XR_LIR_HOME_BINDING_STATE_BORROW) return XRT_MANAGED_ARGUMENT;
    XrRbcRegister *reached = rbc_value_register(stack, origin.activation, binding->source);
    const XrtModuleAccess *state = reached ? reached->state_ref : NULL;
    if (!state || state->type != binding->type || !state->is_mutable || !state->payload) return XRT_MANAGED_ARGUMENT;
    if (!xrt_module_reference_ready(state->reference)) return XRT_MANAGED_UNINITIALIZED;
    *address = state->payload;
    return XRT_MANAGED_OK;
}
/* Puts INCOMING into the place at ADDRESS and retires what the place held. That
 * can run cleanups that read or fill the place, so it has its new value by then. */
static void rbc_value_lent_replace(const XrtValuePlan *plan, uint8_t *address, uint8_t *incoming, size_t size) {
    for (size_t at = 0; at < size;) {
        uint8_t held[64];
        const size_t count = size - at < sizeof(held) ? size - at : sizeof(held);
        memcpy(held, address + at, count);
        memcpy(address + at, incoming + at, count);
        memcpy(incoming + at, held, count);
        at += count;
    }
    xrt_value_drop(plan, incoming);
}
/* Fills a place of an image type with a copy of value, or with value itself
 * when nothing else will read it. */
static XrtManagedStatus rbc_value_lent_store(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, uint32_t value, bool give, uint32_t type, uint8_t *address) {
    const XrtValueImageType *row = &activation->image->types[type - 1];
    if (xrt_value_image_type_owner_free(row)) return rbc_value_inline_pack(module, stack, activation, value, type, address);
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus status = rbc_value_image_plan(module, stack, type, &plan);
    if (status != XRT_MANAGED_OK) return status;
    if (give) {
        const XrLirValueHome *home = rbc_value_home(activation->code, value);
        if (!activation->payload || home->size != row->size) return XRT_MANAGED_ARGUMENT;
        rbc_value_lent_replace(plan, address, activation->payload + home->offset, row->size);
        return XRT_MANAGED_OK;
    }
    if (row->size > activation->snapshot_capacity) return XRT_MANAGED_ARGUMENT;
    const uint8_t *from = NULL;
    const XrtStringBacking *string = NULL;
    if (row->kind == XRT_VALUE_STRING) {
        status = rbc_value_string_borrow(activation, value, &string);
        from = (const uint8_t *)&string;
    } else {
        RbcValuePayload payload;
        status = rbc_value_payload(module, stack, rbc_value_origin(activation, value), &payload);
        if (status == XRT_MANAGED_OK && (payload.lanes || payload.size != row->size)) status = XRT_MANAGED_ARGUMENT;
        if (status == XRT_MANAGED_OK) from = payload.address;
    }
    /* The value may be reached through what the place holds. */
    if (status == XRT_MANAGED_OK) status = xrt_value_zero(plan, activation->snapshots);
    if (status == XRT_MANAGED_OK) status = xrt_value_copy_empty(plan, from, activation->snapshots);
    if (status != XRT_MANAGED_OK) return status;
    rbc_value_lent_replace(plan, address, activation->snapshots, row->size);
    return XRT_MANAGED_OK;
}
static XrtManagedStatus rbc_value_lent_load(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, uint32_t value, bool take, uint32_t type, uint8_t *address) {
    const XrtValueImageType *row = &activation->image->types[type - 1];
    if (!take || xrt_value_image_type_owner_free(row))
        return rbc_value_inline_extract(module, stack, activation, value, type, address);
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus status = rbc_value_image_plan(module, stack, type, &plan);
    const XrLirValueHome *home = rbc_value_home(activation->code, value);
    if (status == XRT_MANAGED_OK && (!activation->payload || home->size != row->size)) status = XRT_MANAGED_ARGUMENT;
    if (status != XRT_MANAGED_OK) return status;
    uint8_t *output = activation->payload + home->offset;
    if (output == address) return XRT_MANAGED_OK;
    xrt_value_drop(plan, output);
    return xrt_value_move_empty(plan, address, output);
}
static XrtManagedStatus rbc_value_lent_step(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access) {
    const bool create = access.operation == XR_RBC_VALUE_BINDING_NEW;
    const uint32_t reference = create ? access.result : access.source;
    const uint32_t type = rbc_value_binding(activation->code, reference)->type;
    uint8_t *address = NULL;
    XrtManagedStatus status = rbc_value_lent_place(stack, activation, reference, &address);
    if (status != XRT_MANAGED_OK) return status;
    if (access.operation == XR_RBC_VALUE_BINDING_READ)
        return rbc_value_lent_load(module, stack, activation, access.result, access.index != 0, type, address);
    if (access.operation != XR_RBC_VALUE_BINDING_DROP) return rbc_value_lent_store(module, stack, activation,
        create ? access.source : access.other, access.window != 0, type, address);
    if (xrt_value_image_type_owner_free(&activation->image->types[type - 1])) return XRT_MANAGED_OK;
    const XrtValuePlan *plan = NULL;
    status = rbc_value_image_plan(module, stack, type, &plan);
    if (status == XRT_MANAGED_OK) xrt_value_drop(plan, address);
    return status;
}
static XrtManagedStatus rbc_value_lent_field(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access) {
    const XrtValueImage *image = activation->image;
    const XrtValueImageType *row = &image->types[rbc_value_binding(activation->code, access.source)->type - 1];
    const XrtValueImageSlot field = image->slots[row->first_field + access.index];
    uint8_t *address = NULL;
    XrtManagedStatus status = rbc_value_lent_place(stack, activation, access.source, &address);
    if (status != XRT_MANAGED_OK) return status;
    return access.operation == XR_RBC_VALUE_CLASS_WRITE ?
        rbc_value_lent_store(module, stack, activation, access.other, access.window != 0, field.type, address + field.offset) :
        rbc_value_lent_load(module, stack, activation, access.result, access.operation == XR_RBC_VALUE_CLASS_TAKE,
            field.type, address + field.offset);
}
static XrtManagedStatus rbc_value_lent_item(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, uint32_t source) {
    const XrLirHomeBinding *lent = rbc_value_binding(activation->code, access.source);
    const uint32_t type = lent ? lent->type : rbc_value_home(activation->code, access.source)->type;
    const XrtValueImageType *row = &activation->image->types[type - 1];
    const bool records = row->kind == XRT_VALUE_TUPLE;
    const size_t count = records ? row->field_count : row->count;
    uint8_t *address = NULL;
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (lent) {
        status = rbc_value_lent_place(stack, activation, access.source, &address);
    } else if (records) {
        RbcValuePayload input;
        status = rbc_value_payload(module, stack, rbc_value_origin(activation, access.source), &input);
        if (status == XRT_MANAGED_OK) address = input.address;
    } else address = (uint8_t *)(uintptr_t)rbc_value_register(stack, activation, access.source)->bits;
    if (status != XRT_MANAGED_OK) return status;
    uint64_t index = rbc_value_register(stack, activation, access.other)->bits;
    if (index >= count) xrt_fatal_index(xrt_exec_current(), source, xr_rbc_signed(index), count);
    if (records) {
        const XrtValueImageSlot field = activation->image->slots[row->first_field + (size_t)index];
        if (access.operation == XR_RBC_VALUE_FIXED_GET)
            return rbc_value_inline_extract(module, stack, activation, access.result, field.type, address + field.offset);
        if (lent)
            return rbc_value_lent_store(module, stack, activation, access.window, false, field.type, address + field.offset);
        /* The snapshot borrows from both live inputs. Only the completed
         * replacement acquires owners, including those of unchanged rows. */
        if (row->size > activation->snapshot_capacity) return XRT_MANAGED_ARGUMENT;
        uint8_t *snapshot = activation->snapshots;
        memcpy(snapshot, address, row->size);
        status = rbc_value_inline_pack(module, stack, activation, access.window, field.type, snapshot + field.offset);
        if (status != XRT_MANAGED_OK) return status;
        return rbc_value_inline_replace(module, stack, (RbcValueOrigin){activation, access.result}, snapshot);
    }
    const XrtValueImageType *element = &activation->image->types[row->element - 1];
    address += (size_t)index * element->size;
    if (access.operation == XR_RBC_VALUE_FIXED_GET) {
        uint64_t bits = 0;
        if (!rbc_state_scalar_load(element->kind, address, &bits)) return XRT_MANAGED_ARGUMENT;
        rbc_value_register(stack, activation, access.result)->bits = bits;
        return XRT_MANAGED_OK;
    }
    return rbc_state_scalar_store(element->kind, rbc_value_register(stack, activation, access.window)->bits, address) ?
        XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT;
}
