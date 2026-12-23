/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_callable_state.inc.c - Retained State snapshots before cold code checks
 */
static XrtManagedStatus rbc_value_function_receive(const XrRbcModule *module,XrRbcStack *stack,
    const XrtFunction *binding,uint32_t expected) {
    const uint32_t *types=xr_rbc_module_type_callables(module);
    const XrtValueImage *image=xr_rbc_module_value_image(module);
    const XrRbcCodeOwner *code=xr_rbc_code_owner_borrow((XrtManagedLease){module->code_lease.owner,
        module->code_lease.retain,module->code_lease.release});
    if (!code || !types || !image || !expected || expected>image->type_count ||
        image->types[expected-1].kind!=XRT_VALUE_FUNCTION) return XRT_MANAGED_ARGUMENT;
    if (!binding->owner) {
        /* Its entry alone, or the module State beside it, outlives any frame. */
        RbcFunctionCall call;
        XrtManagedStatus status=rbc_value_function_target(module,stack,binding,types[expected-1],&call);
        return status!=XRT_MANAGED_OK || !call.frame ? status : XRT_MANAGED_ARGUMENT;
    }
    RbcOwnedFunction received={0};
    XrtManagedStatus status=rbc_owned_function_borrow(binding,&received);
    if (status!=XRT_MANAGED_OK) return status;
    return received.code==code && rbc_callable_accepts(module,types[expected-1],
        received.entry->kind==XR_RBC_CALLABLE_ENTRY_ASSERT_CONDITION ? received.entry->callable :
        code->functions[received.function].callable) ? XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT;
}
static XrtManagedStatus rbc_value_function_state(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,XrRbcValueAccess access) {
    bool read=access.operation==XR_RBC_VALUE_STATE_READ;
    uint32_t value=read ? access.result : access.other;
    const XrLirValueHome *home=rbc_value_home(activation->code,value);
    XrRbcRegister *operand=rbc_value_register(stack,activation,access.source);
    if (!home || !operand) return XRT_MANAGED_ARGUMENT;
    XrtFunction binding={0};
    XrtManagedStatus status;
    if (read) {
        if (home->owner_count!=1 && !rbc_value_c_function(module,activation->code,value))
            return XRT_MANAGED_ARGUMENT;
        const void *borrow=NULL;
        status=xrt_module_borrow(operand->state_ref->reference,&borrow);
        if (status!=XRT_MANAGED_OK) return status;
        memcpy(&binding,borrow,sizeof(binding));
        if (binding.owner) {
            XrtExternalOwner external;
            status=xrt_module_external_owner(operand->state_ref->reference,0,&external);
            /* No allocator or user callback intervenes between the checked borrow
             * and retaining its true owner leaf. */
            const XrtManagedHeader *retained=NULL;
            if (status==XRT_MANAGED_OK)
                status=xrt_place_borrow((XrtPlace){.external=&external,.nulls=XRT_PLACE_NONNULL},&retained);
            if (status==XRT_MANAGED_OK && (!retained || retained!=binding.owner)) status=XRT_MANAGED_ARGUMENT;
            if (status==XRT_MANAGED_OK && !xrt_managed_retain(binding.owner)) status=XRT_MANAGED_REFCOUNT;
        }
        if (status!=XRT_MANAGED_OK) return status;
        status=rbc_value_function_receive(module,stack,&binding,home->type);
        if (status!=XRT_MANAGED_OK) {
            xrt_managed_drop(binding.owner);
            return status;
        }
        return rbc_value_function_publish(module,stack,activation,value,&binding);
    }
    status=rbc_value_function_read(module,stack,activation,value,&binding);
    if (status==XRT_MANAGED_OK) status=rbc_value_function_receive(module,stack,&binding,home->type);
    if (status!=XRT_MANAGED_OK) return status;
    if (access.operation==XR_RBC_VALUE_STATE_WRITE)
        return xrt_module_replace(operand->state_ref->reference,&binding);
    if (access.operation==XR_RBC_VALUE_STATE_INITIALIZE)
        return xrt_module_initialize(operand->state,access.index,&binding);
    XrtModuleRef *reference=NULL;
    status=xrt_module_construct(operand->state,access.index,&binding,&reference);
    if (status==XRT_MANAGED_OK) {
        XrtModuleAccess *cache=&stack->module_accesses[(size_t)access.index*2];
        status=xrt_module_reference_access(reference,cache);
        XrRbcRegister *result=rbc_value_register(stack,activation,access.result);
        if (status==XRT_MANAGED_OK && !result) status=XRT_MANAGED_ARGUMENT;
        if (status==XRT_MANAGED_OK) result->state_ref=cache;
    }
    return status;
}
