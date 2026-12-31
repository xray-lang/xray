/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_slice_admission.inc.c - Natural borrowed windows and exact keeper homes
 */
static const XrLirHomeWorkspace *rbc_value_slice_workspace(const XrRbcValueCode *code,
    uint32_t ordinal) {
    if (!code || !code->homes || !ordinal || ordinal>code->homes->workspace_count || !code->homes->workspaces)
        return NULL;
    const XrLirValueHomes *homes=code->homes;
    const XrLirHomeWorkspace *workspace=&homes->workspaces[ordinal-1];
    if (workspace->kind!=XR_LIR_HOME_WORKSPACE_VIEW_HOLD || !homes->owned_frame_needed ||
        !homes->frame.owned_offsets || homes->frame.payload_alignment<_Alignof(XrtReadonlyWindowBundle) ||
        workspace->first_owner>=homes->frame.slot_count ||
        workspace->offset%_Alignof(XrtReadonlyWindowBundle) || workspace->offset>homes->frame.payload_size ||
        sizeof(XrtReadonlyWindowBundle)>homes->frame.payload_size-workspace->offset ||
        homes->frame.owned_offsets[workspace->first_owner]!=workspace->offset+offsetof(XrtReadonlyWindowBundle,hold))
        return NULL;
    return workspace;
}
static bool rbc_value_slice(const XrRbcModule *module,const XrRbcValueCode *code,uint32_t value) {
    /* A foreign raw description cannot acquire a loan by reporting the same
     * plan, offsets, owner slot or optional lease as a real compiled program. */
    if (!xr_rbc_module_code_owner(module)) return false;
    const XrLirValueHome *home=rbc_value_home(code,value);
    const XrtValueImage *image=xr_rbc_module_value_image(module);
    if (!home || !image || !image->types || !home->type || home->type>image->type_count ||
        home->owner_count || home->first_owner!=SIZE_MAX ||
        home->size!=sizeof(XrtReadonlyWindow) || code->locations[value].kind!=XR_RBC_VALUE_NOWHERE) return false;
    const XrtValueImageType *type=&image->types[home->type-1];
    if (!xrt_value_kind_is_window(type->kind) || !xrt_value_image_type_owner_free(type) ||
        type->size!=sizeof(XrtReadonlyWindow) || type->alignment!=_Alignof(XrtReadonlyWindow) ||
        home->byte_count!=1 || !code->homes->bytes || home->first_bytes>=code->homes->byte_count ||
        code->homes->bytes[home->first_bytes].offset || code->homes->bytes[home->first_bytes].size!=sizeof(XrtReadonlyWindow)) return false;
    if (type->kind == XRT_VALUE_SLICE_RECORD && (!type->element || type->element > image->type_count ||
        image->types[type->element - 1].kind != XRT_VALUE_RECORD)) return false;
    if (home->parameter)
        return home->view_storage==XR_LIR_SLICE_STORAGE_BORROWED_FORMAL &&
            home->parameter<=code->parameter_count && code->parameters && code->parameters[home->parameter-1]==value &&
            home->view_parameter==home->parameter-1 && !home->view_workspace &&
            home->offset==SIZE_MAX;
    if (home->view_storage!=XR_LIR_SLICE_STORAGE_LOCAL_KEEPER || home->view_parameter!=UINT32_MAX) return false;
    const XrLirHomeWorkspace *workspace=rbc_value_slice_workspace(code,home->view_workspace);
    return workspace && workspace->value==value && workspace->type==home->type &&
        workspace->offset==home->offset;
}
static bool rbc_value_slice_state_string(XrRbcValueAccess access) {
    return access.source==XR_LIR_STATE_REF && access.count==1;
}
static bool rbc_value_slice_string(XrRbcValueAccess access) {
    return access.source==XR_LIR_STRING_CELL || access.source==XR_LIR_STRING || rbc_value_slice_state_string(access);
}
/* A fixed loan starts in a real place. The State reference's reaching type
 * is checked by the flow pass, which also knows the slot's write permission. */
static bool rbc_value_slice_fixed_valid(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, XrRbcValueAccess access, uint32_t from, uint32_t view) {
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    if (!rbc_value_operands_sealed(module, code, function) || access.count != 3 ||
        !access.other || access.other > image->type_count) return false;
    if (access.source == XR_LIR_STATE_REF) {
        if (!module->state_spec || module->state_spec->values != image ||
            !rbc_value_scalar(code, function, from, XR_RBC_STATE_REF)) return false;
    } else {
        const XrLirHomeBinding *binding = rbc_value_binding(code, from);
        if (access.source || !binding || binding->type != access.other ||
            !rbc_value_lent_valid(module, code, function, from)) return false;
    }
    const XrtValueImageType *fixed = &image->types[access.other - 1], *slice = &image->types[view - 1];
    if (slice->kind == XRT_VALUE_SLICE_RECORD) {
        uint32_t element;
        return fixed->kind == XRT_VALUE_TUPLE && rbc_value_record_items(image, fixed, &element) &&
            slice->element == element;
    }
    if (fixed->kind != XRT_VALUE_FIXED_INT || !fixed->element || fixed->element > image->type_count ||
        !fixed->count || fixed->count > UINT16_MAX) return false;
    const XrtValueImageType *element = &image->types[fixed->element - 1];
    size_t width = xrt_value_scalar_size(element->kind);
    return xrt_value_kind_is_fixed_element(element->kind) &&
        element->kind == xrt_backing_array_element_kind(xrt_window_backing_kind(slice->kind)) &&
        element->size == width && fixed->size == fixed->count * width && fixed->alignment == element->alignment;
}
static bool rbc_value_slice_access_valid(const XrRbcModule *module,const XrRbcValueCode *code,
    const XrRbcFunction *function,XrRbcValueAccess access) {
    if (!xr_rbc_module_code_owner(module) || (access.other && access.index != XR_LIR_SLICE_OP_NEW) ||
        (access.source && (access.index!=XR_LIR_SLICE_OP_NEW ||
            (access.source!=XR_LIR_STATE_REF && access.source!=XR_LIR_STRING_CELL &&
             access.source!=XR_LIR_STRING && access.source!=XR_LIR_ARRAY))) ||
        access.index<=XR_LIR_SLICE_OP_NONE ||
        access.index>=XR_LIR_SLICE_OP_COUNT ||
        (access.index>XR_LIR_SLICE_OP_CLEANUP && access.index<XR_LIR_SLICE_OP_LOSSY_UTF8)) return false;
    if (access.index==XR_LIR_SLICE_OP_CLEANUP) {
        if (access.result || access.first || access.count || !code->homes || !code->homes->events ||
            !access.window || access.window>code->homes->event_count) return false;
        const XrLirHomeEvent *event=&code->homes->events[access.window-1];
        if (event->kind!=XR_LIR_OWNERSHIP_VIEW_END || event->target ||
            event->view_storage!=XR_LIR_SLICE_STORAGE_LOCAL_KEEPER || !event->view_workspace ||
            event->view_operation!=XR_LIR_SLICE_OP_CLEANUP ||
            event->view_cleanup!=XR_LIR_SLICE_CLEANUP_CLEAR ||
            event->transfer_mode!=XR_LIR_OWNERSHIP_TRANSFER_NONE ||
            event->hold_transfer_mode!=XR_LIR_OWNERSHIP_TRANSFER_NONE ||
            !rbc_value_slice(module,code,event->source)) return false;
        return event->view_workspace==rbc_value_home(code,event->source)->view_workspace;
    }
    if (access.first>code->argument_count || access.count>code->argument_count-access.first || !code->arguments) return false;
    for (uint32_t p=0;p<access.count;++p) if (!rbc_value_id(code,code->arguments[access.first+p])) return false;
    bool construct=xr_lir_slice_role_creates(access.index);
    bool exclusive=xr_lir_slice_role_exclusive(access.index);
    bool string=rbc_value_slice_string(access);
    uint32_t count=access.index==XR_LIR_SLICE_OP_NEW ? (string ? 1u : 3u) :
        access.index==XR_LIR_SLICE_OP_MUT_NEW || access.index==XR_LIR_SLICE_OP_MUT_SET ||
        access.index==XR_LIR_SLICE_OP_BUFFER_MUT_NEW ? 3u :
        access.index==XR_LIR_SLICE_OP_REBORROW ? 4u :
        access.index==XR_LIR_SLICE_OP_GET || access.index==XR_LIR_SLICE_OP_MUT_GET ? 2u : 1u;
    if (access.count!=count) return false;
    const uint32_t *args=rbc_value_arguments(code,access);
    uint32_t value=construct ? access.result : args[0];
    if (!rbc_value_slice(module,code,value)) return false;
    const XrLirValueHome *home=rbc_value_home(code,value);
    XrtValueKind kind=rbc_value_kind(module,code,value);
    if (exclusive!=xrt_value_kind_is_mutable_window(kind)) return false;
    XrtValueKind array_kind=xrt_backing_array_value_kind(xrt_window_backing_kind(kind));
    if (access.index == XR_LIR_SLICE_OP_BUFFER_MUT_NEW || access.index == XR_LIR_SLICE_OP_BUFFER_NEW) {
        if (!xr_rbc_module_code_owner(module) || access.source || access.other ||
            kind != (exclusive ? XRT_VALUE_MUTABLE_WINDOW_U8 : XRT_VALUE_SLICE_U8) ||
            !rbc_value_inline(module, code, args[0], false)) return false;
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        const XrtValueImageType *storage = &image->types[rbc_value_home(code, args[0])->type - 1];
        if (storage->kind != XRT_VALUE_CLASS || storage->class_storage != XR_NATIVE_DECLARATION_BUFFER_STORAGE)
            return false;
        if (exclusive) {
            if (!rbc_value_inline(module, code, args[1], false)) return false;
            const XrtValueImageType *pointer = &image->types[rbc_value_home(code, args[1])->type - 1];
            if (pointer->kind != XRT_VALUE_CLASS || pointer->class_storage != XR_NATIVE_DECLARATION_BUFFER_MUT_PTR)
                return false;
        }
    } else if (access.index==XR_LIR_SLICE_OP_MUT_NEW) {
        const XrLirHomeBinding *binding=rbc_value_binding(code,args[0]);
        if (!binding || (binding->kind!=XR_LIR_HOME_BINDING_LOCAL && binding->kind!=XR_LIR_HOME_BINDING_PARAMETER) ||
            rbc_value_kind(module,code,args[0])!=array_kind ||
            !rbc_value_binding_valid(module,code,function,args[0])) return false;
    } else if (access.index == XR_LIR_SLICE_OP_NEW && access.other) {
        if (!rbc_value_slice_fixed_valid(module, code, function, access, args[0], home->type)) return false;
    } else if (access.index==XR_LIR_SLICE_OP_NEW) {
        if (kind == XRT_VALUE_SLICE_RECORD) return false;
        if (access.source==XR_LIR_STRING) {
            if (kind!=XRT_VALUE_SLICE_U8 || !rbc_value_string_borrow_operand(module,code,args[0])) return false;
        } else if (access.source==XR_LIR_ARRAY) {
            if (!rbc_value_array(module,code,args[0],false)) return false;
        } else if (access.source==XR_LIR_STRING_CELL) {
            const XrLirHomeBinding *binding=rbc_value_binding(code,args[0]);
            if (kind!=XRT_VALUE_SLICE_U8 || rbc_value_kind(module,code,args[0])!=XRT_VALUE_STRING ||
                !binding || binding->kind!=XR_LIR_HOME_BINDING_LOCAL ||
                !rbc_value_binding_valid(module,code,function,args[0])) return false;
        } else if (access.source==XR_LIR_STATE_REF) {
            const XrLirHomeBinding *binding=rbc_value_binding(code,args[0]);
            if (!binding || binding->kind!=XR_LIR_HOME_BINDING_STATE_BORROW || binding->source!=args[0] ||
                !rbc_value_scalar(code,function,args[0],XR_RBC_STATE_REF)) return false;
            if (string && (kind!=XRT_VALUE_SLICE_U8 ||
                rbc_value_kind(module,code,args[0])!=XRT_VALUE_STRING)) return false;
        } else if (!rbc_value_binding_valid(module,code,function,args[0])) return false;
        if (!string && rbc_value_kind(module,code,args[0])!=array_kind) return false;
    } else if (construct && (!rbc_value_slice(module,code,args[0]) || rbc_value_home(code,args[0])->type!=home->type)) return false;
    if (construct) {
        if (!code->homes->events || !access.window || access.window>code->homes->event_count) return false;
        const XrLirHomeEvent *event=&code->homes->events[access.window-1];
        if (event->kind!=XR_LIR_OWNERSHIP_VIEW_VALUE || event->view_cleanup!=XR_LIR_SLICE_CLEANUP_CLEAR ||
            event->view_storage!=XR_LIR_SLICE_STORAGE_LOCAL_KEEPER || !event->view_workspace ||
            event->source!=value || event->target!=args[0] || event->view_operation!=access.index ||
            event->view_workspace!=home->view_workspace || event->view_storage!=home->view_storage ||
            event->transfer_mode!=XR_LIR_OWNERSHIP_TRANSFER_BORROW ||
            event->hold_transfer_mode!=XR_LIR_OWNERSHIP_TRANSFER_COPY) return false;
    } else if (access.window) return false;
    if (access.index==XR_LIR_SLICE_OP_NEW || access.index==XR_LIR_SLICE_OP_MUT_NEW || access.index==XR_LIR_SLICE_OP_REBORROW)
        return string || (rbc_value_scalar(code,function,args[1],XR_RBC_BITS) && rbc_value_scalar(code,function,args[2],XR_RBC_BITS) &&
            (access.index!=XR_LIR_SLICE_OP_REBORROW || rbc_value_scalar(code,function,args[3],XR_RBC_BITS)));
    if (access.index == XR_LIR_SLICE_OP_BUFFER_MUT_NEW)
        return rbc_value_scalar(code, function, args[2], XR_RBC_BITS);
    if (access.index == XR_LIR_SLICE_OP_GET && kind == XRT_VALUE_SLICE_RECORD) {
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        return rbc_value_operands_sealed(module, code, function) &&
            rbc_value_scalar(code, function, args[1], XR_RBC_BITS) &&
            rbc_value_exact_home(module, code, access.result, image->types[home->type - 1].element, true);
    }
    if (access.index==XR_LIR_SLICE_OP_LEN || access.index==XR_LIR_SLICE_OP_GET)
        return rbc_value_scalar(code,function,access.result,XR_RBC_BITS) &&
            (access.index!=XR_LIR_SLICE_OP_GET || rbc_value_scalar(code,function,args[1],XR_RBC_BITS));
    if (access.index==XR_LIR_SLICE_OP_MUT_LEN || access.index==XR_LIR_SLICE_OP_MUT_GET)
        return rbc_value_scalar(code,function,access.result,XR_RBC_BITS) &&
            (access.index!=XR_LIR_SLICE_OP_MUT_GET || rbc_value_scalar(code,function,args[1],XR_RBC_BITS));
    if (access.index==XR_LIR_SLICE_OP_MUT_SET)
        return !access.result && rbc_value_scalar(code,function,args[1],XR_RBC_BITS) &&
            rbc_value_scalar(code,function,args[2],XR_RBC_BITS);
    if (access.index==XR_LIR_SLICE_OP_LOSSY_UTF8)
        return kind==XRT_VALUE_SLICE_U8 && rbc_value_string_destination(module,code,access.result);
    if (access.index==XR_LIR_SLICE_OP_COPY)
        return kind!=XRT_VALUE_SLICE_RECORD && rbc_value_array(module,code,access.result,true) &&
            rbc_value_kind(module,code,access.result)==array_kind;
    return access.index==XR_LIR_SLICE_OP_BIND || access.index==XR_LIR_SLICE_OP_MUT_MOVE ||
        access.index==XR_LIR_SLICE_OP_BUFFER_NEW;
}

static const XrLirHomeWorkspace *rbc_value_slice_stage(const XrRbcValueCode *code,XrLirHomeTransfer transfer) {
    const XrLirValueHomes *homes=code->homes;
    const XrLirValueHome *source=rbc_value_home(code,transfer.source),*target=rbc_value_home(code,transfer.target);
    if (!homes || !homes->workspaces || transfer.borrowed_owner_workspace>=homes->workspace_count ||
        !source || !target || source->view_storage!=XR_LIR_SLICE_STORAGE_BORROWED_FORMAL ||
        transfer.source_storage!=source->view_storage || !source->parameter || source->view_workspace ||
        target->view_storage!=XR_LIR_SLICE_STORAGE_LOCAL_KEEPER) return NULL;
    const XrLirHomeWorkspace *destination=rbc_value_slice_workspace(code,target->view_workspace);
    const XrLirHomeWorkspace *workspace=&homes->workspaces[transfer.borrowed_owner_workspace];
    if (!destination || workspace->kind!=XR_LIR_HOME_WORKSPACE_VIEW_BORROW_STAGE ||
        workspace->type!=source->type || workspace->value!=transfer.source || !workspace->block || !workspace->instruction ||
        !homes->frame.owned_offsets || workspace->first_owner>=homes->frame.slot_count ||
        workspace->first_owner==destination->first_owner ||
        workspace->offset%_Alignof(XrtManagedHeader *) || workspace->offset>homes->frame.payload_size ||
        sizeof(XrtManagedHeader *)>homes->frame.payload_size-workspace->offset ||
        homes->frame.owned_offsets[workspace->first_owner]!=workspace->offset) return NULL;
    return workspace;
}
/* The row of a call that gives a Slice of TYPE borrowed from argument LENDER.
 * CALLEE is zero for a call through a function value. VIEW says whether the
 * formal is a view itself: any other lends its value, or a part of it that
 * the callee chose. */
static const XrLirHomeCall *rbc_value_slice_call_row(const XrRbcModule *module,const XrRbcValueCode *code,
    XrRbcValueAccess access,uint32_t callee,uint32_t lender,uint32_t type,bool view) {
    if (!code || !code->homes || !code->homes->calls || !access.other ||
        access.other>code->homes->call_count || !rbc_value_slice(module,code,access.result)) return NULL;
    const XrLirHomeCall *call=&code->homes->calls[access.other-1];
    const XrLirValueHome *result=rbc_value_home(code,access.result);
    if (!result || result->parameter || !call->block || !call->instruction || call->result!=access.result ||
        call->callee!=callee || call->view_result_workspace!=result->view_workspace ||
        !call->view_result_workspace || call->view_result_parameter!=lender || lender>=access.count ||
        call->count!=access.count || call->first>code->homes->argument_count ||
        call->count>code->homes->argument_count-call->first || !code->homes->arguments ||
        type!=result->type) return NULL;
    for (uint32_t p=0;p<access.count;++p)
        if (code->homes->arguments[call->first+p]!=code->arguments[access.first+p]) return NULL;
    uint32_t source=code->arguments[access.first+lender];
    return call->view_result_source_argument==source && rbc_value_slice(module,code,source)==view &&
        (!view || rbc_value_home(code,source)->type==type) ? call : NULL;
}
static const XrLirHomeCall *rbc_value_slice_call(const XrRbcModule *module,const XrRbcValueCode *code,
    const XrRbcValueCode *callee,XrRbcValueAccess access) {
    if (!callee || !callee->homes || !callee->parameters) return NULL;
    const uint32_t lender=callee->homes->view_result_parameter;
    return lender>=callee->parameter_count ? NULL : rbc_value_slice_call_row(module,code,access,
        callee->homes->source_function,lender,callee->homes->result_type,
        rbc_value_slice(module,callee,callee->parameters[lender]));
}
static const XrLirHomeCall *rbc_value_slice_indirect_call(const XrRbcModule *module,const XrRbcValueCode *code,
    XrRbcValueAccess access) {
    const XrRbcCallableType *signature=&module->callable_types[access.index-1];
    if (!signature->result_lender || signature->result_lender>signature->parameter_count) return NULL;
    const XrRbcCallableValue lender=signature->parameters[signature->result_lender-1].value;
    return rbc_value_slice_call_row(module,code,access,0,signature->result_lender-1,signature->result.type,
        lender.kind==XR_RBC_CALLABLE_HOME && rbc_callable_window(xr_rbc_module_value_image(module),lender.type));
}
static bool rbc_value_slice_return_valid(const XrRbcModule *module,const XrRbcValueCode *code,XrRbcValueAccess access) {
    if (!rbc_value_slice(module,code,access.source) || !code->homes->events || !access.index ||
        access.index>code->homes->event_count) return false;
    const XrLirValueHome *home=rbc_value_home(code,access.source);
    const XrLirHomeEvent *event=&code->homes->events[access.index-1];
    uint32_t parameter=code->homes->view_result_parameter;
    return parameter<code->parameter_count && code->parameters &&
        (!rbc_value_slice(module,code,code->parameters[parameter]) ||
            rbc_value_home(code,code->parameters[parameter])->type==home->type) &&
        code->homes->result_type==home->type && event->kind==XR_LIR_OWNERSHIP_RETURN_TRANSFER &&
        event->view_operation==XR_LIR_SLICE_OP_RETURN && event->source==access.source && !event->target &&
        event->view_parameter==parameter && event->view_storage==home->view_storage &&
        event->view_workspace==home->view_workspace && event->transfer_mode==XR_LIR_OWNERSHIP_TRANSFER_BORROW &&
        event->hold_transfer_mode==XR_LIR_OWNERSHIP_TRANSFER_COPY;
}
