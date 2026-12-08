/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_map_execute.inc.c - Fixed Map owners and common binding updates
 */
static XrtManagedStatus rbc_value_json_map_binding(XrRbcStack *stack, uint32_t type, XrtBoundJsonMap *binding) {
    return stack->layout ? xrt_module_layout_json_map(stack->layout,type,binding) :
        xrt_value_image_json_map(rbc_value_plan_owner(stack)->plans,type,binding);
}
static XrtManagedStatus rbc_value_record_map_binding(XrRbcStack *stack, uint32_t type, XrtBoundRecordMap *binding) {
    return stack->layout ? xrt_module_layout_record_map(stack->layout, type, binding) :
        xrt_value_image_record_map(rbc_value_plan_owner(stack)->plans, type, binding);
}

typedef struct RbcMapResolve {
    const XrRbcModule *module;
    XrRbcStack *stack;
    uint32_t type;
} RbcMapResolve;
static XrtManagedStatus rbc_value_json_map_resolve(void *context, XrtBoundJsonMap *binding) {
    const RbcMapResolve *call = context;
    XrtManagedStatus status = rbc_value_plan_set(call->module,call->stack);
    return status == XRT_MANAGED_OK ? rbc_value_json_map_binding(call->stack,call->type,binding) : status;
}
static XrtManagedStatus rbc_value_record_map_resolve(void *context, XrtBoundRecordMap *binding) {
    const RbcMapResolve *call = context;
    XrtManagedStatus status = rbc_value_plan_set(call->module, call->stack);
    return status == XRT_MANAGED_OK ? rbc_value_record_map_binding(call->stack, call->type, binding) : status;
}
static XrtManagedStatus rbc_value_json_values_resolve(void *context, XrtBoundInlineArray *binding) {
    const RbcMapResolve *call = context;
    XrtManagedStatus status = rbc_value_plan_set(call->module,call->stack);
    if (status != XRT_MANAGED_OK) return status;
    return call->stack->layout ? xrt_module_layout_inline_array(call->stack->layout,call->type,binding) :
        xrt_value_image_inline_array(rbc_value_plan_owner(call->stack)->plans,call->type,binding);
}

static XrtManagedStatus rbc_value_json_map_create(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, const XrtMapLiteral *literal, uint32_t source) {
    if (literal->count > activation->snapshot_capacity / sizeof(XrtMapJsonValueInput))
        return XRT_MANAGED_ARGUMENT;
    XrtMapJsonValueInput *inputs = (XrtMapJsonValueInput *)activation->snapshots;
    uint32_t operand = 0;
    for (size_t n = 0; n < literal->count; ++n) {
        if (operand >= access.count) return XRT_MANAGED_ARGUMENT;
        uint32_t value = activation->code->arguments[access.first + operand++];
        XrtManagedStatus status;
        if (literal->items[n].kind) {
            const XrtMapBacking *map = NULL;
            status = rbc_value_map_borrow(module,activation,value,&map);
            if (status != XRT_MANAGED_OK) return status;
            inputs[n] = (XrtMapJsonValueInput){.source.spread=map};
        } else {
            const XrtStringBacking *key = NULL;
            status = rbc_value_string_borrow(activation,value,&key);
            if (status != XRT_MANAGED_OK || operand >= access.count) return XRT_MANAGED_ARGUMENT;
            value = activation->code->arguments[access.first + operand++];
            RbcValuePayload payload;
            status = rbc_value_payload(module,stack,rbc_value_origin(activation,value),&payload);
            if (status != XRT_MANAGED_OK) return status;
            if (payload.size != sizeof(inputs[n].value)) return XRT_MANAGED_ARGUMENT;
            inputs[n] = (XrtMapJsonValueInput){.source.key=key};
            memcpy(inputs[n].value,payload.address,sizeof(inputs[n].value));
        }
    }
    if (operand != access.count) return XRT_MANAGED_ARGUMENT;
    const XrLirValueHome *home = rbc_value_home(activation->code,access.result);
    if (!home) return XRT_MANAGED_ARGUMENT;
    RbcMapResolve call = {module,stack,home->type};
    xrt_map_json_literal_values_publish(activation->frame,home->temporary_first_owner,literal,inputs,
        rbc_value_json_map_resolve,&call,source);
    return rbc_value_publish_leaf(activation,access.result);
}

static XrtManagedStatus rbc_value_record_map_create(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, const XrtMapLiteral *literal, uint32_t source) {
    const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
    if (!home || literal->count > activation->snapshot_capacity / sizeof(XrtMapRecordValueInput))
        return XRT_MANAGED_ARGUMENT;
    XrtMapRecordValueInput *inputs = (XrtMapRecordValueInput *)activation->snapshots;
    uint32_t operand = 0;
    for (size_t n = 0; n < literal->count; ++n) {
        if (operand >= access.count) return XRT_MANAGED_ARGUMENT;
        uint32_t value = activation->code->arguments[access.first + operand++];
        XrtManagedStatus status;
        if (literal->items[n].kind) {
            const XrtMapBacking *map = NULL;
            status = rbc_value_map_borrow(module, activation, value, &map);
            if (status != XRT_MANAGED_OK) return status;
            inputs[n] = (XrtMapRecordValueInput){.source.spread=map};
        } else {
            const XrtStringBacking *key = NULL;
            status = rbc_value_string_borrow(activation, value, &key);
            if (status != XRT_MANAGED_OK || operand >= access.count) return XRT_MANAGED_ARGUMENT;
            value = activation->code->arguments[access.first + operand++];
            RbcValuePayload row;
            status = rbc_value_payload(module, stack, rbc_value_origin(activation, value), &row);
            if (status != XRT_MANAGED_OK) return status;
            if (row.lanes) return XRT_MANAGED_ARGUMENT;
            inputs[n] = (XrtMapRecordValueInput){.source.key=key, .row=row.address};
        }
    }
    if (operand != access.count) return XRT_MANAGED_ARGUMENT;
    RbcMapResolve call = {module, stack, home->type};
    xrt_map_record_literal_values_publish(activation->frame, home->temporary_first_owner, literal, inputs,
        rbc_value_record_map_resolve, &call, source);
    return rbc_value_publish_leaf(activation, access.result);
}

static XrtManagedStatus rbc_value_map_literal(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, uint32_t source) {
    if (!access.index || access.index > module->map_literal_count || !module->map_literals)
        return XRT_MANAGED_ARGUMENT;
    const XrtMapLiteral *literal = &module->map_literals[access.index - 1];
    XrtValueKind kind = rbc_value_kind(module, activation->code, access.result);
    if (kind == XRT_VALUE_MAP_STRING_JSON_SCALAR)
        return rbc_value_json_map_create(module,stack,activation,access,literal,source);
    if (kind == XRT_VALUE_MAP_STRING_RECORD)
        return rbc_value_record_map_create(module, stack, activation, access, literal, source);
    bool strings = kind == XRT_VALUE_MAP_STRING_STRING;
    size_t stride = strings ? sizeof(XrtMapStringLiteralInput) : sizeof(XrtMapLiteralInput);
    if (literal->count > activation->snapshot_capacity / stride) return XRT_MANAGED_ARGUMENT;
    XrtMapLiteralInput *inputs = (XrtMapLiteralInput *)activation->snapshots;
    XrtMapStringLiteralInput *string_inputs = (XrtMapStringLiteralInput *)activation->snapshots;
    uint32_t operand = 0;
    for (size_t n = 0; n < literal->count; ++n) {
        if (operand >= access.count) return XRT_MANAGED_ARGUMENT;
        uint32_t value = activation->code->arguments[access.first + operand++];
        if (literal->items[n].kind) {
            const XrtMapBacking *map = NULL;
            XrtManagedStatus status = rbc_value_map_borrow(module,activation,value,&map);
            if (status != XRT_MANAGED_OK) return status;
            if (strings) string_inputs[n] = (XrtMapStringLiteralInput){.source.spread=map};
            else inputs[n] = (XrtMapLiteralInput){.source.spread=map};
        } else {
            const XrtStringBacking *key = NULL;
            XrtManagedStatus status = rbc_value_string_borrow(activation,value,&key);
            if (status != XRT_MANAGED_OK) return status;
            if (operand >= access.count) return XRT_MANAGED_ARGUMENT;
            value = activation->code->arguments[access.first + operand++];
            if (strings) {
                const XrtStringBacking *replacement = NULL;
                status = rbc_value_string_borrow(activation, value, &replacement);
                if (status != XRT_MANAGED_OK) return status;
                string_inputs[n] = (XrtMapStringLiteralInput){.source.key=key,.value=(XrtStringBacking *)replacement};
            } else {
                XrRbcRegister *scalar = rbc_value_register(stack,activation,value);
                if (!scalar) return XRT_MANAGED_ARGUMENT;
                inputs[n] = (XrtMapLiteralInput){.source.key=key};
                memcpy(&inputs[n].value,&scalar->bits,sizeof(inputs[n].value));
            }
        }
    }
    if (operand != access.count) return XRT_MANAGED_ARGUMENT;
    const XrLirValueHome *home = rbc_value_home(activation->code,access.result);
    if (!home) return XRT_MANAGED_ARGUMENT;
    if (strings) xrt_native_map_string_literal_create(activation->frame,home->temporary_first_owner,literal,string_inputs,source);
    else if (kind == XRT_VALUE_MAP_STRING_BOOL)
        xrt_native_map_bool_literal_create(activation->frame,home->temporary_first_owner,literal,inputs,source);
    else if (kind == XRT_VALUE_MAP_STRING_F64)
        xrt_native_map_f64_literal_create(activation->frame,home->temporary_first_owner,literal,inputs,source);
    else xrt_native_map_literal_create(activation->frame,home->temporary_first_owner,literal,inputs,source);
    return rbc_value_publish_leaf(activation,access.result);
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
    XrtManagedStatus status=xrt_map_backing_create(activation->frame,home->temporary_first_owner,types,keys,values,count);
    return status==XRT_MANAGED_OK ? rbc_value_publish_leaf(activation,access.result) : status;
}
static inline const XrtManagedHeader *rbc_map_borrow_local_slot(
    const XrtManagedFrameLocations *locations, uint32_t index) {
    if (index >= locations->slot_count) return NULL;
    const XrtManagedSlot *slot = &locations->slots[index];
    if (slot->owner_offset == SIZE_MAX || slot->pending.value || slot->pending.allocation_bytes) return NULL;
    const unsigned char *payload = locations->payload;
    return *(XrtManagedHeader *const *)(payload + slot->owner_offset);
}

/* A key operand names a one-based local slot or, flagged, a borrowed
 * literal whose String the execution's literal table holds. */
static inline const XrtManagedHeader *rbc_map_borrow_key(const RbcValueActivation *activation, uint32_t operand) {
    if (operand & XR_RBC_LITERAL_OPERAND)
        return activation->literals ? activation->literals[operand & ~XR_RBC_LITERAL_OPERAND] : NULL;
    return rbc_map_borrow_local_slot(&activation->frame_locations, operand - 1);
}
static XrtManagedStatus rbc_value_map_edit_local(XrRbcStack *stack, RbcValueActivation *activation,
    XrRbcValueAccess access, const uint32_t *args, bool *applied) {
    const XrtManagedFrameLocations *locations = &activation->frame_locations;
    if (!locations->frame || *locations->busy) return XRT_MANAGED_OK;
    bool remove = access.index == XR_LIR_MAP_OP_REMOVE;
    XrRbcRegister *item = rbc_value_register(stack, activation, remove ? access.result : args[2]);
    if (!item) return XRT_MANAGED_ARGUMENT;
    XrtMapUpdate update = {.operation=remove ? XRT_MAP_UPDATE_REMOVE : XRT_MAP_UPDATE_SET};
    if (access.other) update.key = (const XrtStringBacking *)rbc_map_borrow_key(activation, access.other);
    else {
        XrtManagedStatus status = rbc_value_string_borrow(activation, args[1], &update.key);
        if (status != XRT_MANAGED_OK) return status;
    }
    if (!update.key) return XRT_MANAGED_ARGUMENT;
    if (!remove) memcpy(&update.value, &item->bits, sizeof(update.value));
    const XrLirHomeWorkspace *stage = &activation->code->homes->workspaces[access.window];
    bool removed = false;
    XrtManagedStatus status = xrt_map_try_update_local(activation->frame, access.source - 1,
        stage->first_owner, &update, applied, &removed);
    if (*applied && remove) item->bits = removed;
    return status;
}

static XrtManagedStatus rbc_value_json_map_update(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, const uint32_t *args) {
    XrtExternalOwner external;
    XrtPlace place;
    XrtManagedStatus status = rbc_value_binding_place(module,stack,rbc_value_origin(activation,args[0]),&external,&place);
    const XrLirHomeBinding *binding = rbc_value_binding(activation->code,args[0]);
    RbcMapResolve resolve = {module,stack,binding->type};
    XrtMapJsonUpdate update = {.resolve=rbc_value_json_map_resolve,.context=&resolve,
        .operation=access.index == XR_LIR_MAP_OP_SET ? XRT_MAP_UPDATE_SET :
            access.index == XR_LIR_MAP_OP_REMOVE ? XRT_MAP_UPDATE_REMOVE : XRT_MAP_UPDATE_CLEAR};
    if (status == XRT_MANAGED_OK && access.count > 1)
        status = rbc_value_string_borrow(activation,args[1],&update.key);
    uint64_t scalar[2];
    if (status == XRT_MANAGED_OK && access.index == XR_LIR_MAP_OP_SET) {
        RbcValuePayload payload;
        status = rbc_value_payload(module,stack,rbc_value_origin(activation,args[2]),&payload);
        if (status == XRT_MANAGED_OK) {
            if (payload.size != sizeof(scalar)) return XRT_MANAGED_ARGUMENT;
            memcpy(scalar,payload.address,sizeof(scalar));
            update.scalar = scalar;
        }
    }
    if (status != XRT_MANAGED_OK) return status;
    XrRbcRegister *result = access.result ? rbc_value_register(stack,activation,access.result) : NULL;
    if (access.result && !result) return XRT_MANAGED_ARGUMENT;
    const XrLirHomeWorkspace *workspace = &activation->code->homes->workspaces[access.window];
    bool removed = false;
    status = xrt_map_json_update_place(place,activation->frame,workspace->first_owner,&update,&removed);
    if (status == XRT_MANAGED_OK && result) result->bits = removed;
    return status;
}

static XrtManagedStatus rbc_value_map_from_arrays(RbcValueActivation *activation, XrRbcValueAccess access,
    const uint32_t *args, XrtValueKind kind, uint32_t source) {
    const XrtManagedHeader *vectors[2] = {0};
    for (uint32_t a = 0; a < 2; ++a) {
        RbcValueOrigin origin = rbc_value_origin(activation,args[a]);
        if (!origin.activation) return XRT_MANAGED_ARGUMENT;
        const XrLirValueHome *home = rbc_value_home(origin.activation->code,origin.value);
        XrtManagedStatus status = rbc_value_borrow_header(origin, home, &vectors[a]);
        if (status != XRT_MANAGED_OK) return status;
    }
    const XrLirValueHome *result = rbc_value_home(activation->code,access.result);
    if (kind == XRT_VALUE_MAP_STRING_F64)
        xrt_native_map_f64_from_arrays(activation->frame,result->temporary_first_owner,vectors[0],vectors[1],source);
    else if (kind == XRT_VALUE_MAP_STRING_BOOL)
        xrt_native_map_bool_from_arrays(activation->frame,result->temporary_first_owner,vectors[0],vectors[1],source);
    else xrt_native_map_string_from_arrays(activation->frame,result->temporary_first_owner,vectors[0],vectors[1],source);
    return rbc_value_publish_leaf(activation,access.result);
}

static XrtManagedStatus rbc_value_record_map_set(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, const uint32_t *args) {
    if (access.index != XR_LIR_MAP_OP_SET) return XRT_MANAGED_ARGUMENT;
    const XrLirHomeBinding *binding = rbc_value_binding(activation->code, args[0]);
    const XrLirHomeWorkspace *workspace = &activation->code->homes->workspaces[access.window];
    if (binding->kind != XR_LIR_HOME_BINDING_LOCAL || workspace->kind != XR_LIR_HOME_WORKSPACE_VALUE ||
        workspace->value != args[0] || workspace->type != binding->type || workspace->first_owner == binding->first_owner)
        return XRT_MANAGED_ARGUMENT;
    XrtExternalOwner external;
    XrtPlace place;
    XrtManagedStatus status = rbc_value_binding_place(module, stack, rbc_value_origin(activation, args[0]), &external, &place);
    const XrtStringBacking *key = NULL;
    RbcValuePayload row;
    if (status == XRT_MANAGED_OK) status = rbc_value_string_borrow(activation, args[1], &key);
    if (status == XRT_MANAGED_OK) status = rbc_value_payload(module, stack, rbc_value_origin(activation, args[2]), &row);
    if (status != XRT_MANAGED_OK) return status;
    if (row.lanes) return XRT_MANAGED_ARGUMENT;
    XrtBoundRecordMap exact = {0};
    status = rbc_value_record_map_binding(stack, binding->type, &exact);
    return status == XRT_MANAGED_OK ?
        xrt_map_record_set_value(place, activation->frame, workspace->first_owner, &exact, key, row.address) : status;
}

static XrtManagedStatus rbc_value_map_step(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,XrRbcValueAccess access,uint32_t source) {
    const uint32_t *args=rbc_value_arguments(activation->code,access);
    bool mutate=access.index==XR_LIR_MAP_OP_SET || access.index==XR_LIR_MAP_OP_REMOVE || access.index==XR_LIR_MAP_OP_CLEAR;
    if (access.index == XR_LIR_MAP_OP_NEW) {
        XrtValueKind kind = rbc_value_kind(module,activation->code,access.result);
        if (kind == XRT_VALUE_MAP_STRING_JSON_SCALAR)
            return rbc_value_json_map_create(module,stack,activation,access,&(const XrtMapLiteral){0},source);
        if (kind == XRT_VALUE_MAP_STRING_STRING || kind == XRT_VALUE_MAP_STRING_BOOL || kind == XRT_VALUE_MAP_STRING_F64)
            return rbc_value_map_from_arrays(activation,access,args,kind,source);
    }
    if (mutate && rbc_value_kind(module,activation->code,args[0]) == XRT_VALUE_MAP_STRING_JSON_SCALAR)
        return rbc_value_json_map_update(module,stack,activation,access,args);
    if (mutate && rbc_value_kind(module, activation->code, args[0]) == XRT_VALUE_MAP_STRING_RECORD)
        return rbc_value_record_map_set(module, stack, activation, access, args);
    XrtValueKind mutable_kind = mutate ? rbc_value_kind(module, activation->code, args[0]) : XRT_VALUE_UNIT;
    if (mutable_kind == XRT_VALUE_MAP_STRING_STRING ||
        mutable_kind == XRT_VALUE_MAP_STRING_BOOL || mutable_kind == XRT_VALUE_MAP_STRING_F64) {
        bool floating = mutable_kind == XRT_VALUE_MAP_STRING_F64;
        XrtExternalOwner external;
        XrtPlace place;
        XrtManagedStatus status = rbc_value_binding_place(module, stack,
            rbc_value_origin(activation, args[0]), &external, &place);
        const XrtStringBacking *key = NULL;
        if (status == XRT_MANAGED_OK) status = rbc_value_string_borrow(activation, args[1], &key);
        if (status != XRT_MANAGED_OK) return status;
        const XrLirHomeWorkspace *workspace = &activation->code->homes->workspaces[access.window];
        if (mutable_kind == XRT_VALUE_MAP_STRING_STRING) {
            const XrtStringBacking *value = NULL;
            status = rbc_value_string_borrow(activation, args[2], &value);
            if (status == XRT_MANAGED_OK)
                xrt_native_map_string_set_local(place, activation->frame, workspace->first_owner, key, value, source);
            return status;
        }
        XrRbcRegister *value = rbc_value_register(stack, activation, args[2]);
        if (!value || (!floating && value->bits > 1)) return XRT_MANAGED_ARGUMENT;
        if (floating) {
            int64_t bits;
            memcpy(&bits, &value->bits, sizeof(bits));
            xrt_native_map_f64_set_local(place, activation->frame, workspace->first_owner, key, bits, source);
        } else
            xrt_native_map_bool_set_local(place, activation->frame, workspace->first_owner, key,
                value->bits == 1, source);
        return XRT_MANAGED_OK;
    }
    const XrtBackingTypes *types=NULL;
    if (access.index==XR_LIR_MAP_OP_NEW || mutate) {
        XrtManagedStatus status=xrt_native_values_backings(xrt_value_root_current(source),&types);
        if (status!=XRT_MANAGED_OK) return status;
        activation->backings_ready=true;
    }
    if (access.index==XR_LIR_MAP_OP_NEW) return rbc_value_map_new(stack,activation,access,types);
    if (mutate) {
        XrtExternalOwner external; XrtPlace binding;
        XrtManagedStatus status=rbc_value_binding_place(module,stack,rbc_value_origin(activation,args[0]),&external,&binding);
        XrtMapUpdate update={.operation=access.index==XR_LIR_MAP_OP_SET ? XRT_MAP_UPDATE_SET :
            access.index==XR_LIR_MAP_OP_REMOVE ? XRT_MAP_UPDATE_REMOVE : XRT_MAP_UPDATE_CLEAR};
        if (status==XRT_MANAGED_OK && access.count>1) status=rbc_value_string_borrow(activation,args[1],&update.key);
        if (status!=XRT_MANAGED_OK) return status;
        if (access.index==XR_LIR_MAP_OP_SET) {
            XrRbcRegister *value=rbc_value_register(stack,activation,args[2]);
            if (!value) return XRT_MANAGED_ARGUMENT;
            memcpy(&update.value,&value->bits,8);
        }
        const XrLirHomeWorkspace *workspace=&activation->code->homes->workspaces[access.window];
        XrtManagedFrame *staging=activation->frame;
        size_t staged=workspace->first_owner;
        /* A landing Cell stages in its caller's landing temporary. */
        if (workspace->kind==XR_LIR_HOME_WORKSPACE_LANDING) {
            RbcValueOrigin owner=rbc_value_origin(activation,rbc_value_binding(activation->code,args[0])->source);
            if (!owner.activation) return XRT_MANAGED_ARGUMENT;
            staging=owner.activation->frame;
            staged=rbc_value_home(owner.activation->code,owner.value)->temporary_first_owner;
        }
        bool removed=false;
        status=xrt_map_update_place(binding,staging,staged,types,&update,&removed);
        if (status==XRT_MANAGED_OK && access.result) {
            XrRbcRegister *result=rbc_value_register(stack,activation,access.result);
            if (!result) return XRT_MANAGED_ARGUMENT;
            result->bits=removed;
        }
        return status;
    }
    const XrtMapBacking *map = NULL;
    XrtManagedStatus status = rbc_value_map_borrow(module, activation, args[0], &map);
    if (status != XRT_MANAGED_OK) return status;
    if (!map) return XRT_MANAGED_ARGUMENT;
    if (access.index==XR_LIR_MAP_OP_LEN) {
        XrRbcRegister *result=rbc_value_register(stack,activation,access.result);
        if (!result) return XRT_MANAGED_ARGUMENT;
        if (map->length>INT64_MAX) return XRT_MANAGED_OVERFLOW;
        result->bits=map->length; return XRT_MANAGED_OK;
    }
    if (xr_lir_map_reads_position(access.index)) {
        const XrLirValueHome *receiver = rbc_value_home(activation->code, args[0]);
        XrRbcRegister *ordinal = rbc_value_register(stack, activation, args[1]);
        XrtBoundJsonMap binding = {0};
        if (!ordinal) return XRT_MANAGED_ARGUMENT;
        status = rbc_value_json_map_binding(stack, receiver->type, &binding);
        if (status != XRT_MANAGED_OK) return status;
        int64_t position;
        memcpy(&position, &ordinal->bits, sizeof(position));
        if (access.index == XR_LIR_MAP_OP_VALUE_AT) {
            RbcValuePayload payload;
            status = rbc_value_payload(module, stack, (RbcValueOrigin){activation, access.result}, &payload);
            return status == XRT_MANAGED_OK ?
                xrt_map_json_at(map, binding.element, position, NULL, payload.address) : status;
        }
        const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
        XrtManagedHeader *key = NULL;
        status = xrt_map_json_at(map, binding.element, position, &key, NULL);
        if (status == XRT_MANAGED_OK)
            status = xrt_managed_slot_replace(activation->frame, home->temporary_first_owner, &key);
        if (status != XRT_MANAGED_OK) {
            xrt_managed_drop(key);
            return status;
        }
        return rbc_value_publish_leaf(activation, access.result);
    }
    if (access.index==XR_LIR_MAP_OP_VALUES &&
        rbc_value_kind(module,activation->code,args[0]) == XRT_VALUE_MAP_STRING_JSON_SCALAR) {
        const XrLirValueHome *home = rbc_value_home(activation->code,access.result);
        RbcMapResolve call = {module,stack,home->type};
        const XrtMapValuesResolver resolver = {rbc_value_json_values_resolve,&call};
        xrt_map_json_values_publish(activation->frame,home->temporary_first_owner,&map->managed,&resolver,source);
        return rbc_value_publish_leaf(activation,access.result);
    }
    if (access.index==XR_LIR_MAP_OP_DISPLAY || xr_lir_map_is_snapshot(access.index)) {
        const XrLirValueHome *home=rbc_value_home(activation->code,access.result);
        XrtMapProjection projection=access.index==XR_LIR_MAP_OP_DISPLAY ? XRT_MAP_DISPLAY :
            access.index==XR_LIR_MAP_OP_KEYS ? XRT_MAP_KEYS : XRT_MAP_VALUES;
        xrt_native_map_project(activation->frame,home->temporary_first_owner,&map->managed,projection,source);
        return rbc_value_publish_leaf(activation,access.result);
    }
    return XRT_MANAGED_ARGUMENT;
}

static XrtManagedStatus rbc_map_read(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, const XrRbcValueAccess *access, const XrtStringBacking *key, bool *missing) {
    const XrtManagedFrameLocations *locations = &activation->frame_locations;
    bool slot_key = access->other && !(access->other & XR_RBC_LITERAL_OPERAND);
    if ((access->source || slot_key) && (!locations->frame || *locations->busy))
        return XRT_MANAGED_ARGUMENT;

    const XrtMapBacking *map = NULL;
    const uint32_t *args = rbc_value_arguments(activation->code, *access);
    if (access->source) {
        map = (const XrtMapBacking *)rbc_map_borrow_local_slot(locations, access->source - 1);
    } else {
        const RbcMapParameter *parameter = access->window != UINT32_MAX ?
            &activation->parameter_storage[access->window].map : NULL;
        if (parameter && parameter->address) {
            if (parameter->slot && (*parameter->busy || parameter->slot->pending.value ||
                parameter->slot->pending.allocation_bytes)) return XRT_MANAGED_ARGUMENT;
            memcpy(&map, parameter->address, sizeof(map));
        } else {
            XrtManagedStatus status = rbc_value_map_borrow(module, activation, args[0], &map);
            if (status != XRT_MANAGED_OK) return status;
        }
    }
    if (!map) return XRT_MANAGED_ARGUMENT;
    if (!key) {
        if (access->other) {
            key = (const XrtStringBacking *)rbc_map_borrow_key(activation, access->other);
        } else {
            XrtManagedStatus status = rbc_value_string_borrow(activation, args[1], &key);
            if (status != XRT_MANAGED_OK) return status;
        }
    }
    if (!key) return XRT_MANAGED_ARGUMENT;
    if (rbc_value_kind(module, activation->code, args[0]) == XRT_VALUE_MAP_STRING_STRING) {
        const XrLirValueHome *home = rbc_value_home(activation->code, access->result);
        if (access->index == XR_LIR_MAP_OP_INDEX) {
            bool found = false;
            XrtManagedStatus status = xrt_map_string_get(activation->frame,
                home->temporary_first_owner, map, key, &found);
            if (status != XRT_MANAGED_OK) return status;
            *missing = !found;
            return found ? rbc_value_publish_leaf(activation, access->result) : XRT_MANAGED_OK;
        }
        if (access->index != XR_LIR_MAP_OP_GET) return XRT_MANAGED_ARGUMENT;
        const XrtHostNullableSlots output = {activation->frame, home->first_owner, home->temporary_first_owner,
            home->offset, home->temporary_offset + offsetof(XrtHostNullableOwner, owner)};
        *missing = false;
        return xrt_map_string_get_publish(&output, stack->values->root, map, key);
    }

    if (rbc_value_kind(module, activation->code, args[0]) == XRT_VALUE_MAP_STRING_RECORD) {
        if (access->index != XR_LIR_MAP_OP_INDEX) return XRT_MANAGED_ARGUMENT;
        const XrLirValueHome *map_home = rbc_value_home(activation->code, args[0]);
        XrtBoundRecordMap binding = {0};
        XrtManagedStatus status = rbc_value_record_map_binding(stack, map_home->type, &binding);
        if (status != XRT_MANAGED_OK) return status;
        const void *row = NULL;
        status = xrt_map_record_at(map, binding.element, key, &row);
        if (status != XRT_MANAGED_OK) return status;
        *missing = !row;
        return row ? rbc_value_inline_replace(module, stack, (RbcValueOrigin){activation, access->result}, row) :
            XRT_MANAGED_OK;
    }

    if (rbc_value_kind(module,activation->code,args[0]) == XRT_VALUE_MAP_STRING_JSON_SCALAR) {
        const XrLirValueHome *map_home = rbc_value_home(activation->code,args[0]);
        XrtBoundJsonMap binding = {0};
        XrtManagedStatus status = rbc_value_json_map_binding(stack,map_home->type,&binding);
        if (status != XRT_MANAGED_OK) return status;
        bool found = false;
        if (access->index == XR_LIR_MAP_OP_CONTAINS) {
            XrRbcRegister *result = rbc_value_register(stack,activation,access->result);
            if (!result) return XRT_MANAGED_ARGUMENT;
            status = xrt_map_json_get(map,binding.element,key,NULL,&found);
            if (status == XRT_MANAGED_OK) result->bits = found;
        } else {
            RbcValuePayload payload;
            status = rbc_value_payload(module,stack,(RbcValueOrigin){activation,access->result},&payload);
            if (status != XRT_MANAGED_OK) return status;
            if (access->index == XR_LIR_MAP_OP_GET) {
                const XrLirValueHome *home = rbc_value_home(activation->code,access->result);
                const XrtValueImageType *type = &activation->image->types[home->type - 1];
                memset(payload.address, 0, payload.size);
                status = xrt_map_json_get(map,binding.element,key,payload.address+type->nullable_payload,&found);
                if (status == XRT_MANAGED_OK) payload.address[type->nullable_tag] = (uint8_t)found;
            } else {
                status = xrt_map_json_get(map,binding.element,key,payload.address,&found);
            }
        }
        *missing = access->index == XR_LIR_MAP_OP_INDEX && !found;
        return status;
    }

    /* Admission proved a live scalar Map; probe it with the same inline
     * lookup generated C uses. */
    int64_t value = 0;
    bool found = false;
    XrtValueKind kind = rbc_value_kind(module, activation->code, args[0]);
    bool boolean = kind == XRT_VALUE_MAP_STRING_BOOL;
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (boolean) {
        bool bit = false;
        status = xrt_map_bool_get(map, key, &bit, &found);
        if (status != XRT_MANAGED_OK) return status;
        value = bit;
    } else if (kind == XRT_VALUE_MAP_STRING_F64) {
        status = xrt_map_f64_get_bits(map, key, &value, &found);
        if (status != XRT_MANAGED_OK) return status;
    } else found = xrt_map_lookup_i64(&map->managed, key, &value);
    *missing = access->index == XR_LIR_MAP_OP_INDEX && !found;
    if (*missing) return XRT_MANAGED_OK;
    if (access->index == XR_LIR_MAP_OP_GET) {
        RbcValuePayload payload;
        status = rbc_value_payload(module, stack, (RbcValueOrigin){activation, access->result}, &payload);
        if (status != XRT_MANAGED_OK) return status;
        const XrLirValueHome *home = rbc_value_home(activation->code, access->result);
        const XrtValueImageType *type = &activation->image->types[home->type - 1];
        memset(payload.address, 0, payload.size);
        payload.address[type->nullable_tag] = (uint8_t)found;
        if (boolean) payload.address[type->nullable_payload] = (uint8_t)value;
        else memcpy(payload.address + type->nullable_payload, &value, sizeof(value));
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
            xrt_native_managed_failure(status == XRT_MANAGED_OK ? XRT_MANAGED_ARGUMENT : status, source);
    }
    bool missing = false;
    XrtManagedStatus status = rbc_map_read(module, stack, activation, access, (const XrtStringBacking *)keeper, &missing);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, rbc_value_source(module, stack, pc));
    if (missing) xrt_typed_panic(431, rbc_value_source(module, stack, pc));
    return XR_RBC_OK;
}
