/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_array_execute.inc.c - Fixed Array owners and actual binding transactions
 */
static inline bool rbc_value_binding_forward(RbcValueActivation *activation, XrRbcValueAccess access) {
    bool create = access.operation == XR_RBC_VALUE_BINDING_NEW;
    if ((!create && access.operation != XR_RBC_VALUE_BINDING_READ) ||
        !activation->owned_code || !access.index) return false;
    const XrLirValueHomes *homes = activation->code->homes;
    XR_DCHECK(homes && access.index <= homes->event_count, "owned binding events were admitted");
    /* Admission paired this immutable instruction with its release word.
     * Only the current Frame's eligibility to move can vary at execution. */
    if (homes->events[access.index - 1].forwarding_mode != XR_LIR_OWNERSHIP_TRANSFER_MOVE) return false;
    const XrLirHomeBinding *binding = &homes->bindings[create ? access.result : access.source];
    const XrLirValueHome *home = &homes->values[create ? access.source : access.result];
    return xrt_managed_frame_try_forward(activation->frame,activation->payload,&activation->frame_locations,
        (XrtManagedFrameForward){create ? home->first_owner : binding->first_owner,
            create ? home->offset : binding->offset,create ? binding->first_owner : home->first_owner,
            create ? binding->offset : home->offset});
}
static XrtManagedStatus rbc_value_binding_place(const XrRbcModule *module,XrRbcStack *stack,RbcValueOrigin origin,
    XrtExternalOwner *external,XrtPlace *place,uint32_t source) {
    (void)source;
    if (!origin.activation) return XRT_MANAGED_ARGUMENT;
    const XrLirHomeBinding *binding=rbc_value_binding(origin.activation->code,origin.value);
    if (!binding) return XRT_MANAGED_ARGUMENT;
    if (binding->kind==XR_LIR_HOME_BINDING_LOCAL) {
        *place=(XrtPlace){.frame=origin.activation->frame,.slot=binding->first_owner,.nulls=XRT_PLACE_NONNULL};
        return XRT_MANAGED_OK;
    }
    /* A landing Map Cell is its caller's result landing. */
    if (binding->kind==XR_LIR_HOME_BINDING_LANDING)
        return rbc_value_place(rbc_value_origin(origin.activation,binding->source),0,place);
    if (binding->kind==XR_LIR_HOME_BINDING_CELL_PAYLOAD_BORROW) {
        XrtManagedHeader *cell=NULL;
        XrtManagedStatus status=rbc_value_cell_borrow(module,stack,origin.activation,binding->source,&cell);
        *external=(XrtExternalOwner){0};
        if (status==XRT_MANAGED_OK) status=xrt_map_cell_external((XrtMapCell *)cell,external);
        if (status==XRT_MANAGED_OK) *place=(XrtPlace){.external=external,.nulls=XRT_PLACE_NONNULL};
        return status;
    }
    if (binding->kind!=XR_LIR_HOME_BINDING_STATE_BORROW) return XRT_MANAGED_ARGUMENT;
    XrRbcRegister *reference=rbc_value_register(stack,origin.activation,binding->source);
    const XrtValueImage *image=origin.activation->image;
    if (!reference || !reference->state_ref || !image || !binding->type || binding->type>image->type_count ||
        reference->state_ref->kind!=image->types[binding->type-1].kind) return XRT_MANAGED_ARGUMENT;
    if ((reference->state_ref->kind == XRT_VALUE_CLASS || reference->state_ref->kind == XRT_VALUE_ARRAY_INLINE) &&
        reference->state_ref->type != binding->type)
        return XRT_MANAGED_ARGUMENT;
    /* An initializer can reach a later State member through a call; updating
     * it in place reports the same panic as reading it. */
    if (!xrt_module_reference_ready(reference->state_ref->reference)) return XRT_MANAGED_UNINITIALIZED;
    XrtManagedStatus status=xrt_module_external_owner(reference->state_ref->reference,0,external);
    if (status==XRT_MANAGED_OK) *place=(XrtPlace){.external=external,.nulls=XRT_PLACE_NONNULL};
    return status;
}
static XrtManagedStatus rbc_value_array_item(XrRbcStack *stack,RbcValueActivation *activation,
    uint32_t value,XrtBackingArrayKind kind,XrtArrayItem *item) {
    *item=(XrtArrayItem){.kind=kind};
    if (kind==XRT_BACKING_ARRAY_STRING) {
        const XrtStringBacking *string=NULL;
        XrtManagedStatus status=rbc_value_string_borrow(activation,value,&string);
        if (status==XRT_MANAGED_OK) item->value.string=(XrtStringBacking *)string;
        return status;
    }
    XrRbcRegister *scalar=rbc_value_register(stack,activation,value);
    if (!scalar) return XRT_MANAGED_ARGUMENT;
    if (kind==XRT_BACKING_ARRAY_I64) memcpy(&item->value.i64,&scalar->bits,8);
    else if (kind==XRT_BACKING_ARRAY_BOOL || kind==XRT_BACKING_ARRAY_U8) {
        if (kind==XRT_BACKING_ARRAY_BOOL && scalar->bits>1) return XRT_MANAGED_ARGUMENT;
        item->value.u8=(uint8_t)scalar->bits;
    }
    else if (kind==XRT_BACKING_ARRAY_U32) {
        if (scalar->bits>UINT32_MAX) return XRT_MANAGED_ARGUMENT;
        item->value.u32=(uint32_t)scalar->bits;
    }
    else if (kind==XRT_BACKING_ARRAY_F64) memcpy(&item->value.f64,&scalar->bits,sizeof(item->value.f64));
    else if (kind==XRT_BACKING_ARRAY_RUNE) item->value.rune=scalar->bits;
    else item->value.u64=scalar->bits;
    return XRT_MANAGED_OK;
}
static XrtManagedStatus rbc_value_array_new(XrRbcStack *stack,RbcValueActivation *activation,
    XrRbcValueAccess access,const XrtBackingTypes *types,XrtBackingArrayKind kind) {
    size_t stride=kind==XRT_BACKING_ARRAY_RUNE ? sizeof(uint64_t) : xrt_backing_array_stride(kind);
    if (access.count>activation->snapshot_capacity/stride) return XRT_MANAGED_ARGUMENT;
    for (uint32_t p=0;p<access.count;++p) {
        XrtArrayItem item;
        XrtManagedStatus status=rbc_value_array_item(stack,activation,activation->code->arguments[access.first+p],kind,&item);
        if (status!=XRT_MANAGED_OK) return status;
        const void *value=kind==XRT_BACKING_ARRAY_STRING ? (const void *)&item.value.string :
            (kind==XRT_BACKING_ARRAY_BOOL || kind==XRT_BACKING_ARRAY_U8) ? (const void *)&item.value.u8 :
            kind==XRT_BACKING_ARRAY_U32 ? (const void *)&item.value.u32 :
            kind==XRT_BACKING_ARRAY_I64 ? (const void *)&item.value.i64 :
            kind==XRT_BACKING_ARRAY_F64 ? (const void *)&item.value.f64 :
            kind==XRT_BACKING_ARRAY_RUNE ? (const void *)&item.value.rune : (const void *)&item.value.u64;
        memcpy(activation->snapshots+(size_t)p*stride,value,stride);
    }
    size_t slot=rbc_value_home(activation->code,access.result)->first_owner;
    XrtManagedHeader *made=NULL;
    XrtManagedStatus status;
    if (kind==XRT_BACKING_ARRAY_I64) status=xrt_array_backing_i64_create(types,
        (const int64_t *)activation->snapshots,access.count,access.count,&made);
    else if (kind==XRT_BACKING_ARRAY_U8) status=xrt_array_backing_u8_create(types,
        activation->snapshots,access.count,access.count,&made);
    else if (kind==XRT_BACKING_ARRAY_BOOL) status=xrt_array_backing_bool_create(types,
        activation->snapshots,access.count,access.count,&made);
    else if (kind==XRT_BACKING_ARRAY_U64) status=xrt_array_backing_u64_create(types,
        (const uint64_t *)activation->snapshots,access.count,access.count,&made);
    else if (kind==XRT_BACKING_ARRAY_U32) status=xrt_array_backing_u32_create(types,
        (const uint32_t *)activation->snapshots,access.count,access.count,&made);
    else if (kind==XRT_BACKING_ARRAY_F64) status=xrt_array_backing_f64_create(types,
        (const double *)activation->snapshots,access.count,access.count,&made);
    else if (kind==XRT_BACKING_ARRAY_RUNE) status=xrt_array_backing_rune_create(types,
        (const uint64_t *)activation->snapshots,access.count,access.count,&made);
    else status=xrt_array_backing_string_create(types,
        (XrtStringBacking *const *)activation->snapshots,access.count,access.count,&made);
    return rbc_value_store_owner(activation,slot,status,made);
}
static XrtManagedStatus rbc_value_i64_ref_storage(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueOrigin origin, void **storage) {
    if (!origin.activation) return XRT_MANAGED_ARGUMENT;
    if (rbc_value_i64_ref(module, origin.activation->code, origin.value)) {
        RbcValueActivation *parent = origin.activation->previous;
        int64_t *address = parent && rbc_guard_armed(parent->guard) ? parent->guard->write.value : NULL;
        if (address && origin.activation->code->parameters[0] == origin.value &&
            origin.activation->borrowed_parameters[0] == (const uint8_t *)address) {
            *storage = address;
            return XRT_MANAGED_OK;
        }
    }
    XrRbcRegister *reference=rbc_value_register(stack,origin.activation,origin.value);
    if (!reference) return XRT_MANAGED_ARGUMENT;
    const XrRbcFunction *function=&module->functions[origin.activation->function];
    if (rbc_value_scalar(origin.activation->code,function,origin.value,XR_RBC_I64_BINDING)) {
        XrRbcRegister *cell=xr_rbc_cell(stack,module,reference->bits,XR_RBC_BITS);
        if (!cell) return XRT_MANAGED_ARGUMENT;
        *storage = &cell->bits;
        return XRT_MANAGED_OK;
    }
    if (!rbc_value_scalar(origin.activation->code,function,origin.value,XR_RBC_STATE_REF)) return XRT_MANAGED_ARGUMENT;
    const XrtModuleAccess *state=reference->state_ref;
    if (!state || state->kind!=XRT_VALUE_I64 || !state->is_mutable || !state->payload) return XRT_MANAGED_ARGUMENT;
    if (!xrt_module_reference_ready(state->reference)) return XRT_MANAGED_UNINITIALIZED;
    *storage = state->payload;
    return XRT_MANAGED_OK;
}

static XrtManagedStatus rbc_value_i64_ref_step(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,RbcValueOrigin origin,XrRbcValueAccess access) {
    bool read=access.operation==XR_RBC_VALUE_BINDING_READ;
    if (!read && access.operation!=XR_RBC_VALUE_BINDING_WRITE) return XRT_MANAGED_ARGUMENT;
    XrRbcRegister *value=rbc_value_register(stack,activation,read ? access.result : access.other);
    if (!value) return XRT_MANAGED_ARGUMENT;
    void *storage = NULL;
    XrtManagedStatus status = rbc_value_i64_ref_storage(module,stack,origin,&storage);
    if (status != XRT_MANAGED_OK) return status;
    if (read) memcpy(&value->bits,storage,sizeof(value->bits));
    else memcpy(storage,&value->bits,sizeof(value->bits));
    return XRT_MANAGED_OK;
}
static XrtManagedStatus rbc_value_binding_step(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,XrRbcValueAccess access,uint32_t source) {
    uint32_t binding=access.operation==XR_RBC_VALUE_BINDING_NEW ? access.result : access.source;
    RbcValueOrigin origin=rbc_value_origin(activation,binding);
    if (rbc_value_i64_ref(module,activation->code,binding))
        return rbc_value_i64_ref_step(module,stack,activation,origin,access);
    XrtExternalOwner external; XrtPlace place,other;
    XrtManagedStatus status=rbc_value_binding_place(module,stack,origin,&external,&place,source);
    if (status!=XRT_MANAGED_OK) return status;
    if (access.operation==XR_RBC_VALUE_BINDING_DROP) return xrt_managed_slot_drop(place.frame,place.slot);
    bool read=access.operation==XR_RBC_VALUE_BINDING_READ;
    uint32_t value=read ? access.result : access.operation==XR_RBC_VALUE_BINDING_NEW ? access.source : access.other;
    XrtValueKind kind=rbc_value_kind(module,activation->code,binding);
    const XrLirValueHome *input=rbc_value_home(activation->code,value);
    if (!read && (input->parameter || input->literal_borrow)) {
        const XrtManagedHeader *borrowed=NULL;
        if (kind==XRT_VALUE_STRING) {
            const XrtStringBacking *string=NULL;
            status=rbc_value_string_borrow(activation,value,&string); borrowed=(const XrtManagedHeader *)string;
        } else if (kind==XRT_VALUE_SET_I64) {
            const XrtSetBacking *set=NULL;
            status=rbc_value_set_borrow(module,activation,value,&set); borrowed=(const XrtManagedHeader *)set;
        } else if (rbc_value_map(module,activation->code,value,false)) {
            const XrtMapBacking *map=NULL;
            status=rbc_value_map_borrow(module,activation,value,&map); borrowed=(const XrtManagedHeader *)map;
        } else {
            RbcValueOrigin from=rbc_value_origin(activation,value);
            status=rbc_value_borrow_header(from,from.activation ?
                rbc_value_home(from.activation->code,from.value) : NULL,&borrowed);
        }
        return status==XRT_MANAGED_OK ? xrt_place_copy_borrowed(place,borrowed) : status;
    }
    RbcValueOrigin from=read ? (RbcValueOrigin){activation,value} : rbc_value_origin(activation,value);
    status=rbc_value_place(from,0,&other);
    if (status!=XRT_MANAGED_OK) return status;
    /* Storage can start empty, and the release of a binding that some way
     * emptied before finds nothing. */
    if (input->vacant) place.nulls=XRT_PLACE_NULLABLE;
    if (read && access.index && activation->code->homes->events[access.index-1].transfer_mode==XR_LIR_OWNERSHIP_TRANSFER_MOVE)
        return xrt_place_move_replace(other,place,NULL);
    return xrt_place_copy_replace(read ? other : place,read ? place : other,NULL);
}
static XrtManagedStatus rbc_value_string_binding_append(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,XrRbcValueAccess access,uint32_t source) {
    XrtExternalOwner external; XrtPlace place;
    XrtManagedStatus status=rbc_value_binding_place(module,stack,rbc_value_origin(activation,access.source),&external,&place,source);
    const XrtStringBacking *suffix=NULL;
    if (status==XRT_MANAGED_OK) status=rbc_value_string_borrow(activation,access.other,&suffix);
    if (status!=XRT_MANAGED_OK) return status;
    return xrt_native_string_append_place(place,suffix,source);
}
static XrtManagedStatus rbc_value_inline_array_plan(XrRbcStack *stack, uint32_t type, XrtBoundInlineArray *array) {
    return stack->layout ? xrt_module_layout_inline_array(stack->layout, type, array) :
        xrt_value_image_inline_array(rbc_value_plan_owner(stack)->plans, type, array);
}
static XrtManagedStatus rbc_value_inline_edit(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, const uint32_t *args, uint32_t source) {
    const XrLirHomeBinding *receiver = rbc_value_binding(activation->code, args[0]);
    uint32_t element = activation->image->types[receiver->type - 1].element;
    const XrtValueImageType *row = &activation->image->types[element - 1];
    bool json = xrt_value_image_json_scalar(row);
    bool setting = access.index == XR_LIR_ARRAY_OP_SET;
    int64_t index = 0;
    if (setting) {
        XrRbcRegister *at = rbc_value_register(stack, activation, args[1]);
        if (!at) return XRT_MANAGED_ARGUMENT;
        memcpy(&index, &at->bits, sizeof(index));
    }
    uint64_t snapshot[2];
    XrtJsonArrayInputs input = {0};
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (json) {
        /* The pinned row survives a first element lookup that runs provider code. */
        status = rbc_value_inline_pack(module, stack, activation, args[setting ? 2 : 1],
            element, (uint8_t *)snapshot);
        if (status == XRT_MANAGED_OK) status = xrt_array_json_inputs_pin(snapshot, 1, &input);
    }

    XrtBoundInlineArray array = {0};
    if (status == XRT_MANAGED_OK) status = rbc_value_plan_set(module, stack);
    if (status == XRT_MANAGED_OK)
        status = rbc_value_inline_array_plan(stack, receiver->type, &array);
    XrtExternalOwner external;
    XrtPlace binding = {0};
    if (status == XRT_MANAGED_OK) status = rbc_value_binding_place(module, stack,
        rbc_value_origin(activation, args[0]), &external, &binding, source);
    if (json) {
        if (status == XRT_MANAGED_OK)
            status = xrt_array_backing_json_edit_pinned(binding, array.ops, &input, setting, index);
        xrt_array_json_inputs_drop(&input);
        if (setting && status == XRT_MANAGED_BOUNDS) xrt_fatal_place_index(&binding, source, index);
        return status;
    }
    if (status != XRT_MANAGED_OK) return status;
    if (setting && (row->kind == XRT_VALUE_RECORD || row->kind == XRT_VALUE_SUM)) {
        if (row->size > activation->snapshot_capacity) return XRT_MANAGED_ARGUMENT;
        status = rbc_value_inline_pack(module, stack, activation, args[2], element, activation->snapshots);
        if (status != XRT_MANAGED_OK) return status;
        status = xrt_array_backing_inline_aggregate_set(binding, array.ops, array.element, index, activation->snapshots);
        if (status == XRT_MANAGED_BOUNDS) xrt_fatal_place_index(&binding, source, index);
        return status;
    }
    if (!setting && (xrt_value_kind_has_fields(row->kind) || xrt_value_kind_is_scalar_map(row->kind) ||
        xrt_value_image_nested_array_element(activation->image, element - 1) ||
        row->kind == XRT_VALUE_SUM || row->kind == XRT_VALUE_NULLABLE)) {
        if (row->size > activation->snapshot_capacity) return XRT_MANAGED_ARGUMENT;
        status = rbc_value_inline_pack(module, stack, activation, args[1], element, activation->snapshots);
        if (status != XRT_MANAGED_OK) return status;
        return xrt_array_backing_inline_aggregate_append(binding, array.ops, array.element, activation->snapshots);
    }

    const uint32_t item_arg = args[setting ? 2 : 1];
    const XrtManagedHeader *item = NULL;
    if (xrt_value_kind_is_scalar_map(row->kind)) {
        const XrtMapBacking *map = NULL;
        status = rbc_value_map_borrow(module, activation, item_arg, &map);
        item = (const XrtManagedHeader *)map;
    } else {
        RbcValueOrigin origin = rbc_value_origin(activation, item_arg);
        const XrLirValueHome *home = origin.activation ? rbc_value_home(origin.activation->code, origin.value) : NULL;
        status = rbc_value_borrow_header(origin, home, &item);
    }
    if (status != XRT_MANAGED_OK) return status;

    if (setting) {
        status = xrt_array_backing_inline_nested_set(binding, array.ops, index, (XrtManagedHeader *)item);
        if (status == XRT_MANAGED_BOUNDS) xrt_fatal_place_index(&binding, source, index);
        return status;
    }
    return xrt_array_backing_inline_class_append(binding, array.ops, array.element, (XrtManagedHeader *)item);
}

static XrtManagedStatus rbc_value_array_inline(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,XrRbcValueAccess access,const uint32_t *args, uint32_t source) {
    bool sized=access.index==XR_LIR_ARRAY_OP_WITH_CAPACITY;
    bool create=access.index==XR_LIR_ARRAY_OP_NEW || sized;
    const XrLirValueHome *home=rbc_value_home(activation->code,create ? access.result : args[0]);
    uint32_t element=activation->image->types[home->type-1].element;
    const XrtManagedHeader *owner = NULL;
    if (!create) {
        RbcValueOrigin origin = rbc_value_origin(activation, args[0]);
        const XrLirValueHome *borrow = origin.activation ? rbc_value_home(origin.activation->code, origin.value) : NULL;
        XrtManagedStatus status = rbc_value_borrow_header(origin, borrow, &owner);
        if (status != XRT_MANAGED_OK) return status;
    }
    if (access.index == XR_LIR_ARRAY_OP_LEN || access.index == XR_LIR_ARRAY_OP_CAPACITY) {
        XrRbcRegister *output=rbc_value_register(stack,activation,access.result);
        const XrtArrayBacking *array=(const XrtArrayBacking *)owner;
        if (!output) return XRT_MANAGED_ARGUMENT;
        if (access.index == XR_LIR_ARRAY_OP_CAPACITY && array->length > array->capacity) return XRT_MANAGED_ARGUMENT;
        size_t extent = access.index == XR_LIR_ARRAY_OP_LEN ? array->length : array->capacity;
        if (extent > INT64_MAX) return XRT_MANAGED_OVERFLOW;
        output->bits = extent;
        return XRT_MANAGED_OK;
    }
    int64_t capacity=0;
    if (sized) {
        const XrRbcRegister *wanted=rbc_value_register(stack,activation,args[0]);
        if (!wanted) return XRT_MANAGED_ARGUMENT;
        memcpy(&capacity,&wanted->bits,sizeof(capacity));
        if (capacity<0) return XRT_MANAGED_BOUNDS;
        if ((uint64_t)capacity>SIZE_MAX) return XRT_MANAGED_OVERFLOW;
    }
    XrtBoundInlineArray binding={0};
    XrtManagedStatus status=rbc_value_plan_set(module,stack);
    if (status==XRT_MANAGED_OK)
        status=stack->layout ? xrt_module_layout_inline_array(stack->layout,home->type,&binding) :
            xrt_value_image_inline_array(rbc_value_plan_owner(stack)->plans,home->type,&binding);
    if (status!=XRT_MANAGED_OK) return status;
    if (sized) {
        XrtManagedHeader *made=NULL;
        status=xrt_array_backing_inline_create(binding.ops,NULL,0,(size_t)capacity,&made);
        return rbc_value_store_owner(activation,home->first_owner,status,made);
    }
    if (create) {
        size_t stride=activation->image->types[element-1].size;
        if (access.count>activation->snapshot_capacity/stride) return XRT_MANAGED_ARGUMENT;
        for (uint32_t p=0;p<access.count && status==XRT_MANAGED_OK;++p)
            status=rbc_value_inline_pack(module,stack,activation,args[p],element,activation->snapshots+(size_t)p*stride);
        XrtManagedHeader *made=NULL;
        if (status==XRT_MANAGED_OK)
            status=xrt_array_backing_inline_create(binding.ops,activation->snapshots,access.count,access.count,&made);
        return rbc_value_store_owner(activation,home->first_owner,status,made);
    }
    if (access.index!=XR_LIR_ARRAY_OP_GET) return XRT_MANAGED_ARGUMENT;
    XrRbcRegister *index=rbc_value_register(stack,activation,args[1]);
    if (!index) return XRT_MANAGED_ARGUMENT;
    int64_t at; memcpy(&at,&index->bits,sizeof(at));
    const void *row=NULL;
    status=xrt_array_backing_inline_at((const XrtArrayBacking *)owner,binding.element,at,&row);
    if (status == XRT_MANAGED_BOUNDS)
        xrt_fatal_index(xrt_exec_current(), source, at, ((const XrtArrayBacking *)owner)->length);
    return status==XRT_MANAGED_OK ? rbc_value_inline_extract(module,stack,activation,access.result,element,row) : status;
}
/* Set, push, byte append and byte repeat through the binding's place: every
 * element kind and capacity. */
static XrtManagedStatus rbc_value_array_binding_update(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,XrRbcValueAccess access,XrtBackingArrayKind kind,uint32_t source) {
    const bool append=access.index==XR_LIR_ARRAY_OP_APPEND_BYTES, repeat=access.index==XR_LIR_ARRAY_OP_REPEAT_BYTES;
    const XrtBackingTypes *types=NULL;
    XrtManagedStatus status=xrt_native_values_backings(xrt_value_root_current(source),&types);
    if (status!=XRT_MANAGED_OK) return status;
    activation->backings_ready=true;
    const uint32_t *args=rbc_value_arguments(activation->code,access);
    XrtExternalOwner external; XrtPlace binding;
    status=rbc_value_binding_place(module,stack,rbc_value_origin(activation,args[0]),&external,&binding,source);
    XrtArrayUpdate update={.operation=append ? XRT_ARRAY_UPDATE_APPEND_BYTES : repeat ? XRT_ARRAY_UPDATE_REPEAT_BYTES :
        access.index==XR_LIR_ARRAY_OP_SET ? XRT_ARRAY_UPDATE_SET : XRT_ARRAY_UPDATE_PUSH,
        .item={.kind=kind}};
    if (status==XRT_MANAGED_OK && append)
        status=rbc_value_array_borrow(stack,activation,args[1],&update.item.value.bytes);
    else if (status==XRT_MANAGED_OK && repeat) {
        XrRbcRegister *count=rbc_value_register(stack,activation,args[2]);
        if (!count) return XRT_MANAGED_ARGUMENT;
        update.item.value.i64=xr_rbc_signed(count->bits);
    } else if (status==XRT_MANAGED_OK)
        status=rbc_value_array_item(stack,activation,args[access.count-1],kind,&update.item);
    if (repeat || access.index==XR_LIR_ARRAY_OP_SET) {
        XrRbcRegister *index=rbc_value_register(stack,activation,args[1]);
        if (!index) return XRT_MANAGED_ARGUMENT;
        memcpy(&update.index,&index->bits,8);
    }
    if (status != XRT_MANAGED_OK) return status;
    status=xrt_array_update_place(binding,kind,types,&update);
    if (repeat) xrt_fatal_byte_repeat(status, source);
    if (status == XRT_MANAGED_BOUNDS && update.operation == XRT_ARRAY_UPDATE_SET)
        xrt_fatal_place_index(&binding, source, update.index);
    return status;
}
/* Hold and unhold transfer one owner between SSA homes; along a stationary
 * chain both name one slot and nothing moves. Neither copies: a held write
 * that finds its owner shared, its index out of bounds or no spare capacity
 * completes here through the ordinary copy-on-write update of the owner's
 * home, reading its operands from the held word right before this one. The
 * view register only borrows the backing that is current afterwards. */
static XrtManagedStatus rbc_value_array_held(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,XrRbcValueAccess access,size_t pc,uint32_t source) {
    bool write=access.operation==XR_RBC_VALUE_ARRAY_HELD_WRITE;
    XrtBackingArrayKind kind=xrt_backing_array_kind_from_value(rbc_value_kind(module,activation->code,access.source));
    if ((unsigned)kind>=XRT_BACKING_ARRAY_COUNT || kind==XRT_BACKING_ARRAY_STRING) return XRT_MANAGED_ARGUMENT;
    uint32_t owner=write ? access.source : access.result;
    const XrLirValueHome *home=rbc_value_home(activation->code,owner);
    /* A landing owner lives in its caller's home. */
    RbcValueOrigin origin_owner=rbc_value_origin(activation,owner);
    if (!origin_owner.activation) return XRT_MANAGED_ARGUMENT;
    XrtPlace place;
    XrtManagedStatus status=rbc_value_place(origin_owner,0,&place);
    if (status!=XRT_MANAGED_OK) return status;
    if (!write && rbc_value_home(activation->code,access.source)->first_owner!=home->first_owner) {
        XrtPlace origin;
        status=rbc_value_place(rbc_value_origin(activation,access.source),0,&origin);
        if (status==XRT_MANAGED_OK) status=xrt_place_move_replace(place,origin,NULL);
        if (status!=XRT_MANAGED_OK) return status;
    }
    if (access.operation==XR_RBC_VALUE_ARRAY_UNHOLD) return XRT_MANAGED_OK;
    const XrRbcFrame *frame=&stack->frames[activation->depth-1];
    XrRbcRegister *registers=stack->slots+frame->base;
    if (write) {
        const XrRbcFunction *function=&module->functions[frame->function];
        if (pc<2 || pc>function->code_count) return XRT_MANAGED_ARGUMENT;
        uint32_t word=function->code[pc-2], op=xr_rbc_word_op(word);
        bool set=op==XR_RBC_ARRAY_HELD_SET || op==XR_RBC_ARRAY_HELD_SET_U8;
        const XrtBackingTypes *types=NULL;
        status=xrt_native_values_backings(xrt_value_root_current(source),&types);
        if (status!=XRT_MANAGED_OK) return status;
        activation->backings_ready=true;
        uint64_t bits=registers[set ? word>>24 : (word>>16)&255u].bits;
        XrtArrayUpdate update={.operation=set ? XRT_ARRAY_UPDATE_SET : XRT_ARRAY_UPDATE_PUSH,.item={.kind=kind}};
        if (set) memcpy(&update.index,&registers[(word>>16)&255u].bits,sizeof(update.index));
        if (kind==XRT_BACKING_ARRAY_U8) update.item.value.u8=(uint8_t)bits;
        else if (kind==XRT_BACKING_ARRAY_F64) memcpy(&update.item.value.f64,&bits,sizeof(bits));
        else if (kind==XRT_BACKING_ARRAY_U64) update.item.value.u64=bits;
        else memcpy(&update.item.value.i64,&bits,sizeof(bits));
        if (!place.frame || place.external) return XRT_MANAGED_ARGUMENT;
        XrtPlaceUpdate receiver={0};
        status=xrt_place_update_begin(place,&receiver);
        if (status!=XRT_MANAGED_OK) return status;
        status=xrt_array_held_update_owner(receiver.domain.owner,kind,types,&update);
        xrt_place_update_end(&receiver);
        if (set && status == XRT_MANAGED_BOUNDS) xrt_fatal_place_index(&place, source, update.index);
        if (status!=XRT_MANAGED_OK) return status;
    }
    const XrtManagedHeader *header=NULL;
    status=xrt_place_borrow(place,&header);
    if (status!=XRT_MANAGED_OK) return status;
    registers[access.window].array=(XrtManagedHeader *)header;
    return XRT_MANAGED_OK;
}
/* A held String keeps its backing fields current, so its owner home is
 * always an ordinary String; holding only proves the absence of aliases. A
 * landing String lives in its caller's home, staging included. */
static XrtManagedStatus rbc_value_string_held(RbcValueActivation *activation,XrRbcValueAccess access,uint32_t source) {
    bool append=access.operation==XR_RBC_VALUE_STRING_HELD_APPEND;
    uint32_t owner=append ? access.source : access.result;
    const XrLirValueHome *home=rbc_value_home(activation->code,owner);
    RbcValueOrigin origin_owner=rbc_value_origin(activation,owner);
    if (!origin_owner.activation) return XRT_MANAGED_ARGUMENT;
    XrtPlace place;
    XrtManagedStatus status=rbc_value_place(origin_owner,0,&place);
    if (status!=XRT_MANAGED_OK) return status;
    if (!append) {
        if (rbc_value_home(activation->code,access.source)->first_owner==home->first_owner) return XRT_MANAGED_OK;
        XrtPlace origin;
        status=rbc_value_place(rbc_value_origin(activation,access.source),0,&origin);
        return status==XRT_MANAGED_OK ? xrt_place_move_replace(place,origin,NULL) : status;
    }
    const XrtStringBacking *suffix=NULL;
    const XrtManagedHeader *header=NULL;
    status=rbc_value_string_borrow(activation,access.other,&suffix);
    if (status==XRT_MANAGED_OK) status=xrt_place_borrow(place,&header);
    if (status!=XRT_MANAGED_OK) return status;
    XrtStringBacking *text=(XrtStringBacking *)header;
    if (xr_signed_rc_read(&text->managed.references)==1 && suffix->length<text->capacity-text->length) {
        memcpy(text->bytes+text->length,suffix->bytes,suffix->length);
        text->length+=suffix->length;
        text->runes+=suffix->runes;
        text->bytes[text->length]=0;
        atomic_store_explicit(&text->cached_hash,0,memory_order_relaxed);
        return XRT_MANAGED_OK;
    }
    const XrtBackingTypes *types=NULL;
    status=xrt_native_values_backings(xrt_value_root_current(source),&types);
    if (status!=XRT_MANAGED_OK) return status;
    activation->backings_ready=true;
    return xrt_string_backing_append_place(place,types,suffix);
}
static XrtManagedStatus rbc_task_array_step(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, const uint32_t *args, XrtValueKind kind, uint32_t source) {
    if (access.index==XR_LIR_ARRAY_OP_NEW) {
        const XrLirValueHome *home=rbc_value_home(activation->code,access.result);
        if (access.count>activation->snapshot_capacity/sizeof(XrtTaskHandle)) return XRT_MANAGED_ARGUMENT;
        XrtTaskHandle *items=(XrtTaskHandle *)activation->snapshots;
        for (uint32_t p=0; p<access.count; ++p) {
            XrRbcRegister *reg=rbc_value_register(stack,activation,args[p]);
            if (!reg) return XRT_MANAGED_ARGUMENT;
            items[p]=xr_rbc_task(reg->bits);
        }
        XrtManagedHeader *made=NULL;
        XrtManagedStatus status=xrt_native_task_array_create_checked(kind,items,access.count,&made);
        return rbc_value_store_owner(activation,home->first_owner,status,made);
    }
    RbcValueOrigin origin=rbc_value_origin(activation,args[0]);
    XrtPlace place={0};
    if (access.index==XR_LIR_ARRAY_OP_PUSH) {
        XrtExternalOwner external;
        XrtManagedStatus status=rbc_value_binding_place(module,stack,origin,&external,&place,source);
        if (status!=XRT_MANAGED_OK) return status;
        XrRbcRegister *item=rbc_value_register(stack,activation,args[1]);
        if (!item) return XRT_MANAGED_ARGUMENT;
        return xrt_native_task_array_push_checked(place,xr_rbc_task(item->bits));
    }
    const XrtManagedHeader *owner=NULL;
    XrtManagedStatus status=rbc_value_borrow_header(origin,origin.activation ?
        rbc_value_home(origin.activation->code,origin.value) : NULL,&owner);
    if (status!=XRT_MANAGED_OK) return status;
    XrRbcRegister *result=rbc_value_register(stack,activation,access.result);
    if (!result) return XRT_MANAGED_ARGUMENT;
    if (access.index==XR_LIR_ARRAY_OP_LEN) {
        result->bits=(uint64_t)xrt_native_task_array_length(owner,source);
        return XRT_MANAGED_OK;
    }
    status = rbc_reserve_frame_task(stack);
    if (status != XRT_MANAGED_OK) return status;
    uint32_t slot = activation->code->locations[access.result].index;
    if (access.index==XR_LIR_ARRAY_OP_TASK_FIRST || access.index==XR_LIR_ARRAY_OP_TASK_ALL_I64) {
        XrtTaskHandle task=0;
        status=access.index==XR_LIR_ARRAY_OP_TASK_FIRST ? xrt_native_task_first_checked((XrtManagedHeader *)owner,source,&task) :
            xrt_native_task_all_i64_checked((XrtManagedHeader *)owner,source,&task);
        if (status==XRT_MANAGED_OK) {
            rbc_record_frame_task(stack, activation->code, slot, task);
            result->bits=xr_rbc_task_bits(task);
            stack->scheduler=xrt_execution_tasks();
        }
        return status;
    }
    if (access.index!=XR_LIR_ARRAY_OP_GET) return XRT_MANAGED_ARGUMENT;
    XrRbcRegister *index=rbc_value_register(stack,activation,args[1]);
    if (!index) return XRT_MANAGED_ARGUMENT;
    int64_t at;
    memcpy(&at,&index->bits,sizeof(at));
    XrtTaskHandle task = 0;
    status = xrt_native_task_array_get_checked(owner, at, &task);
    if (status == XRT_MANAGED_BOUNDS)
        xrt_fatal_index(xrt_exec_current(), source, at, (uint64_t)xrt_native_task_array_length(owner, source));
    if (status != XRT_MANAGED_OK) return status;
    rbc_record_frame_task(stack, activation->code, slot, task);
    result->bits=xr_rbc_task_bits(task);
    if (!stack->scheduler) stack->scheduler=xrt_execution_tasks();
    return XRT_MANAGED_OK;
}

static XrtManagedStatus rbc_value_array_borrow(XrRbcStack *stack, RbcValueActivation *activation,
    uint32_t value, const XrtManagedHeader **header) {
    const XrLirValueHome *home = rbc_value_home(activation->code, value);
    if (home->module_array_slot) {
        const XrRbcRegister *borrow = rbc_value_register(stack, activation, value);
        *header = borrow ? borrow->array : NULL;
        return *header ? XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT;
    }
    RbcValueOrigin origin = rbc_value_origin(activation,value);
    return rbc_value_borrow_header(origin, origin.activation ?
        rbc_value_home(origin.activation->code,origin.value) : NULL, header);
}

/* The two edits that need no row: one leaves an empty owner in a row, the
 * other removes rows. */
static XrtManagedStatus rbc_value_array_retire(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, XrtValueKind value_kind, uint32_t source) {
    const uint32_t *args = rbc_value_arguments(activation->code, access);
    const bool rows = value_kind == XRT_VALUE_ARRAY_INLINE;
    const XrtBackingArrayKind kind = xrt_backing_array_kind_from_value(value_kind);
    XrtExternalOwner external;
    XrtPlace binding;
    XrtManagedOps *ops = NULL;
    int64_t at[2] = {0};
    if (!rows && (unsigned)kind >= XRT_BACKING_ARRAY_COUNT) return XRT_MANAGED_ARGUMENT;
    for (uint32_t p = 1; p < access.count; ++p) {
        XrRbcRegister *number = rbc_value_register(stack, activation, args[p]);
        if (!number) return XRT_MANAGED_ARGUMENT;
        memcpy(&at[p - 1], &number->bits, sizeof(at[0]));
    }
    XrtManagedStatus status = rbc_value_binding_place(module, stack, rbc_value_origin(activation, args[0]),
        &external, &binding, source);
    if (status == XRT_MANAGED_OK && rows) {
        const XrLirHomeBinding *receiver = rbc_value_binding(activation->code, args[0]);
        XrtBoundInlineArray array = {0};
        status = rbc_value_plan_set(module, stack);
        if (status == XRT_MANAGED_OK) status = rbc_value_inline_array_plan(stack, receiver->type, &array);
        ops = array.ops;
    } else if (status == XRT_MANAGED_OK) {
        const XrtBackingTypes *types = NULL;
        status = xrt_native_values_backings(xrt_value_root_current(source), &types);
        if (status == XRT_MANAGED_OK) ops = types->arrays[kind];
        activation->backings_ready |= status == XRT_MANAGED_OK;
    }
    if (status != XRT_MANAGED_OK) return status;
    if (access.index == XR_LIR_ARRAY_OP_CUT) return xrt_array_backing_cut(binding, ops, kind, at[0], at[1]);
    status = xrt_array_backing_vacate(binding, ops, at[0]);
    if (status == XRT_MANAGED_BOUNDS) xrt_fatal_place_index(&binding, source, at[0]);
    return status;
}

static XrtManagedStatus rbc_value_array_step(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,XrRbcValueAccess access,uint32_t source) {
    if (access.operation!=XR_RBC_VALUE_ARRAY) return rbc_value_binding_step(module,stack,activation,access,source);
    const uint32_t *args=rbc_value_arguments(activation->code,access);
    bool create=access.index==XR_LIR_ARRAY_OP_NEW || access.index==XR_LIR_ARRAY_OP_REPEAT ||
        access.index==XR_LIR_ARRAY_OP_COPY_STRING_BYTES || access.index==XR_LIR_ARRAY_OP_WITH_CAPACITY;
    XrtValueKind value_kind=rbc_value_kind(module,activation->code,create ? access.result : args[0]);
    if (xrt_value_kind_is_task_array(value_kind)) return rbc_task_array_step(module,stack,activation,access,args,value_kind,source);
    if (access.index == XR_LIR_ARRAY_OP_VACATE || access.index == XR_LIR_ARRAY_OP_CUT)
        return rbc_value_array_retire(module, stack, activation, access, value_kind, source);
    if (value_kind == XRT_VALUE_ARRAY_INLINE) {
        if (access.index == XR_LIR_ARRAY_OP_PUSH || access.index == XR_LIR_ARRAY_OP_SET)
            return rbc_value_inline_edit(module, stack, activation, access, args, source);
        return rbc_value_array_inline(module, stack, activation, access, args, source);
    }
    XrtBackingArrayKind kind=xrt_backing_array_kind_from_value(value_kind);
    if ((unsigned)kind>=XRT_BACKING_ARRAY_COUNT) return XRT_MANAGED_ARGUMENT;
    bool update_binding=xr_lir_array_binding_update((XrLirArrayOperation)access.index);
    if (update_binding) return rbc_value_array_binding_update(module,stack,activation,access,kind,source);
    /* A negative length fails before even a first-use backing allocation. */
    int64_t length = 0;
    if (access.index == XR_LIR_ARRAY_OP_REPEAT || access.index == XR_LIR_ARRAY_OP_WITH_CAPACITY ||
        access.index == XR_LIR_ARRAY_OP_RESERVE) {
        XrRbcRegister *size = rbc_value_register(stack, activation, args[access.index == XR_LIR_ARRAY_OP_RESERVE ? 1 : 0]);
        if (!size) return XRT_MANAGED_ARGUMENT;
        memcpy(&length, &size->bits, sizeof(length));
        if (length < 0) return XRT_MANAGED_BOUNDS;
    }
    const XrtBackingTypes *types=NULL;
    if (create || access.index==XR_LIR_ARRAY_OP_DISPLAY || access.index==XR_LIR_ARRAY_OP_RESERVE) {
        XrtManagedStatus status=xrt_native_values_backings(xrt_value_root_current(source),&types);
        if (status!=XRT_MANAGED_OK) return status;
        activation->backings_ready=true;
    }
    const XrLirValueHome *result=rbc_value_home(activation->code,access.result);
    if (create) {
        XrtManagedStatus status;
        if (access.index==XR_LIR_ARRAY_OP_NEW) status=rbc_value_array_new(stack,activation,access,types,kind);
        else if (access.index==XR_LIR_ARRAY_OP_COPY_STRING_BYTES) {
            const XrtStringBacking *string = NULL;
            status = rbc_value_string_borrow(activation,args[0],&string);
            XrtManagedHeader *made=NULL;
            if (status==XRT_MANAGED_OK) status=xrt_string_backing_copy_bytes_create(types,string,&made);
            status=rbc_value_store_owner(activation,result->first_owner,status,made);
        } else if (access.index==XR_LIR_ARRAY_OP_WITH_CAPACITY) {
            XrtManagedHeader *made = NULL;
            status = xrt_array_backing_with_capacity_create(types, kind, length, &made);
            return rbc_value_store_owner(activation, result->first_owner, status, made);
        } else {
            XrtArrayItem item;
            status=rbc_value_array_item(stack,activation,args[1],kind,&item);
            XrtManagedHeader *made=NULL;
            if (status==XRT_MANAGED_OK) status=xrt_array_backing_repeat_create(types,&item,length,&made);
            status=rbc_value_store_owner(activation,result->first_owner,status,made);
        }
        return status;
    }
    const XrtManagedHeader *header = NULL;
    XrtManagedStatus status = rbc_value_array_borrow(stack,activation,args[0],&header);
    if (status!=XRT_MANAGED_OK) return status;
    const XrtArrayBacking *array=(const XrtArrayBacking *)header;
    if (access.index==XR_LIR_ARRAY_OP_DISPLAY) {
        XrtManagedHeader *made=NULL;
        status=xrt_array_backing_display_create(types,array,kind,&made);
        return rbc_value_store_owner(activation,result->first_owner,status,made);
    }
    XrRbcRegister *output=rbc_value_register(stack,activation,access.result);
    if (access.index==XR_LIR_ARRAY_OP_LEN) {
        if (!output) return XRT_MANAGED_ARGUMENT;
        if (array->length>INT64_MAX) return XRT_MANAGED_OVERFLOW;
        output->bits=(uint64_t)array->length; return XRT_MANAGED_OK;
    }
    if (access.index==XR_LIR_ARRAY_OP_CAPACITY) {
        if (!output) return XRT_MANAGED_ARGUMENT;
        output->bits=(uint64_t)xrt_native_array_capacity(header,kind,source);
        return XRT_MANAGED_OK;
    }
    if (access.index==XR_LIR_ARRAY_OP_RESERVE) {
        XrtManagedHeader *made = NULL;
        status = xrt_array_backing_reserve_create(types, kind, header, length, &made);
        return rbc_value_store_owner(activation, result->first_owner, status, made);
    }
    XrRbcRegister *index=rbc_value_register(stack,activation,args[1]); XrtArrayItem item;
    if (!index) return XRT_MANAGED_ARGUMENT;
    int64_t at; memcpy(&at,&index->bits,sizeof(at));
    status=xrt_array_backing_get(array,kind,at,&item);
    if (status == XRT_MANAGED_BOUNDS) xrt_fatal_index(xrt_exec_current(), source, at, array->length);
    if (status!=XRT_MANAGED_OK) return status;
    if (kind==XRT_BACKING_ARRAY_STRING) {
        XrtManagedHeader *copy=&item.value.string->managed;
        if (!xrt_managed_retain(copy)) return XRT_MANAGED_REFCOUNT;
        return rbc_value_store_owner(activation,result->first_owner,XRT_MANAGED_OK,copy);
    }
    if (!output) return XRT_MANAGED_ARGUMENT;
    if (kind==XRT_BACKING_ARRAY_F64) memcpy(&output->bits,&item.value.f64,sizeof(item.value.f64));
    else if (kind==XRT_BACKING_ARRAY_BOOL || kind==XRT_BACKING_ARRAY_U8) output->bits=item.value.u8;
    else if (kind==XRT_BACKING_ARRAY_RUNE) output->bits=item.value.rune;
    else if (kind==XRT_BACKING_ARRAY_U32) output->bits=item.value.u32;
    else output->bits=kind==XRT_BACKING_ARRAY_U64 ? item.value.u64 : (uint64_t)item.value.i64;
    return XRT_MANAGED_OK;
}
