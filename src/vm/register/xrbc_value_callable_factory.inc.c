/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_callable_factory.inc.c - Environments of their own and captures in the frame
 */
/* Publishes an owned binding over a callable home: its entry and environment
 * bytes and its owner field change before the replaced Env retires. The
 * binding's owner reference is consumed, also when the home is rejected. */
static XrtManagedStatus rbc_value_function_publish(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,uint32_t value,const XrtFunction *binding) {
    const XrLirValueHome *home=rbc_value_home(activation->code,value);
    RbcValuePayload payload;
    XrtManagedStatus status=rbc_value_payload(module,stack,(RbcValueOrigin){activation,value},&payload);
    XrtManagedHeader **owner=status==XRT_MANAGED_OK && home && home->owner_count==1 ?
        xrt_managed_frame_local_owner(&activation->frame_locations,home->first_owner) : NULL;
    /* A C function has no owner to publish. */
    bool plain=!owner && !binding->owner && rbc_value_c_function(module,activation->code,value);
    if (status==XRT_MANAGED_OK && ((!owner && !plain) || payload.lanes || payload.size!=sizeof(*binding)))
        status=XRT_MANAGED_ARGUMENT;
    if (status!=XRT_MANAGED_OK) {
        xrt_managed_drop(binding->owner);
        return status;
    }
    for (size_t b=0;b<payload.span_count;++b)
        memcpy(payload.address+payload.spans[b].offset,(const uint8_t *)binding+payload.spans[b].offset,
            payload.spans[b].size);
    if (plain) return XRT_MANAGED_OK;
    XrtManagedHeader *old=*owner;
    *owner=binding->owner;
    xrt_managed_drop(old);
    return XRT_MANAGED_OK;
}
/* An environment in the frame: the function value, then one word for each
 * capture. A scalar is copied; any other value stays where it is, and the word
 * holds its id. */
static XrtManagedStatus rbc_value_function_frame(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,XrRbcValueAccess access,const XrRbcFunction *callee,XrtFunction *binding) {
    const XrRbcFrame *frame=&stack->frames[activation->depth-1];
    const XrRbcFunction *function=&module->functions[activation->function];
    size_t offset,total;
    if (!callee || !frame->aggregate_base || !xr_rbc_activation_size(function,&offset,&total)) return XRT_MANAGED_ARGUMENT;
    size_t first=frame->aggregate_base-1+(offset+function->environments[access.window-1].offset)/8;
    XrRbcRegister *words=stack->spills+first+XR_RBC_FUNCTION_LANES;
    for (uint32_t p=0;p<access.count;++p) {
        uint32_t value=activation->code->arguments[access.first+p];
        XrRbcCallableValue capture=p<callee->capture_count ? callee->captures[p] : (XrRbcCallableValue){0};
        if (p<callee->capture_count && capture.kind!=XR_RBC_CALLABLE_SCALAR && capture.kind!=XR_RBC_CALLABLE_BINDING) {
            words[p]=(XrRbcRegister){.bits=value};
            continue;
        }
        RbcValuePayload input;
        XrtManagedStatus status=rbc_value_payload(module,stack,rbc_value_origin(activation,value),&input);
        uint64_t bits=0;
        if (status!=XRT_MANAGED_OK || input.size!=sizeof(bits)) return XRT_MANAGED_ARGUMENT;
        memcpy(&bits,input.address,sizeof(bits));
        if (p==callee->capture_count ? !bits : capture.kind==XR_RBC_CALLABLE_BINDING ?
                !xr_rbc_cell(stack,module,bits,XR_RBC_BITS) :
                !xr_rbc_callable_scalar_valid(capture,bits)) return XRT_MANAGED_ARGUMENT;
        words[p]=(XrRbcRegister){.bits=bits};
    }
    binding->environment=first+XR_RBC_FUNCTION_LANES;
    memcpy(stack->spills+first,binding,sizeof(*binding));
    return XRT_MANAGED_OK;
}
static XrtManagedStatus rbc_value_function_new(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,XrRbcValueAccess access) {
    const XrLirValueHome *home=rbc_value_home(activation->code,access.result);
    const XrRbcCallableEntry *entries=xr_rbc_module_callable_entries(module);
    if (!entries || access.index>=xr_rbc_module_callable_entry_count(module)) return XRT_MANAGED_ARGUMENT;
    const XrRbcCallableEntry *entry=&entries[access.index];
    const XrRbcFunction *callee=entry->kind==XR_RBC_CALLABLE_ENTRY_CODE ?
        &module->functions[entry->physical_function] : NULL;
    if (!callee && access.count) return XRT_MANAGED_ARGUMENT;
    XrtFunction binding={&entries[access.index],0,NULL};
    if (!home->environment_type) {
        if (access.window) {
            XrtManagedStatus status=rbc_value_function_frame(module,stack,activation,access,callee,&binding);
            if (status!=XRT_MANAGED_OK) return status;
        } else if (access.count) {
            const XrRbcRegister *state=rbc_value_register(stack,activation,activation->code->arguments[access.first]);
            if (!state || !state->state) return XRT_MANAGED_ARGUMENT;
            /* A function that any worker may run reads constants only, through
             * the view of the modules that all workers have. */
            binding.environment=(uintptr_t)(rbc_sendable_signature(module,rbc_value_signature(module,activation->code,
                access.result)) ? xrt_module_worker_view(state->state) : state->state);
        }
        return rbc_value_inline_replace(module,stack,(RbcValueOrigin){activation,access.result},&binding);
    }
    XrtManagedStatus status=rbc_value_environments(module,stack);
    if (status!=XRT_MANAGED_OK) return status;
    const XrtValueImageType *environment=&activation->image->types[home->environment_type-1];
    if (environment->size>activation->snapshot_capacity) return XRT_MANAGED_ARGUMENT;
    memset(activation->snapshots,0,environment->size);
    for (uint32_t p=0;p<access.count;++p) {
        XrtValueImageSlot slot=activation->image->slots[environment->first_capture+p];
        status=rbc_value_inline_pack(module,stack,activation,activation->code->arguments[access.first+p],
            slot.type,activation->snapshots+slot.offset);
        if (status!=XRT_MANAGED_OK) return status;
        if (activation->image->types[slot.type-1].kind==XRT_VALUE_FUNCTION) {
            XrtFunction captured; memcpy(&captured,activation->snapshots+slot.offset,sizeof(captured));
            RbcFunctionCall checked;
            const uint32_t *types=xr_rbc_module_type_callables(module);
            /* A captured frame environment is that of a caller, and the
             * verified bounds end this one with the call that lent it. */
            status=rbc_value_function_target(module,stack,&captured,types[slot.type-1],&checked);
            if (status!=XRT_MANAGED_OK) return status;
        }
    }
    XrtManagedHeader *owner=NULL;XrtEnvironmentBorrow view={0};
    const XrtCaptureType *type=stack->values->environments[home->environment_type-1];
    status=xrt_environment_create(type,environment->size ? activation->snapshots : NULL,&owner);
    if (status==XRT_MANAGED_OK) status=xrt_environment_borrow(type,owner,&view);
    if (status!=XRT_MANAGED_OK) {
        xrt_managed_drop(owner);
        return status;
    }
    binding.owner=owner; binding.environment=(uintptr_t)view.payload;
    return rbc_value_function_publish(module,stack,activation,access.result,&binding);
}
