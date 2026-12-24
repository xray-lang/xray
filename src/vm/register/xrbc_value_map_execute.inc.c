/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_map_execute.inc.c - Map<string, i64> and the shared operation dispatch
 */
static XrtManagedStatus rbc_value_map_literal(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, uint32_t source) {
    if (!access.index || access.index > module->map_literal_count || !module->map_literals)
        return XRT_MANAGED_ARGUMENT;
    const XrtMapLiteral *literal = &module->map_literals[access.index - 1];
    if (rbc_value_type_kind(activation, access.result) == XRT_VALUE_MAP)
        return rbc_hash_literal(module, stack, activation, access, literal, source);
    if (literal->count > activation->snapshot_capacity / sizeof(XrtMapLiteralInput)) return XRT_MANAGED_ARGUMENT;
    XrtMapLiteralInput *inputs = (XrtMapLiteralInput *)activation->snapshots;
    uint32_t operand = 0;
    for (size_t n = 0; n < literal->count; ++n) {
        if (operand >= access.count) return XRT_MANAGED_ARGUMENT;
        uint32_t value = activation->code->arguments[access.first + operand++];
        if (literal->items[n].kind) {
            const XrtMapBacking *map = NULL;
            XrtManagedStatus status = rbc_value_map_borrow(activation,value,&map);
            if (status != XRT_MANAGED_OK) return status;
            inputs[n] = (XrtMapLiteralInput){.source.spread=map};
        } else {
            const XrtStringBacking *key = NULL;
            XrtManagedStatus status = rbc_value_string_borrow(activation,value,&key);
            if (status != XRT_MANAGED_OK) return status;
            if (operand >= access.count) return XRT_MANAGED_ARGUMENT;
            value = activation->code->arguments[access.first + operand++];
            XrRbcRegister *scalar = rbc_value_register(stack,activation,value);
            if (!scalar) return XRT_MANAGED_ARGUMENT;
            inputs[n] = (XrtMapLiteralInput){.source.key=key};
            memcpy(&inputs[n].value,&scalar->bits,sizeof(inputs[n].value));
        }
    }
    if (operand != access.count) return XRT_MANAGED_ARGUMENT;
    const XrLirValueHome *home = rbc_value_home(activation->code,access.result);
    if (!home) return XRT_MANAGED_ARGUMENT;
    XrtManagedHeader *made = xrt_native_map_literal_create(literal, inputs, source);
    return rbc_value_store_owner(activation,home->first_owner,XRT_MANAGED_OK,made);
}
static XrtManagedStatus rbc_value_map_new(XrRbcStack *stack,RbcValueActivation *activation,
    XrRbcValueAccess access,const XrtBackingTypes *types) {
    size_t count=access.count/2;
    if (count>activation->snapshot_capacity/(sizeof(XrtStringBacking *)+sizeof(int64_t))) return XRT_MANAGED_ARGUMENT;
    XrtStringBacking **keys=(XrtStringBacking **)activation->snapshots;
    int64_t *values=(int64_t *)(activation->snapshots+count*sizeof(*keys));
    for (uint32_t p=0;p<access.count;p+=2) {
        const XrtStringBacking *key=NULL;
        XrtManagedStatus status=rbc_value_string_borrow(activation,activation->code->arguments[access.first+p],&key);
        if (status!=XRT_MANAGED_OK) return status;
        XrRbcRegister *value=rbc_value_register(stack,activation,activation->code->arguments[access.first+p+1]);
        if (!value) return XRT_MANAGED_ARGUMENT;
        keys[p/2]=(XrtStringBacking *)key;
        memcpy(&values[p/2],&value->bits,8);
    }
    const XrLirValueHome *home=rbc_value_home(activation->code,access.result);
    XrtManagedHeader *made=NULL;
    XrtManagedStatus status=xrt_map_backing_create(types,keys,values,count,&made);
    return rbc_value_store_owner(activation,home->first_owner,status,made);
}
static XrtManagedStatus rbc_value_map_edit_local(XrRbcStack *stack, RbcValueActivation *activation,
    XrRbcValueAccess access, const uint32_t *args, bool *applied) {
    const XrtManagedFrameLocations *locations = &activation->frame_locations;
    if (!locations->frame) return XRT_MANAGED_OK;
    bool remove = access.index == XR_LIR_MAP_OP_REMOVE;
    XrRbcRegister *item = rbc_value_register(stack, activation, remove ? access.result : args[2]);
    if (!item) return XRT_MANAGED_ARGUMENT;
    XrtMapUpdate update = {.operation=remove ? XRT_MAP_UPDATE_REMOVE : XRT_MAP_UPDATE_SET};
    XrtManagedStatus status = rbc_value_string_borrow(activation, args[1], &update.key);
    if (status != XRT_MANAGED_OK) return status;
    if (!remove) memcpy(&update.value, &item->bits, sizeof(update.value));
    bool removed = false;
    status = xrt_map_try_update_local(activation->frame, access.source - 1,
        &update, applied, &removed);
    if (*applied && remove) item->bits = removed;
    return status;
}

static XrtManagedStatus rbc_value_map_step(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,XrRbcValueAccess access,uint32_t source) {
    const uint32_t *args=rbc_value_arguments(activation->code,access);
    bool mutate=access.index==XR_LIR_MAP_OP_SET || access.index==XR_LIR_MAP_OP_REMOVE || access.index==XR_LIR_MAP_OP_CLEAR;
    const bool hash = xrt_value_kind_is_hash(
        rbc_value_type_kind(activation, access.index == XR_LIR_MAP_OP_NEW ? access.result : args[0]));
    if (hash && access.index == XR_LIR_MAP_OP_NEW) return rbc_hash_new(module, stack, activation, access);
    if (hash && mutate) return rbc_hash_change(module, stack, activation, access, source);
    const XrtBackingTypes *types=NULL;
    if (access.index==XR_LIR_MAP_OP_NEW || mutate) {
        XrtManagedStatus status=xrt_native_values_backings(xrt_value_root_current(source),&types);
        if (status!=XRT_MANAGED_OK) return status;
        activation->backings_ready=true;
    }
    if (access.index==XR_LIR_MAP_OP_NEW) return rbc_value_map_new(stack,activation,access,types);
    if (mutate) {
        XrtExternalOwner external; XrtPlace binding;
        XrtManagedStatus status=rbc_value_binding_place(module,stack,rbc_value_origin(activation,args[0]),&external,&binding,source);
        XrtMapUpdate update={.operation=access.index==XR_LIR_MAP_OP_SET ? XRT_MAP_UPDATE_SET :
            access.index==XR_LIR_MAP_OP_REMOVE ? XRT_MAP_UPDATE_REMOVE : XRT_MAP_UPDATE_CLEAR};
        if (status==XRT_MANAGED_OK && access.count>1) status=rbc_value_string_borrow(activation,args[1],&update.key);
        if (status!=XRT_MANAGED_OK) return status;
        if (access.index==XR_LIR_MAP_OP_SET) {
            XrRbcRegister *value=rbc_value_register(stack,activation,args[2]);
            if (!value) return XRT_MANAGED_ARGUMENT;
            memcpy(&update.value,&value->bits,8);
        }
        bool removed=false;
        status=xrt_map_update_place(binding,types,&update,&removed);
        if (status==XRT_MANAGED_OK && access.result) {
            XrRbcRegister *result=rbc_value_register(stack,activation,access.result);
            if (!result) return XRT_MANAGED_ARGUMENT;
            result->bits=removed;
        }
        return status;
    }
    const XrtMapBacking *map = NULL;
    XrtManagedStatus status = rbc_value_map_borrow(activation, args[0], &map);
    if (status != XRT_MANAGED_OK) return status;
    if (access.index==XR_LIR_MAP_OP_LEN) {
        XrRbcRegister *result=rbc_value_register(stack,activation,access.result);
        if (!result) return XRT_MANAGED_ARGUMENT;
        const size_t length = hash ? ((const XrtHashBacking *)map)->length : map->length;
        if (length > INT64_MAX) return XRT_MANAGED_OVERFLOW;
        result->bits = length;
        return XRT_MANAGED_OK;
    }
    if (hash && xr_lir_map_is_snapshot(access.index))
        return rbc_hash_column(module, stack, activation, access, &map->managed, source);
    if (hash && xr_lir_map_reads_position(access.index))
        return rbc_hash_entry(module, stack, activation, access, &map->managed);
    if (hash) {
        if (access.index != XR_LIR_MAP_OP_DISPLAY) return XRT_MANAGED_ARGUMENT;
        const XrtBackingTypes *text = NULL;
        XrtManagedHeader *made = NULL;
        status = xrt_native_values_backings(xrt_value_root_current(source), &text);
        if (status == XRT_MANAGED_OK)
            status = xrt_value_format_create(text, activation->image, rbc_value_home(activation->code, args[0])->type,
                &map, &made);
        return rbc_value_store_owner(activation, rbc_value_home(activation->code, access.result)->first_owner, status, made);
    }
    if (xr_lir_map_reads_position(access.index)) {
        const XrRbcRegister *ordinal = rbc_value_register(stack, activation, args[1]);
        if (!ordinal) return XRT_MANAGED_ARGUMENT;
        if (ordinal->bits >= map->length) return XRT_MANAGED_BOUNDS;
        const XrtMapBackingRow *row = xrt_map_backing_at(map, (size_t)ordinal->bits);
        if (access.index == XR_LIR_MAP_OP_KEY_AT)
            return rbc_value_store_owner(activation, rbc_value_home(activation->code, access.result)->first_owner,
                xrt_managed_retain(&row->key->managed) ? XRT_MANAGED_OK : XRT_MANAGED_REFCOUNT, &row->key->managed);
        XrRbcRegister *result = rbc_value_register(stack, activation, access.result);
        if (!result) return XRT_MANAGED_ARGUMENT;
        memcpy(&result->bits, &row->value, sizeof(row->value));
        return XRT_MANAGED_OK;
    }
    if (access.index==XR_LIR_MAP_OP_DISPLAY || xr_lir_map_is_snapshot(access.index)) {
        const XrLirValueHome *home=rbc_value_home(activation->code,access.result);
        XrtMapProjection projection=access.index==XR_LIR_MAP_OP_DISPLAY ? XRT_MAP_DISPLAY :
            access.index==XR_LIR_MAP_OP_KEYS ? XRT_MAP_KEYS : XRT_MAP_VALUES;
        XrtManagedHeader *made=xrt_native_map_project(&map->managed,projection,source);
        return rbc_value_store_owner(activation,home->first_owner,XRT_MANAGED_OK,made);
    }
    return XRT_MANAGED_ARGUMENT;
}

static XrtManagedStatus rbc_map_read(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, const XrRbcValueAccess *access, const XrtStringBacking *key, bool *missing) {
    const uint32_t *args = rbc_value_arguments(activation->code, *access);
    const XrtMapBacking *map = NULL;
    XrtManagedStatus borrowed = rbc_value_map_borrow(activation, args[0], &map);
    if (borrowed != XRT_MANAGED_OK) return borrowed;
    if (xrt_value_kind_is_hash(rbc_value_type_kind(activation, args[0]))) {
        const XrtValueImageType *table = &activation->image->types[rbc_value_home(activation->code, args[0])->type - 1];
        uint64_t word = (uint64_t)(uintptr_t)key;
        if (!key) borrowed = rbc_hash_key(module, stack, activation, args[1], rbc_hash_key_type(table), &word);
        return borrowed == XRT_MANAGED_OK ?
            rbc_hash_read(module, stack, activation, access, &map->managed, word, missing) : borrowed;
    }
    if (!key) borrowed = rbc_value_string_borrow(activation, args[1], &key);
    if (borrowed != XRT_MANAGED_OK) return borrowed;
    /* Admission proved a live Map of i64 values; probe it with the same inline
     * lookup generated C uses. */
    int64_t value = 0;
    const bool found = xrt_map_lookup_i64(&map->managed, key, &value);
    *missing = access->index == XR_LIR_MAP_OP_INDEX && !found;
    if (*missing) return XRT_MANAGED_OK;
    if (access->index == XR_LIR_MAP_OP_GET) {
        RbcValuePayload payload;
        XrtManagedStatus status = rbc_value_payload(module, stack, (RbcValueOrigin){activation, access->result}, &payload);
        if (status != XRT_MANAGED_OK) return status;
        const XrLirValueHome *home = rbc_value_home(activation->code, access->result);
        const XrtValueImageType *type = &activation->image->types[home->type - 1];
        memset(payload.address, 0, payload.size);
        payload.address[type->nullable_tag] = (uint8_t)found;
        memcpy(payload.address + type->nullable_payload, &value, sizeof(value));
    } else {
        XrRbcRegister *result = rbc_value_register(stack, activation, access->result);
        if (!result) return XRT_MANAGED_ARGUMENT;
        if (access->index == XR_LIR_MAP_OP_CONTAINS) result->bits = found;
        else memcpy(&result->bits, &value, sizeof(value));
    }
    return XRT_MANAGED_OK;
}

static XR_NOINLINE XrRbcStatus xr_rbc_map_read_step(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t index, size_t pc, uint32_t literal_index) {
    RbcValueActivation *activation = stack->values ? stack->values->top : NULL;
    if ((!activation || activation->depth != stack->depth) && stack->depth) {
        size_t first_pc = literal_index == UINT32_MAX ? pc : pc - 1;
        XrRbcStatus status = xr_rbc_values_begin(module, stack,
            (uint32_t)stack->frames[stack->depth - 1].function, rbc_value_source(module, stack, first_pc));
        if (status != XR_RBC_OK) return status;
        activation = stack->values ? stack->values->top : NULL;
    }
    if (!activation || !activation->owned_code || activation->depth != stack->depth ||
        index >= activation->code->access_count) return XR_RBC_INVALID;
    const XrRbcValueAccess *access = &activation->code->accesses[index];
    /* This instruction cannot enter another activation, so it exits the
     * same way as an ordinary access. */
    const XrtManagedHeader *keeper = NULL;
    if (literal_index != UINT32_MAX) {
        /* The code owner proved the preceding word creates this exact key.
         * Borrow it once. A cold creation fails at the literal, before any
         * Map lookup or result publication. */
        const XrRbcValueAccess *literal = &activation->code->accesses[literal_index];
        uint32_t source = rbc_value_source(module, stack, pc - 1);
        XrtManagedStatus status = rbc_value_literal_find(module, activation, literal->result, source, &keeper);
        if (status != XRT_MANAGED_OK || !keeper)
            xrt_fatal_managed(xrt_exec_current(), status == XRT_MANAGED_OK ? XRT_MANAGED_ARGUMENT : status, source);
    }
    bool missing = false;
    XrtManagedStatus status = rbc_map_read(module, stack, activation, access, (const XrtStringBacking *)keeper, &missing);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, rbc_value_source(module, stack, pc));
    if (missing) xrt_fatal_typed(xrt_exec_current(), 431, rbc_value_source(module, stack, pc));
    return XR_RBC_OK;
}
