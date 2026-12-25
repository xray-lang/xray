/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_owned_function.inc.c - Exact code bindings recovered from genuine Env owners
 */
typedef struct RbcOwnedFunction {
    const XrRbcCodeOwner *code;
    XrtEnvironmentBorrow environment;
    uint32_t function;
    const XrRbcCallableEntry *entry;
    uint32_t json_type;
    const XrtValuePlan *json_plan;
} RbcOwnedFunction;

/* A raw dependency precedes its parent, except in an enum that holds an Array
 * of itself. That Array comes right before the enum, so naming either names
 * both. One receiving plan per raw id lets this cold check walk downward
 * without recursion or a second type pool. */
static bool rbc_owned_dependency(const XrtValueImage *image, const XrtValuePlan **plans, uint32_t id,
    const XrtValuePlan *plan, uint32_t before) {
    const bool pair=id && xrt_value_image_recursive_array_pair(image,id-1);
    if (!id || (id>=before && !(before && id==before+1 && xrt_value_image_recursive_array_pair(image,before-1))) ||
        !plan || (plans[id-1] && plans[id-1]!=plan)) return false;
    plans[id-1]=plan;
    if (!pair || plans[id]) return true;
    XrtValuePlanSpec array;
    if (xrt_value_plan_view(plan,&array)!=XRT_MANAGED_OK || !array.element) return false;
    plans[id]=array.element;
    return true;
}
static bool rbc_owned_part(const XrtValueImage *image, const XrtValuePlan **plans, uint32_t id,
    const XrtValuePlan *plan, uint32_t before) {
    return id ? rbc_owned_dependency(image,plans,id,plan,before) : !plan;
}
/* A signature names a class that holds such a function by its later row only. */
static bool rbc_owned_signature_type(const XrtValueImage *image, const XrtValuePlan **plans, uint32_t id,
    const XrtValuePlan *plan, bool object, uint32_t current) {
    return object ? !plan && xrt_value_image_signature_forward(image,current-1,id) :
        rbc_owned_dependency(image,plans,id,plan,current);
}
static XrtManagedStatus rbc_owned_plan_matches(const XrRbcCodeOwner *code,
    const XrtValuePlan *plan, uint32_t id) {
    const XrtValueImage *image=code->values;
    if (!image || !id || id>image->type_count) return XRT_MANAGED_ARGUMENT;
    size_t count=image->type_count;
    if (count>SIZE_MAX/sizeof(const XrtValuePlan *)) return XRT_MANAGED_OVERFLOW;
    const XrtValuePlan **plans=xr_calloc(count,sizeof(*plans));
    if (!plans) return XRT_MANAGED_OOM;
    plans[id-1]=plan;
    bool valid=true;
    for (uint32_t current=id;valid && current;--current) {
        if (!plans[current-1]) continue;
        const XrtValueImageType *row=&image->types[current-1];
        XrtValuePlanSpec view;
        valid=xrt_value_plan_view(plans[current-1],&view)==XRT_MANAGED_OK && view.kind==row->kind &&
            view.size==row->size && view.alignment==row->alignment && view.count==row->count &&
            view.owned_count==row->owned_count && view.dynamic_owners==(row->dynamic_owners!=0);
        for (uint32_t n=0;valid && n<row->owned_count;++n)
            valid=view.owned_offsets[n]==image->owned_offsets[row->first_owned+n];
        if (!valid) break;
        if (row->kind==XRT_VALUE_FUNCTION || row->kind==XRT_VALUE_ENVIRONMENT)
            valid=xr_rbc_code_owner_borrow(view.code)==code;
        else valid=!view.code.context && !view.code.retain && !view.code.drop;
        if (!valid) break;
        if (row->kind==XRT_VALUE_FUNCTION) {
            valid=view.signature.parameter_count==row->parameter_count && view.signature.flags==row->flags &&
                view.signature.throws==(row->throws!=0) &&
                rbc_owned_signature_type(image,plans,row->result,view.signature.result,
                    view.signature.object_result,current) &&
                rbc_owned_part(image,plans,row->element,view.element,current);
            for (uint32_t n=0;valid && n<row->parameter_count;++n) {
                XrtValueImageParameter parameter=image->parameters[row->first_parameter+n];
                XrtValueParameterSpec actual=view.signature.parameters[n];
                valid=(uint32_t)actual.mode==parameter.mode && actual.escaping==(parameter.escaping!=0) &&
                    rbc_owned_signature_type(image,plans,parameter.type,actual.type,actual.object,current);
            }
        } else if (row->kind==XRT_VALUE_ENVIRONMENT) {
            valid=view.entry.ordinal==row->entry_ordinal && view.capture_count==row->capture_count &&
                rbc_owned_dependency(image,plans,row->entry_signature,view.entry.signature,current);
            for (uint32_t n=0;valid && n<row->capture_count;++n) {
                XrtValueImageSlot capture=image->slots[row->first_capture+n];
                valid=view.captures[n].offset==capture.offset &&
                    rbc_owned_dependency(image,plans,capture.type,view.captures[n].type,current);
            }
        } else {
            /* Every other row names only its fields, its variants and the
             * plans that it is made of. A leaf names none. */
            valid=view.field_count==row->field_count && view.class_storage==row->class_storage &&
                view.sum.variant_count==row->variant_count && view.sum.tag_offset==row->sum_tag &&
                view.sum.tag_size==row->sum_tag_size && view.sum.payload_offset==row->sum_payload &&
                view.nullable.tag_offset==row->nullable_tag && view.nullable.payload_offset==row->nullable_payload &&
                (!rbc_json_capture_type(image,current) || xrt_value_plan_json_capture(&view)) &&
                rbc_owned_part(image,plans,row->nullable_element,view.nullable.element,current) &&
                rbc_owned_part(image,plans,row->element,view.element,current) &&
                rbc_owned_part(image,plans,row->class_parent,view.class_parent,current);
            for (uint32_t n=0;valid && n<row->variant_count;++n) {
                XrtValueImageVariant variant=image->variants[row->first_variant+n];
                XrtValueSumVariantSpec actual=view.sum.variants[n];
                valid=actual.field_begin==variant.first_field && actual.field_count==variant.field_count;
            }
            for (uint32_t n=0;valid && n<row->field_count;++n) {
                XrtValueImageSlot field=image->slots[row->first_field+n];
                XrtValueSlotSpec actual=view.fields[n];
                valid=actual.offset==field.offset && actual.flags==field.flags &&
                    actual.name_length==field.name_length && (!field.name_length ||
                        !memcmp(actual.name,image->names+field.name_offset,field.name_length)) &&
                    rbc_owned_part(image,plans,field.type,actual.type,current);
            }
        }
    }
    xr_free(plans);
    return valid ? XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT;
}
static XrtManagedStatus rbc_owned_function_borrow(const XrtFunction *binding, RbcOwnedFunction *output) {
    if (!binding || !binding->entry || !binding->owner || !output) return XRT_MANAGED_ARGUMENT;
    XrtEnvironmentBorrow environment={0};
    XrtManagedStatus status=xrt_environment_borrow_owned(binding->owner,&environment);
    if (status!=XRT_MANAGED_OK) return status;
    if (binding->environment!=(uintptr_t)environment.payload) return XRT_MANAGED_ARGUMENT;
    XrtValuePlanSpec shape;
    status=xrt_value_plan_view(environment.plan,&shape);
    if (status!=XRT_MANAGED_OK) return status;
    const XrRbcCodeOwner *code=xr_rbc_code_owner_borrow(shape.code);
    if (!code || !code->values) return XRT_MANAGED_ARGUMENT;
    for (size_t n=0;n<code->entry_count;++n) {
        const XrRbcCallableEntry *entry=&code->entries[n];
        if (binding->entry!=entry) continue;
        if (entry->source_function!=shape.entry.ordinal || !entry->environment_type ||
            entry->producer!=code || !entry->signature_type) return XRT_MANAGED_ARGUMENT;
        if (entry->kind==XR_RBC_CALLABLE_ENTRY_CODE) {
            if (entry->physical_function!=n || n>=code->function_count) return XRT_MANAGED_ARGUMENT;
        } else if (entry->kind!=XR_RBC_CALLABLE_ENTRY_ASSERT_CONDITION ||
            entry->physical_function!=UINT32_MAX || !entry->callable) return XRT_MANAGED_ARGUMENT;
        status=rbc_owned_plan_matches(code,environment.plan,entry->environment_type);
        if (status!=XRT_MANAGED_OK) return status;
        uint32_t json_type = 0;
        const XrtValuePlan *json_plan = NULL;
        const XrtValueImageType *row = &code->values->types[entry->environment_type - 1];
        for (uint32_t i = 0; i < row->capture_count; ++i) {
            uint32_t type = code->values->slots[row->first_capture + i].type;
            if (!row->dynamic_owners || !rbc_json_capture_type(code->values, type)) continue;
            if (json_type && (json_type != type || json_plan != shape.captures[i].type))
                return XRT_MANAGED_ARGUMENT;
            json_type = type;
            json_plan = shape.captures[i].type;
        }
        *output=(RbcOwnedFunction){code,environment,entry->physical_function,entry,json_type,json_plan};
        return XRT_MANAGED_OK;
    }
    return XRT_MANAGED_ARGUMENT;
}
