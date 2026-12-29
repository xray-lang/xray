/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_slice_execute.inc.c - Borrowed windows over common Frame keepers
 */
/* Only a frame place or a published module slot outlives register relocation.
 * Both carry the densely packed bytes described by the execution's fixed plan. */
static XrtManagedStatus rbc_value_fixed_window(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, const XrtInlineValueHome *destination,
    int64_t start, int64_t limit) {
    const XrtValuePlan *fixed = NULL;
    XrtManagedStatus status = rbc_value_image_plan(module, stack, access.other, &fixed);
    if (status != XRT_MANAGED_OK) return status;
    uint32_t from = rbc_value_arguments(activation->code, access)[0];
    const void *data = NULL;
    if (access.source == XR_LIR_STATE_REF) {
        XrRbcRegister *reg = rbc_value_register(stack, activation, from);
        const XrtModuleAccess *slot = reg ? reg->state_ref : NULL;
        const XrtValueImageType *type = &activation->image->types[access.other - 1];
        if (!slot || slot->type != access.other || slot->kind != type->kind || slot->size != type->size)
            return XRT_MANAGED_ARGUMENT;
        if (!xrt_module_reference_ready(slot->reference)) return XRT_MANAGED_UNINITIALIZED;
        status = xrt_module_borrow(slot->reference, &data);
    } else {
        uint8_t *place = NULL;
        status = rbc_value_lent_place(stack, activation, from, &place);
        data = place;
    }
    return status == XRT_MANAGED_OK ? xrt_fixed_window_bind(destination, fixed, data, start, limit) : status;
}

/* The borrowed address is valid only for the read. Publish the copy with its
 * own references before any subsequent instruction can end the loan. */
static XrtManagedStatus rbc_value_window_record(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, const XrtReadonlyWindow *slice, uint32_t source) {
    const uint32_t *args = rbc_value_arguments(activation->code, access);
    XrRbcRegister *index = rbc_value_register(stack, activation, args[1]);
    if (!index) return XRT_MANAGED_ARGUMENT;
    int64_t at = xr_rbc_signed(index->bits);
    uint32_t type = rbc_value_home(activation->code, access.result)->type;
    const XrtValuePlan *element = NULL;
    XrtManagedStatus status = rbc_value_image_plan(module, stack, type, &element);
    if (status != XRT_MANAGED_OK) return status;
    const void *record = NULL;
    status = xrt_window_read_record(slice, element, at, &record);
    if (status == XRT_MANAGED_BOUNDS) xrt_fatal_index(xrt_exec_current(), source, at, slice->count);
    return status == XRT_MANAGED_OK ?
        rbc_value_inline_extract(module, stack, activation, access.result, type, record) : status;
}

static XrtManagedStatus rbc_value_slice_step(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,XrRbcValueAccess access,uint32_t source) {
    if (access.index==XR_LIR_SLICE_OP_CLEANUP) {
        if (!activation->frame) return XRT_MANAGED_OK;
        const XrLirHomeEvent *event=&activation->code->homes->events[access.window-1];
        XrtInlineValueHome destination={0};
        XrtManagedStatus status=rbc_value_slice_storage(activation,event->view_workspace,&destination);
        return status==XRT_MANAGED_OK ?
            xrt_array_slice_clear(destination.frame,destination.value,destination.first_owner) : status;
    }
    const uint32_t *args=rbc_value_arguments(activation->code,access);
    bool construct=xr_lir_slice_role_creates(access.index);
    XrtValueKind value_kind=rbc_value_type_kind(activation, construct ? access.result : args[0]);
    XrtBackingArrayKind kind=xrt_window_backing_kind(value_kind);
    XrtInlineValueHome destination={0};
    XrtManagedStatus status=XRT_MANAGED_OK;
    if (construct) {
        const XrLirHomeEvent *event=&activation->code->homes->events[access.window-1];
        if (event->view_storage==XR_LIR_SLICE_STORAGE_BORROWED_FORMAL) return XRT_MANAGED_ARGUMENT;
        status=rbc_value_slice_storage(activation,event->view_workspace,&destination);
        if (status!=XRT_MANAGED_OK) return status;
    }
    if (access.index == XR_LIR_SLICE_OP_BUFFER_MUT_NEW || access.index == XR_LIR_SLICE_OP_BUFFER_NEW) {
        const XrtManagedHeader *owner = NULL, *pointer = NULL;
        status = rbc_value_header(activation, args[0], &owner);
        if (status != XRT_MANAGED_OK) return status;
        if (access.index == XR_LIR_SLICE_OP_BUFFER_NEW)
            return xrt_buffer_storage_readonly_window(&destination, owner);
        status = rbc_value_header(activation, args[1], &pointer);
        if (status != XRT_MANAGED_OK) return status;
        int64_t length = xr_rbc_signed(rbc_value_register(stack, activation, args[2])->bits);
        return xrt_buffer_storage_mutable_window(&destination, owner, pointer, length);
    }
    int64_t start=0,limit=0;
    bool string=rbc_value_slice_string(access);
    if ((access.index==XR_LIR_SLICE_OP_NEW && !string) || access.index==XR_LIR_SLICE_OP_REBORROW ||
        access.index==XR_LIR_SLICE_OP_MUT_NEW) {
        XrRbcRegister *first=rbc_value_register(stack,activation,args[1]),*last=rbc_value_register(stack,activation,args[2]);
        if (!first || !last) return XRT_MANAGED_ARGUMENT;
        memcpy(&start,&first->bits,8); memcpy(&limit,&last->bits,8);
    }
    if (access.index==XR_LIR_SLICE_OP_MUT_NEW) {
        XrtExternalOwner external;
        XrtPlace binding;
        RbcValueOrigin origin=rbc_value_origin(activation,args[0]);
        status=rbc_value_binding_place(module,stack,origin,&external,&binding,source);
        return status==XRT_MANAGED_OK ? xrt_mutable_window_bind(&destination,kind,binding,start,limit,source) : status;
    }
    if (access.index==XR_LIR_SLICE_OP_NEW) {
        if (access.other)
            return rbc_value_fixed_window(module, stack, activation, access, &destination, start, limit);
        /* Entry has already allocated every Frame and setup. The checked source
         * borrow now reaches allocation-free temporary retention without a gap. */
        const XrtManagedHeader *backing=NULL;
        RbcValueOrigin origin=rbc_value_origin(activation,args[0]);
        if (access.source==XR_LIR_STRING || access.source==XR_LIR_ARRAY) {
            status = rbc_value_header(activation,args[0],&backing);
        } else if (access.source==XR_LIR_STATE_REF) {
            XrRbcRegister *reference=rbc_value_register(stack,origin.activation,origin.value);
            XrtValueKind expected=string ? XRT_VALUE_STRING : xrt_backing_array_value_kind(kind);
            if (!reference || !reference->state_ref || reference->state_ref->kind!=expected ||
                reference->state_ref->size!=sizeof(backing)) return XRT_MANAGED_ARGUMENT;
            if (!xrt_module_reference_ready(reference->state_ref->reference)) return XRT_MANAGED_UNINITIALIZED;
            const void *borrowed=NULL;
            status=xrt_module_borrow(reference->state_ref->reference,&borrowed);
            if (status==XRT_MANAGED_OK) memcpy(&backing,borrowed,sizeof(backing));
        } else {
            XrtExternalOwner external; XrtPlace binding;
            status=rbc_value_binding_place(module,stack,origin,&external,&binding,source);
            if (status==XRT_MANAGED_OK) status=xrt_place_borrow(binding,&backing);
        }
        if (status!=XRT_MANAGED_OK) return status;
        if (string) return xrt_string_bytes_bind(&destination,backing);
        return xrt_window_range_bind(&destination,kind,backing,start,limit);
    }
    RbcValuePayload payload;
    status=rbc_value_payload(module,stack,rbc_value_origin(activation,args[0]),&payload);
    if (status!=XRT_MANAGED_OK || payload.size!=sizeof(XrtReadonlyWindow) || payload.lanes)
        return status!=XRT_MANAGED_OK ? status : XRT_MANAGED_ARGUMENT;
    if (xrt_value_kind_is_mutable_window(value_kind)) {
        XrtMutableWindow slice;
        memcpy(&slice,payload.address,sizeof(slice));
        if (access.index==XR_LIR_SLICE_OP_MUT_MOVE) return xrt_mutable_window_transfer(&destination,kind,&slice);
        if (access.index==XR_LIR_SLICE_OP_MUT_LEN) {
            XrRbcRegister *output=rbc_value_register(stack,activation,access.result);
            int64_t length=0;
            if (!output) return XRT_MANAGED_ARGUMENT;
            status=xrt_mutable_window_length(&slice,kind,&length);
            if (status==XRT_MANAGED_OK) memcpy(&output->bits,&length,sizeof(length));
            return status;
        }
        XrRbcRegister *index=rbc_value_register(stack,activation,args[1]);
        if (!index) return XRT_MANAGED_ARGUMENT;
        int64_t at;
        memcpy(&at,&index->bits,sizeof(at));
        if (access.index==XR_LIR_SLICE_OP_MUT_SET) {
            XrRbcRegister *input=rbc_value_register(stack,activation,args[2]);
            if (!input) return XRT_MANAGED_ARGUMENT;
            status = xrt_mutable_window_write_bits(&slice,kind,at,input->bits);
        } else {
            XrRbcRegister *output=rbc_value_register(stack,activation,access.result);
            if (access.index!=XR_LIR_SLICE_OP_MUT_GET || !output) return XRT_MANAGED_ARGUMENT;
            status = xrt_mutable_window_read_bits(&slice,kind,at,&output->bits);
        }
        if (status == XRT_MANAGED_BOUNDS) xrt_fatal_index(xrt_exec_current(), source, at, slice.count);
        return status;
    }
    XrtReadonlyWindow slice; memcpy(&slice,payload.address,sizeof(slice));
    if (access.index==XR_LIR_SLICE_OP_REBORROW) {
        XrRbcRegister *open=rbc_value_register(stack,activation,args[3]);
        if (!open || open->bits>1) return XRT_MANAGED_ARGUMENT;
        return xrt_window_range_reborrow(&destination,kind,&slice,start,limit,open->bits!=0);
    }
    if (access.index==XR_LIR_SLICE_OP_BIND)
        return xrt_window_rebind(&destination,kind,&slice);
    if (access.index==XR_LIR_SLICE_OP_LOSSY_UTF8) {
        const XrLirValueHome *home=rbc_value_home(activation->code,access.result);
        XrtManagedHeader *made=NULL;
        status=xrt_window_lossy_utf8(&slice,source,&made);
        return rbc_value_store_owner(activation,home->first_owner,status,made);
    }
    if (access.index==XR_LIR_SLICE_OP_COPY) {
        const XrLirValueHome *home=rbc_value_home(activation->code,access.result);
        XrtManagedHeader *made=NULL;
        status=xrt_native_window_copy(kind,&slice,source,&made);
        return rbc_value_store_owner(activation,home->first_owner,status,made);
    }
    if (access.index == XR_LIR_SLICE_OP_GET && value_kind == XRT_VALUE_SLICE_RECORD)
        return rbc_value_window_record(module, stack, activation, access, &slice, source);
    XrRbcRegister *output=rbc_value_register(stack,activation,access.result);
    if (!output) return XRT_MANAGED_ARGUMENT;
    if (access.index==XR_LIR_SLICE_OP_LEN) {
        int64_t length=0; status=xrt_window_length(&slice,&length);
        if (status==XRT_MANAGED_OK) memcpy(&output->bits,&length,8);
        return status;
    }
    if (access.index!=XR_LIR_SLICE_OP_GET) return XRT_MANAGED_ARGUMENT;
    XrRbcRegister *index=rbc_value_register(stack,activation,args[1]);
    if (!index) return XRT_MANAGED_ARGUMENT;
    int64_t at; memcpy(&at,&index->bits,8);
    status = xrt_window_read_bits(&slice,kind,at,&output->bits);
    if (status == XRT_MANAGED_BOUNDS) xrt_fatal_index(xrt_exec_current(), source, at, slice.count);
    return status;
}
/* The String or the error is in its home before the window selects an edge. */
static XrtManagedStatus rbc_value_string_decode(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, uint32_t source) {
    RbcValuePayload payload;
    XrtReadonlyWindow bytes;
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = rbc_value_payload(module, stack, rbc_value_origin(activation, access.source), &payload);
    if (status != XRT_MANAGED_OK) return status;
    if (payload.size != sizeof(bytes) || payload.lanes) return XRT_MANAGED_ARGUMENT;
    memcpy(&bytes, payload.address, sizeof(bytes));
    status = xrt_window_strict_utf8(&bytes, source, &made);
    if (status != XRT_MANAGED_OK) return status;
    stack->slots[stack->frames[activation->depth - 1].base + access.window].bits = made == NULL;
    return made ? rbc_value_store_owner(activation, rbc_value_home(activation->code, access.result)->first_owner,
        status, made) : rbc_value_error_variant(module, stack, activation, access.other, 0);
}
