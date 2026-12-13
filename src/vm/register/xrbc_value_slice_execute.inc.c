/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_slice_execute.inc.c - Borrowed windows over common Frame keepers
 */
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
    XrtValueKind value_kind=rbc_value_kind(module,activation->code,construct ? access.result : args[0]);
    XrtBackingArrayKind kind=xrt_window_backing_kind(value_kind);
    XrtInlineValueHome destination={0};
    XrtManagedStatus status=XRT_MANAGED_OK;
    if (construct || xr_lir_slice_role_ends(access.index)) {
        const XrLirHomeEvent *event=&activation->code->homes->events[access.window-1];
        if (event->view_storage==XR_LIR_SLICE_STORAGE_BORROWED_FORMAL)
            return xr_lir_slice_role_ends(access.index) ? XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT;
        status=rbc_value_slice_storage(activation,event->view_workspace,&destination);
        if (status!=XRT_MANAGED_OK) return status;
    }
    if (xr_lir_slice_role_ends(access.index))
        return xrt_array_slice_clear(destination.frame,destination.value,destination.first_owner);
    if (access.index == XR_LIR_SLICE_OP_BUFFER_MUT_NEW || access.index == XR_LIR_SLICE_OP_BUFFER_NEW) {
        XrtBoundClass storage = {0};
        const XrtManagedHeader *owner = NULL;
        const XrLirValueHome *storage_home = rbc_value_home(activation->code, args[0]);
        status = rbc_value_buffer_binding(module, stack, storage_home->type, &storage);
        if (status == XRT_MANAGED_OK)
            status = rbc_value_borrow_header(rbc_value_origin(activation, args[0]), storage_home, &owner);
        if (status != XRT_MANAGED_OK) return status;
        if (access.index == XR_LIR_SLICE_OP_BUFFER_NEW)
            return xrt_buffer_storage_readonly_window(&destination, owner, storage);
        XrtBoundClass pointer = {0};
        const XrtManagedHeader *ptr = NULL;
        const XrLirValueHome *pointer_home = rbc_value_home(activation->code, args[1]);
        status = rbc_value_buffer_binding(module, stack, pointer_home->type, &pointer);
        if (status == XRT_MANAGED_OK)
            status = rbc_value_borrow_header(rbc_value_origin(activation, args[1]), pointer_home, &ptr);
        if (status != XRT_MANAGED_OK) return status;
        int64_t length = xr_rbc_signed(rbc_value_register(stack, activation, args[2])->bits);
        return xrt_buffer_storage_mutable_window(&destination, owner, storage, ptr, pointer, length);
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
        /* Entry has already allocated every Frame and setup. The checked source
         * borrow now reaches allocation-free temporary retention without a gap. */
        const XrtManagedHeader *backing=NULL;
        RbcValueOrigin origin=rbc_value_origin(activation,args[0]);
        if (access.source==XR_LIR_STRING) {
            const XrtStringBacking *value = NULL;
            status = rbc_value_string_borrow(activation,args[0],&value);
            backing = (const XrtManagedHeader *)value;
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
    if (access.index==XR_LIR_SLICE_OP_STRICT_UTF8) {
        const XrLirValueHome *home=rbc_value_home(activation->code,access.result);
        XrtManagedHeader *made=NULL;
        status=xrt_window_strict_utf8(&slice,source,&made);
        return rbc_value_store_nullable(activation,home,status,made);
    }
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
