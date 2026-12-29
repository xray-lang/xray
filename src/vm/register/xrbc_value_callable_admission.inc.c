/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_callable_admission.inc.c - Exact Fn homes, environments and calls
 */
static uint32_t rbc_value_signature(const XrRbcModule *module,const XrRbcValueCode *code,uint32_t value) {
    const XrLirValueHome *home=rbc_value_home(code,value);
    const uint32_t *types=xr_rbc_module_type_callables(module);
    return home && home->type && types && rbc_value_function(module,code,value,false) ? types[home->type-1] : 0;
}
/* Whether RESULT of a batch callback is a row of the Array OUTPUT. */
static bool rbc_parallel_row(const XrRbcModule *module, const XrRbcValueCode *code, uint32_t output,
    XrRbcCallableValue result) {
    const XrtValueKind array = rbc_value_kind(module, code, output);
    const XrtBackingArrayKind family = xrt_backing_array_kind_from_value(array);
    if (family == XRT_BACKING_ARRAY_STRING)
        return result.kind == XR_RBC_CALLABLE_REFERENCE && result.type == XR_RBC_STRING;
    XrtValueKind scalar;
    if (family != XRT_BACKING_ARRAY_COUNT)
        return result.kind == XR_RBC_CALLABLE_SCALAR && xr_pod_value_kind((XrPodScalar)result.type, &scalar) &&
            scalar == xrt_backing_array_element_kind(family);
    return array == XRT_VALUE_ARRAY_INLINE && rbc_callable_image_operand(module,
        xr_rbc_module_value_image(module)->types[rbc_value_binding(code, output)->type - 1].element, result);
}

/* The callback of a batch takes the item, or its lane and the item. */
static bool rbc_parallel_signature(const XrRbcModule *module, uint32_t index) {
    if (!index || index > module->callable_type_count) return false;
    const XrRbcCallableType *type = &module->callable_types[index - 1];
    if ((type->flags & ~XRT_VALUE_SENDABLE) != XRT_VALUE_NO_SUSPEND || !type->parameter_count ||
        type->parameter_count > 2 || !type->parameters) return false;
    for (uint32_t p = 0; p < type->parameter_count; ++p) {
        const XrRbcCallableParameter *parameter = &type->parameters[p];
        if (parameter->value.kind != XR_RBC_CALLABLE_SCALAR || parameter->value.type != (uint32_t)XR_POD_I64 ||
            parameter->mode || parameter->escaping) return false;
    }
    return true;
}

static bool rbc_value_formal_accepts(const XrRbcModule *module,const XrRbcValueCode *receiving,
    uint32_t formal,const XrRbcValueCode *sending,uint32_t source) {
    const XrLirValueHome *to=rbc_value_home(receiving,formal),*from=rbc_value_home(sending,source);
    if (!to || !from || !to->type || !from->type) return false;
    if (rbc_value_function(module,receiving,formal,false))
        return rbc_value_function(module,sending,source,false) && rbc_callable_accepts(module,
            rbc_value_signature(module,receiving,formal),rbc_value_signature(module,sending,source));
    if (rbc_value_slice(module,receiving,formal))
        return rbc_value_slice(module,sending,source) && to->type==from->type;
    return to->type==from->type;
}
static const XrLirHomeEvent *rbc_value_event(const XrRbcValueCode *code,uint32_t index,uint32_t kind) {
    return code && code->homes && code->homes->events && index && index<=code->homes->event_count &&
        code->homes->events[index-1].kind==kind ? &code->homes->events[index-1] : NULL;
}
static bool rbc_value_callable_pod(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, uint32_t value, XrRbcCallableValue expected) {
    const XrLirValueHome *home = rbc_value_home(code, value);
    return home && !home->landing && !home->borrow_source && code->locations && function->aggregate_values &&
        (!home->parameter || (home->parameter <= code->parameter_count && code->parameters &&
            code->parameters[home->parameter - 1] == value)) &&
        !rbc_value_binding(code, value) && expected.kind == XR_RBC_CALLABLE_AGGREGATE &&
        rbc_callable_image_operand(module, home->type, expected) &&
        rbc_value_pod(module, code, function, value, expected.type + 1);
}

/* A body with aggregate formals keeps them in a bank of their own. SLOT is the
 * place of the formal in its bank; every other formal has a register there. */
static bool rbc_callable_split_formal(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, uint32_t formal, uint32_t slot, XrRbcCallableValue expected) {
    if (!code || !code->homes || !code->parameters || formal >= code->parameter_count ||
        code->parameter_count != function->parameter_count + function->aggregate_parameter_count) return false;
    const uint32_t value = code->parameters[formal];
    if (expected.kind == XR_RBC_CALLABLE_AGGREGATE)
        return slot < function->aggregate_parameter_count &&
            rbc_value_callable_pod(module, code, function, value, expected) &&
            rbc_value_home(code, value)->parameter == formal + 1 &&
            code->locations[value].index == function->aggregate_parameters[slot];
    if (slot >= function->parameter_count) return false;
    return expected.kind != XR_RBC_CALLABLE_SCALAR ||
        (rbc_value_scalar(code, function, value, XR_RBC_BITS) && !rbc_value_binding(code, value) &&
         code->locations[value].kind == XR_RBC_VALUE_REGISTER && code->locations[value].index == slot);
}

/* A direct typed call lends a function in its common home even beyond the
 * window. The corresponding spill is a placeholder, never a function value. */
static bool rbc_callable_spill_formal(const XrRbcModule *module, const XrRbcValueCode *code,
    XrRbcFunctionCallableParameter row) {
    uint32_t type = rbc_formal_value_type(code, row.parameter);
    if (!rbc_callable_image_value(module, type, row.contract.value)) return false;
    uint32_t value = code->parameters[row.parameter];
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    return image->owned_offsets && image->types[type - 1].first_owned < image->owned_count &&
        code->homes->values[value].parameter == row.parameter + 1 && !rbc_value_binding(code, value) &&
        code->locations[value].kind == XR_RBC_VALUE_NOWHERE && rbc_value_function(module, code, value, false);
}

static bool rbc_value_callable_argument(const XrRbcModule *module,const XrRbcValueCode *code,
    const XrRbcFunction *function,uint32_t value,XrRbcCallableValue expected) {
    if (expected.kind == XR_RBC_CALLABLE_I64_REF) {
        return rbc_value_i64_ref(module, code, value) || rbc_value_scalar(code, function, value, XR_RBC_I64_BINDING);
    }
    if (expected.kind == XR_RBC_CALLABLE_CLASS_REF) {
        const XrLirHomeBinding *binding = rbc_value_binding(code, value);
        return binding && binding->kind == XR_LIR_HOME_BINDING_LOCAL &&
            binding->type == expected.type && rbc_value_binding_valid(module, code, function, value);
    }
    if (expected.kind==XR_RBC_CALLABLE_CELL)
        return rbc_value_cell(module,code,value,false) && rbc_value_home(code,value)->type==expected.type;
    if (expected.kind==XR_RBC_CALLABLE_FUNCTION)
        return rbc_callable_accepts(module,expected.type+1,rbc_value_signature(module,code,value));
    if (expected.kind == XR_RBC_CALLABLE_HOME) {
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        if (rbc_callable_scoped_bytes(image, expected.type)) {
            if (!rbc_value_slice(module, code, value)) return false;
            const XrLirValueHome *home = rbc_value_home(code, value);
            if (home->type != expected.type || home->view_storage != XR_LIR_SLICE_STORAGE_LOCAL_KEEPER ||
                !code->homes->events) return false;
            for (size_t n = 0; n < code->homes->event_count; ++n) {
                const XrLirHomeEvent *event = &code->homes->events[n];
                if (event->kind == XR_LIR_OWNERSHIP_VIEW_VALUE && event->source == value &&
                    event->view_operation == XR_LIR_SLICE_OP_BUFFER_MUT_NEW &&
                    event->view_workspace == home->view_workspace) return true;
            }
            return false;
        }
        return (rbc_value_container(module, code, value, false) || rbc_value_inline(module, code, value, false)) &&
            rbc_callable_image_value(module, rbc_value_home(code, value)->type, expected);
    }
    if (expected.kind==XR_RBC_CALLABLE_REFERENCE) {
        XrtValueKind kind=rbc_value_kind(module,code,value);
        return rbc_value_owner(module,code,value,false) &&
            (expected.type==XR_RBC_STRING ? kind==XRT_VALUE_STRING : expected.type==XR_RBC_MAP_STRING_I64 ?
             kind==XRT_VALUE_MAP_STRING_I64 : rbc_array_kind((XrRbcRegisterKind)expected.type) &&
             xrt_value_kind_is_scalar_array(kind) && kind==xrt_backing_array_value_kind(
                 (XrtBackingArrayKind)xr_rbc_array_family((XrRbcRegisterKind)expected.type)));
    }
    return expected.kind==XR_RBC_CALLABLE_SCALAR && rbc_value_scalar(code,function,value,XR_RBC_BITS);
}
/* An environment in the frame reads the captured value in place; one of its
 * own takes a reference in a slot of exactly this type. */
static bool rbc_value_capture_valid(const XrRbcModule *module,const XrRbcValueCode *code,
    const XrRbcFunction *function,uint32_t value,XrRbcCallableValue capture,uint32_t environment,uint32_t p) {
    if (capture.kind==XR_RBC_CALLABLE_BINDING)
        return !environment && rbc_value_scalar(code,function,value,XR_RBC_I64_BINDING);
    if (capture.kind==XR_RBC_CALLABLE_SCALAR)
        return rbc_value_callable_argument(module,code,function,value,capture);
    /* A closure keeps more than a signature names. */
    if (capture.kind==XR_RBC_CALLABLE_HOME ? !rbc_captured_home_type(xr_rbc_module_value_image(module),capture.type) ||
            (!rbc_value_container(module,code,value,false) && !rbc_value_inline(module,code,value,false)) ||
            rbc_value_home(code,value)->type!=capture.type :
            capture.kind==XR_RBC_CALLABLE_AGGREGATE ? !rbc_value_callable_pod(module,code,function,value,capture) :
            !rbc_value_callable_argument(module,code,function,value,capture)) return false;
    return !environment || rbc_value_home(code,value)->type==
        rbc_environment_capture_type(xr_rbc_module_value_image(module),environment,p);
}
static bool rbc_value_function_new_valid(const XrRbcModule *module,const XrRbcValueCode *code,
    const XrRbcFunction *function,XrRbcValueAccess access) {
    const XrRbcCallableEntry *entries=xr_rbc_module_callable_entries(module);
    if (!entries || access.source || access.other || access.index>=xr_rbc_module_callable_entry_count(module) ||
        !rbc_value_function(module,code,access.result,true) ||
        access.first>code->argument_count || access.count>code->argument_count-access.first ||
        (access.count && !code->arguments)) return false;
    const XrRbcCallableEntry *entry=&entries[access.index];
    const XrLirValueHome *home=rbc_value_home(code,access.result);
    uint32_t environment=home->environment_type;
    /* Only a function with an environment of its own has an owner. */
    if (home->owner_count!=(environment ? 1u : 0u)) return false;
    if (environment) {
        const XrtValueImage *image=xr_rbc_module_value_image(module);
        if (!module->code_lease.owner || environment!=entry->environment_type || environment>image->type_count ||
            image->types[environment-1].kind!=XRT_VALUE_ENVIRONMENT) return false;
    }
    if (entry->kind==XR_RBC_CALLABLE_ENTRY_ASSERT_CONDITION) {
        const XrRbcCodeOwner *owner=xr_rbc_module_code_owner(module);
        return owner && entry->producer==owner && entry->physical_function==UINT32_MAX &&
            !access.count && !access.window &&
            rbc_callable_accepts(module,rbc_value_signature(module,code,access.result),entry->callable);
    }
    if (entry->kind!=XR_RBC_CALLABLE_ENTRY_CODE || entry->physical_function!=access.index ||
        access.index>=module->function_count) return false;
    const XrRbcFunction *callee=&module->functions[access.index];
    const XrRbcValueCode *receiver=xr_rbc_module_value_code(module,access.index);
    if (!receiver || !callee->callable || callee->callable>module->callable_type_count ||
        receiver->error_type!=module->callable_types[callee->callable-1].error_type ||
        receiver->parameter_count != callee->parameter_count + callee->aggregate_parameter_count ||
        access.count!=callee->capture_count+(callee->state_capture && !environment) ||
        !rbc_callable_accepts(module,rbc_value_signature(module,code,access.result),callee->callable)) return false;
    if (rbc_sendable_signature(module,rbc_value_signature(module,code,access.result)) &&
        !rbc_worker_callback_entry(module,entry)) return false;
    const uint32_t *values=rbc_value_arguments(code,access);
    for (uint32_t p=0;p<callee->capture_count;++p)
        if (!rbc_value_capture_valid(module,code,function,values[p],callee->captures[p],environment,p)) return false;
    if (callee->state_capture && !environment && !rbc_value_scalar(code,function,values[callee->capture_count],XR_RBC_STATE)) return false;
    if (environment || !callee->capture_count) return !access.window;
    return access.window && access.window<=function->environment_count &&
        function->environments[access.window-1].producer==UINT32_MAX &&
        function->environments[access.window-1].callee==access.index;
}
/* The receiver of what a call through a function value returns. */
static bool rbc_value_callable_result(const XrRbcModule *module,const XrRbcValueCode *code,
    const XrRbcFunction *function,uint32_t value,XrRbcCallableValue result) {
    if (result.kind == XR_RBC_CALLABLE_AGGREGATE) {
        const XrLirValueHome *home = rbc_value_home(code, value);
        return home && !home->parameter && rbc_value_callable_pod(module, code, function, value, result);
    }
    if (result.kind==XR_RBC_CALLABLE_FUNCTION)
        return rbc_callable_accepts(module,rbc_value_signature(module,code,value),result.type+1);
    return result.kind==XR_RBC_CALLABLE_SCALAR ? result.type==XR_POD_UNIT ? !value :
        rbc_value_scalar(code,function,value,XR_RBC_BITS) :
        (result.kind == XR_RBC_CALLABLE_REFERENCE || result.kind == XR_RBC_CALLABLE_HOME) &&
        rbc_value_callable_argument(module,code,function,value,result) &&
        rbc_value_owner(module,code,value,true);
}
static bool rbc_value_function_access_valid(const XrRbcModule *module,const XrRbcValueCode *code,
    const XrRbcFunction *function,XrRbcValueAccess access) {
    if (access.operation==XR_RBC_VALUE_FUNCTION_NEW) return rbc_value_function_new_valid(module,code,function,access);
    if (access.operation==XR_RBC_VALUE_FUNCTION_CALL) {
        if (access.other || !access.index || access.index>module->callable_type_count ||
            access.index!=rbc_value_signature(module,code,access.source) ||
            access.first>code->argument_count || access.count>code->argument_count-access.first ||
            (access.count && !code->arguments) || access.window>=function->register_count) return false;
        const XrRbcCallableType *signature=&module->callable_types[access.index-1];
        if (signature->error_type || access.count!=signature->parameter_count) return false;
        for (uint32_t p = 0; p < access.count; ++p) {
            XrRbcCallableValue expected = signature->parameters[p].value;
            uint32_t value = code->arguments[access.first + p];
            if (expected.kind == XR_RBC_CALLABLE_AGGREGATE ?
                !rbc_value_callable_pod(module, code, function, value, expected) :
                !rbc_value_callable_argument(module, code, function, value, expected)) return false;
        }
        return rbc_value_callable_result(module, code, function, access.result, signature->result);
    }
    /* The same value again: neither side of the alias owns an environment. */
    return access.operation==XR_RBC_VALUE_FUNCTION_ALIAS && !access.index && !access.other && !access.first &&
        !access.count && !access.window && rbc_value_function(module,code,access.result,true) &&
        !rbc_value_home(code,access.result)->owner_count && rbc_value_function(module,code,access.source,false) &&
        !rbc_value_home(code,access.source)->owner_count && !rbc_value_home(code,access.source)->borrow_source &&
        rbc_callable_accepts(module,rbc_value_signature(module,code,access.result),rbc_value_signature(module,code,access.source));
}
