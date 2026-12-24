/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_hash_execute.inc.c - Maps and Sets of a constructed type
 *
 * KEY CONCEPT:
 *   A key travels as one word. A value travels as the address of its bytes,
 *   which the activation stages in its snapshot area. The table reads both and
 *   takes owners of its own.
 */
typedef struct RbcHashType {
    const XrRbcModule *module;
    XrRbcStack *stack;
    uint32_t type;
} RbcHashType;
static XrtManagedStatus rbc_hash_ops(void *context, XrtManagedOps **ops) {
    const RbcHashType *call = context;
    XrtManagedStatus status = rbc_value_plan_set(call->module, call->stack);
    if (status != XRT_MANAGED_OK) return status;
    return call->stack->layout ? xrt_module_layout_hash(call->stack->layout, call->type, ops) :
        xrt_value_image_hash(rbc_value_plan_owner(call->stack)->plans, call->type, ops);
}

static XrtManagedStatus rbc_hash_key(const XrRbcModule *module, XrRbcStack *stack, RbcValueActivation *activation,
    uint32_t value, uint32_t type, uint64_t *key) {
    const XrtValueKind kind = activation->image->types[type - 1].kind;
    *key = 0;
    if (kind == XRT_VALUE_STRING) {
        const XrtStringBacking *text = NULL;
        XrtManagedStatus status = rbc_value_string_borrow(activation, value, &text);
        *key = (uint64_t)(uintptr_t)text;
        return status;
    }
    if (kind == XRT_VALUE_SUM)
        return rbc_value_inline_pack(module, stack, activation, value, type, (uint8_t *)key);
    XrRbcRegister *scalar = rbc_value_register(stack, activation, value);
    if (!scalar) return XRT_MANAGED_ARGUMENT;
    *key = scalar->bits;
    return XRT_MANAGED_OK;
}
/* Writes the bytes of a value as a row keeps them. They own nothing. */
static XrtManagedStatus rbc_hash_stage(const XrRbcModule *module, XrRbcStack *stack, RbcValueActivation *activation,
    uint32_t value, uint32_t type, uint8_t *bytes) {
    if (activation->image->types[type - 1].kind != XRT_VALUE_STRING)
        return rbc_value_inline_pack(module, stack, activation, value, type, bytes);
    const XrtStringBacking *text = NULL;
    XrtManagedStatus status = rbc_value_string_borrow(activation, value, &text);
    if (status == XRT_MANAGED_OK) memcpy(bytes, &text, sizeof(text));
    return status;
}
/* Copies the bytes of a row or of a key into the home of RESULT. */
static XrtManagedStatus rbc_hash_deliver(const XrRbcModule *module, XrRbcStack *stack, RbcValueActivation *activation,
    uint32_t result, uint32_t type, const void *bytes) {
    if (activation->image->types[type - 1].kind != XRT_VALUE_STRING)
        return rbc_value_inline_extract(module, stack, activation, result, type, bytes);
    XrtManagedHeader *text = NULL;
    memcpy(&text, bytes, sizeof(text));
    return rbc_value_store_owner(activation, rbc_value_home(activation->code, result)->first_owner,
        xrt_managed_retain(text) ? XRT_MANAGED_OK : XRT_MANAGED_REFCOUNT, text);
}

static XrtManagedStatus rbc_hash_literal(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, const XrtMapLiteral *literal, uint32_t source) {
    const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
    const XrtValueImageType *table = &activation->image->types[home->type - 1];
    const XrtValueImageType *element = &activation->image->types[table->element - 1];
    XrtHashLiteralInput *inputs = (XrtHashLiteralInput *)activation->snapshots;
    const size_t values = rbc_hash_values_offset(literal->count, element);
    if (values > activation->snapshot_capacity ||
        (literal->count && element->size > (activation->snapshot_capacity - values) / literal->count))
        return XRT_MANAGED_ARGUMENT;
    const uint32_t *operand = rbc_value_arguments(activation->code, access);
    for (size_t n = 0; n < literal->count; ++n) {
        inputs[n] = (XrtHashLiteralInput){0};
        XrtManagedStatus status;
        if (literal->items[n].kind) {
            const XrtMapBacking *spread = NULL;
            status = rbc_value_map_borrow(activation, *operand++, &spread);
            inputs[n].source.spread = (const XrtManagedHeader *)spread;
        } else {
            uint8_t *bytes = activation->snapshots + values + n * element->size;
            inputs[n].value = bytes;
            status = rbc_hash_key(module, stack, activation, *operand++, table->key, &inputs[n].source.key);
            if (status == XRT_MANAGED_OK)
                status = rbc_hash_stage(module, stack, activation, *operand++, table->element, bytes);
        }
        if (status != XRT_MANAGED_OK) return status;
    }
    RbcHashType type = {module, stack, home->type};
    const XrtHashResolver resolver = {rbc_hash_ops, &type};
    return rbc_value_store_owner(activation, home->first_owner, XRT_MANAGED_OK,
        xrt_hash_literal_publish(literal, inputs, &resolver, source));
}
static XrtManagedStatus rbc_hash_new(const XrRbcModule *module, XrRbcStack *stack, RbcValueActivation *activation,
    XrRbcValueAccess access) {
    const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
    const uint32_t *args = rbc_value_arguments(activation->code, access);
    const XrtManagedHeader *arrays[2] = {0};
    for (uint32_t n = 0; n < access.count; ++n) {
        XrtManagedStatus status = rbc_value_header(activation, args[n], &arrays[n]);
        if (status != XRT_MANAGED_OK) return status;
    }
    RbcHashType type = {module, stack, home->type};
    XrtManagedOps *ops = NULL;
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = rbc_hash_ops(&type, &ops);
    if (status == XRT_MANAGED_OK)
        status = access.count ? xrt_hash_from_arrays(ops, arrays[0], arrays[1], &made) :
            xrt_hash_literal_create(ops, &(const XrtMapLiteral){0}, NULL, NULL, &made);
    return rbc_value_store_owner(activation, home->first_owner, status, made);
}

static XrtManagedStatus rbc_hash_change(const XrRbcModule *module, XrRbcStack *stack, RbcValueActivation *activation,
    XrRbcValueAccess access, uint32_t source) {
    const uint32_t *args = rbc_value_arguments(activation->code, access);
    RbcHashType type = {module, stack, rbc_value_binding(activation->code, args[0])->type};
    const XrtValueImageType *table = &activation->image->types[type.type - 1];
    XrtHashUpdate update = {.operation = access.index == XR_LIR_MAP_OP_SET ? XRT_MAP_UPDATE_SET :
        access.index == XR_LIR_MAP_OP_REMOVE ? XRT_MAP_UPDATE_REMOVE : XRT_MAP_UPDATE_CLEAR};
    XrtExternalOwner external;
    XrtPlace place;
    XrtManagedStatus status = rbc_value_binding_place(module, stack, rbc_value_origin(activation, args[0]),
        &external, &place, source);
    if (status == XRT_MANAGED_OK && access.count > 1)
        status = rbc_hash_key(module, stack, activation, args[1], rbc_hash_key_type(table), &update.key);
    if (status == XRT_MANAGED_OK && access.count > 2) {
        if (activation->image->types[table->element - 1].size > activation->snapshot_capacity)
            return XRT_MANAGED_ARGUMENT;
        update.value = activation->snapshots;
        status = rbc_hash_stage(module, stack, activation, args[2], table->element, activation->snapshots);
    }
    if (status != XRT_MANAGED_OK) return status;
    XrRbcRegister *result = access.result ? rbc_value_register(stack, activation, access.result) : NULL;
    if (access.result && !result) return XRT_MANAGED_ARGUMENT;
    const XrtHashResolver resolver = {rbc_hash_ops, &type};
    bool removed = false;
    status = xrt_hash_update_place(place, &update, &resolver, &removed);
    if (status == XRT_MANAGED_OK && result) result->bits = removed;
    return status;
}

/* The keys or the values as an Array of their own kind. */
static XrtManagedStatus rbc_hash_column(const XrRbcModule *module, XrRbcStack *stack, RbcValueActivation *activation,
    XrRbcValueAccess access, const XrtManagedHeader *owner, uint32_t source) {
    const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
    XrtHashColumn column = {.keys = access.index == XR_LIR_MAP_OP_KEYS,
        .kind = xrt_backing_array_kind_from_value(activation->image->types[home->type - 1].kind)};
    XrtManagedStatus status;
    if (column.kind == XRT_BACKING_ARRAY_COUNT) {
        XrtBoundInlineArray array = {0};
        status = rbc_value_plan_set(module, stack);
        if (status == XRT_MANAGED_OK) status = rbc_value_inline_array_plan(stack, home->type, &array);
        column.inline_ops = array.ops;
    } else {
        status = xrt_native_values_backings(xrt_value_root_current(source), &column.types);
        activation->backings_ready |= status == XRT_MANAGED_OK;
    }
    XrtManagedHeader *made = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_hash_column_create(owner, &column, &made);
    return rbc_value_store_owner(activation, home->first_owner, status, made);
}
/* The key or the value of the entry at an insertion position. */
static XrtManagedStatus rbc_hash_entry(const XrRbcModule *module, XrRbcStack *stack, RbcValueActivation *activation,
    XrRbcValueAccess access, const XrtManagedHeader *owner) {
    const uint32_t *args = rbc_value_arguments(activation->code, access);
    const XrtValueImageType *table = &activation->image->types[rbc_value_home(activation->code, args[0])->type - 1];
    const XrRbcRegister *ordinal = rbc_value_register(stack, activation, args[1]);
    if (!ordinal) return XRT_MANAGED_ARGUMENT;
    if (ordinal->bits >= ((const XrtHashBacking *)owner)->length) return XRT_MANAGED_BOUNDS;
    const bool key = access.index == XR_LIR_MAP_OP_KEY_AT;
    const size_t position = (size_t)ordinal->bits;
    return rbc_hash_deliver(module, stack, activation, access.result, key ? rbc_hash_key_type(table) : table->element,
        key ? xrt_hash_key_at(owner, position) : xrt_hash_at(owner, position, NULL));
}

/* A read by key. MISSING reports an index without an entry. */
static XrtManagedStatus rbc_hash_read(const XrRbcModule *module, XrRbcStack *stack, RbcValueActivation *activation,
    const XrRbcValueAccess *access, const XrtManagedHeader *owner, uint64_t key, bool *missing) {
    const void *value = xrt_hash_find(owner, key);
    if (access->index == XR_LIR_MAP_OP_CONTAINS) {
        XrRbcRegister *result = rbc_value_register(stack, activation, access->result);
        if (!result) return XRT_MANAGED_ARGUMENT;
        result->bits = value != NULL;
        return XRT_MANAGED_OK;
    }
    const XrLirValueHome *home = rbc_value_home(activation->code, access->result);
    if (access->index == XR_LIR_MAP_OP_INDEX) {
        const uint32_t receiver = rbc_value_home(activation->code, rbc_value_arguments(activation->code, *access)[0])->type;
        *missing = !value;
        return value ? rbc_hash_deliver(module, stack, activation, access->result,
            activation->image->types[receiver - 1].element, value) : XRT_MANAGED_OK;
    }
    if (access->index != XR_LIR_MAP_OP_GET) return XRT_MANAGED_ARGUMENT;
    const XrtValueImageType *type = &activation->image->types[home->type - 1];
    if (type->size > activation->snapshot_capacity) return XRT_MANAGED_ARGUMENT;
    if (value) {
        memset(activation->snapshots, 0, type->size);
        activation->snapshots[type->nullable_tag] = 1;
        memcpy(activation->snapshots + type->nullable_payload, value,
            activation->image->types[type->nullable_element - 1].size);
    }
    return rbc_value_inline_replace(module, stack, (RbcValueOrigin){activation, access->result},
        value ? activation->snapshots : NULL);
}
