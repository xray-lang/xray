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
} RbcOwnedFunction;

typedef struct RbcOwnedRow { const XrtValuePlan *plan; bool matched; } RbcOwnedRow;

/* One receiving plan per raw id lets this cold check walk downward without
 * recursion or a second type pool. */
static bool rbc_owned_dependency(const XrtValueImage *image, RbcOwnedRow *rows, uint32_t id,
    const XrtValuePlan *plan, uint32_t parent) {
    if (!id || !plan || !xrt_value_image_dependency(image,parent-1,id) ||
        (rows[id-1].plan && rows[id-1].plan!=plan)) return false;
    rows[id-1].plan=plan;
    return true;
}
static bool rbc_owned_part(const XrtValueImage *image, RbcOwnedRow *rows, uint32_t id,
    const XrtValuePlan *plan, uint32_t parent) {
    return id ? rbc_owned_dependency(image,rows,id,plan,parent) : !plan;
}
static XrtManagedStatus rbc_owned_plan_matches(const XrRbcCodeOwner *code,
    const XrtValuePlan *plan, uint32_t id) {
    const XrtValueImage *image=code->values;
    if (!image || !id || id>image->type_count) return XRT_MANAGED_ARGUMENT;
    size_t count=image->type_count;
    if (count>SIZE_MAX/sizeof(RbcOwnedRow)) return XRT_MANAGED_OVERFLOW;
    RbcOwnedRow *rows=xr_calloc(count,sizeof(*rows));
    if (!rows) return XRT_MANAGED_OOM;
    rows[id-1].plan=plan;
    bool valid=true;
    /* Only a row of its own group can lie above a row that names it, so each
     * match in a group looks at the whole group again. */
    for (uint32_t next=id;valid && next;) {
        const uint32_t current=next;
        const XrtValueImageType *row=&image->types[current-1];
        if (!rows[current-1].plan || rows[current-1].matched) { --next; continue; }
        rows[current-1].matched=true;
        next=row->group_last ? row->group_last : current-1;
        XrtValuePlanSpec view;
        valid=xrt_value_plan_view(rows[current-1].plan,&view)==XRT_MANAGED_OK && view.kind==row->kind &&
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
                rbc_owned_dependency(image,rows,row->result,view.signature.result,current) &&
                rbc_owned_part(image,rows,row->element,view.element,current);
            for (uint32_t n=0;valid && n<row->parameter_count;++n) {
                XrtValueImageParameter parameter=image->parameters[row->first_parameter+n];
                XrtValueParameterSpec actual=view.signature.parameters[n];
                valid=(uint32_t)actual.mode==parameter.mode && actual.escaping==(parameter.escaping!=0) &&
                    rbc_owned_dependency(image,rows,parameter.type,actual.type,current);
            }
        } else if (row->kind==XRT_VALUE_ENVIRONMENT) {
            valid=view.entry.ordinal==row->entry_ordinal && view.capture_count==row->capture_count &&
                rbc_owned_dependency(image,rows,row->entry_signature,view.entry.signature,current);
            for (uint32_t n=0;valid && n<row->capture_count;++n) {
                XrtValueImageSlot capture=image->slots[row->first_capture+n];
                valid=view.captures[n].offset==capture.offset &&
                    rbc_owned_dependency(image,rows,capture.type,view.captures[n].type,current);
            }
        } else {
            /* Every other row names only its fields, its variants and the
             * plans that it is made of. A leaf names none. */
            valid=view.field_count==row->field_count && view.class_storage==row->class_storage &&
                view.sum.variant_count==row->variant_count && view.sum.tag_offset==row->sum_tag &&
                view.sum.tag_size==row->sum_tag_size && view.sum.payload_offset==row->sum_payload &&
                view.nullable.tag_offset==row->nullable_tag && view.nullable.payload_offset==row->nullable_payload &&
                (!rbc_json_capture_type(image,current) || xrt_value_plan_json_capture(&view)) &&
                rbc_owned_part(image,rows,row->nullable_element,view.nullable.element,current) &&
                rbc_owned_part(image,rows,row->element,view.element,current) &&
                rbc_owned_part(image,rows,row->key,view.key,current) &&
                rbc_owned_part(image,rows,row->class_parent,view.class_parent,current);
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
                    rbc_owned_part(image,rows,field.type,actual.type,current);
            }
        }
    }
    xr_free(rows);
    return valid ? XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT;
}
/* Whether ENTRY is a row of ENTRIES, and which. */
static XR_AINLINE bool rbc_callable_entry_index(const XrRbcCallableEntry *entries, size_t count, const void *entry,
    size_t *index) {
    const uintptr_t first=(uintptr_t)entries,address=(uintptr_t)entry;
    if (address<first || address-first>=count*sizeof(*entries) || (address-first)%sizeof(*entries)) return false;
    *index=(address-first)/sizeof(*entries);
    return true;
}
static bool rbc_value_own_plan(const XrRbcCodeOwner *, XrRbcStack *, uint32_t type, const XrtValuePlan *);
static XrtManagedStatus rbc_owned_function_borrow(XrRbcStack *stack, const XrtFunction *binding,
    RbcOwnedFunction *output) {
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
    size_t n=0;
    if (!rbc_callable_entry_index(code->entries,code->entry_count,binding->entry,&n)) return XRT_MANAGED_ARGUMENT;
    const XrRbcCallableEntry *entry=&code->entries[n];
    if (entry->source_function!=shape.entry.ordinal || !entry->environment_type ||
        entry->producer!=code || !entry->signature_type) return XRT_MANAGED_ARGUMENT;
    if (entry->kind==XR_RBC_CALLABLE_ENTRY_CODE) {
        if (entry->physical_function!=n || n>=code->function_count) return XRT_MANAGED_ARGUMENT;
    } else if (entry->kind!=XR_RBC_CALLABLE_ENTRY_ASSERT_CONDITION ||
        entry->physical_function!=UINT32_MAX || !entry->callable) return XRT_MANAGED_ARGUMENT;
    /* An environment that this execution made needs no comparison with the image. */
    if (!rbc_value_own_plan(code,stack,entry->environment_type,environment.plan)) {
        status=rbc_owned_plan_matches(code,environment.plan,entry->environment_type);
        if (status!=XRT_MANAGED_OK) return status;
    }
    *output=(RbcOwnedFunction){code,environment,entry->physical_function,entry};
    return XRT_MANAGED_OK;
}
