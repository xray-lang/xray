/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_map_admission.inc.c - Closed Map operations over authentic homes
 */
static bool rbc_value_nullable_map_scalar(const XrRbcModule *module,const XrRbcValueCode *code,
    const XrRbcFunction *function,uint32_t value, XrtValueKind kind) {
    bool boolean = kind == XRT_VALUE_MAP_STRING_BOOL;
    bool floating = kind == XRT_VALUE_MAP_STRING_F64;
    XrtValueKind element = boolean ? XRT_VALUE_BOOL : floating ? XRT_VALUE_F64 : XRT_VALUE_I64;
    const XrLirValueHome *home=rbc_value_home(code,value);
    const XrtValueImage *image=xr_rbc_module_value_image(module);
    if (!home || !image || !image->types || !home->type || home->type>image->type_count || home->owner_count ||
        !rbc_value_location_valid(function,code->locations[value]) ||
        code->locations[value].kind!=XR_RBC_VALUE_AGGREGATE) return false;
    const XrtValueImageType *type=&image->types[home->type-1];
    if (type->kind!=XRT_VALUE_NULLABLE || !type->nullable_element || type->nullable_element>image->type_count ||
        image->types[type->nullable_element-1].kind!=element || type->size!=home->size ||
        type->nullable_tag>=home->size || type->nullable_payload>home->size ||
        home->size-type->nullable_payload<(boolean ? 1u : 8u)) return false;
    XrRbcAggregateValue aggregate=function->aggregate_values[code->locations[value].index];
    if (aggregate.type>=module->aggregate_type_count || !module->aggregate_types) return false;
    XrPodType packed=module->aggregate_types[aggregate.type];
    return packed.kind==XR_POD_NULLABLE && packed.element==(boolean ? XR_POD_BOOL : floating ? XR_POD_F64 : XR_POD_I64) &&
        packed.physical.size==home->size && packed.physical.alignment==type->alignment;
}
static bool rbc_value_map_literal_valid(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, XrRbcValueAccess access) {
    if (!xr_rbc_module_code_owner(module) || !access.index || access.index > module->map_literal_count ||
        !module->map_literals || access.source || access.other || access.window != UINT32_MAX ||
        access.first > code->argument_count || access.count > code->argument_count - access.first ||
        (access.count && !code->arguments) || !rbc_value_map(module,code,access.result,true)) return false;
    XrtValueKind family = rbc_value_kind(module, code, access.result);
    bool strings = family == XRT_VALUE_MAP_STRING_STRING;
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    uint32_t destination = rbc_value_home(code,access.result)->type;
    bool typed = family == XRT_VALUE_MAP_STRING_JSON_SCALAR || family == XRT_VALUE_MAP_STRING_RECORD;
    uint32_t typed_element = typed ? image->types[destination-1].element : 0;
    const XrtMapLiteral *literal = &module->map_literals[access.index - 1];
    if ((literal->path_length != 0) != (literal->path != NULL) ||
        (literal->count != 0) != (literal->items != NULL) || literal->count > access.count) return false;
    uint32_t operand = 0;
    for (size_t n = 0; n < literal->count; ++n) {
        uint32_t kind = literal->items[n].kind;
        if (kind > 1 || operand >= access.count) return false;
        uint32_t value = code->arguments[access.first + operand++];
        if (!rbc_value_id(code,value)) return false;
        if (kind) {
            if (!rbc_value_map(module,code,value,false) || rbc_value_kind(module,code,value) != family ||
                (typed_element && rbc_value_home(code,value)->type != destination)) return false;
        } else {
            if (!rbc_value_string(module,code,value,false) || operand >= access.count) return false;
            value = code->arguments[access.first + operand++];
            if (!rbc_value_id(code,value)) return false;
            if (typed_element) {
                if (!rbc_value_inline(module,code,value,false) ||
                    rbc_value_home(code,value)->type != typed_element ||
                    (family == XRT_VALUE_MAP_STRING_RECORD && rbc_value_home(code,value)->parameter)) return false;
            } else if (strings ? !rbc_value_string(module,code,value,false) :
                !rbc_value_scalar(code,function,value,XR_RBC_BITS)) return false;
        }
    }
    return operand == access.count;
}
static bool rbc_value_map_access_valid(const XrRbcModule *module,const XrRbcValueCode *code,
    const XrRbcFunction *function,XrRbcValueAccess a) {
    if (a.first>code->argument_count || a.count>code->argument_count-a.first ||
        (a.count && !code->arguments) || a.index<XR_LIR_MAP_OP_NEW || a.index>XR_LIR_MAP_OP_VALUE_AT) return false;
    bool keyed_edit = a.index == XR_LIR_MAP_OP_SET || a.index == XR_LIR_MAP_OP_REMOVE;
    if ((a.source || a.other) && (!xr_rbc_module_code_owner(module) ||
        (!xr_lir_map_reads_key(a.index) && !keyed_edit))) return false;
    for (uint32_t p=0;p<a.count;++p) if (!rbc_value_id(code,code->arguments[a.first+p])) return false;
    const uint32_t *args=rbc_value_arguments(code,a);
    if (a.index==XR_LIR_MAP_OP_NEW) {
        if (a.window!=UINT32_MAX || (a.count&1u) || !rbc_value_map(module,code,a.result,true)) return false;
        XrtValueKind kind = rbc_value_kind(module,code,a.result);
        if (kind == XRT_VALUE_MAP_STRING_JSON_SCALAR) return a.count == 0;
        if (kind == XRT_VALUE_MAP_STRING_STRING || kind == XRT_VALUE_MAP_STRING_BOOL || kind == XRT_VALUE_MAP_STRING_F64) {
            XrtValueKind element = kind == XRT_VALUE_MAP_STRING_BOOL ? XRT_VALUE_ARRAY_BOOL :
                kind == XRT_VALUE_MAP_STRING_F64 ? XRT_VALUE_ARRAY_F64 : XRT_VALUE_ARRAY_STRING;
            return a.count == 2 && rbc_value_array(module,code,args[0],false) &&
                rbc_value_array(module,code,args[1],false) &&
                rbc_value_kind(module,code,args[0]) == XRT_VALUE_ARRAY_STRING &&
                rbc_value_kind(module,code,args[1]) == element;
        }
        if (kind != XRT_VALUE_MAP_STRING_I64) return false;
        for (uint32_t p=0;p<a.count;p+=2)
            if (!rbc_value_string(module,code,args[p],false) || !rbc_value_scalar(code,function,args[p+1],XR_RBC_BITS)) return false;
        return true;
    }
    bool mutate=a.index==XR_LIR_MAP_OP_SET || a.index==XR_LIR_MAP_OP_REMOVE || a.index==XR_LIR_MAP_OP_CLEAR;
    if (mutate) {
        uint32_t count=a.index==XR_LIR_MAP_OP_SET ? 3u : a.index==XR_LIR_MAP_OP_REMOVE ? 2u : 1u;
        if (a.count!=count) return false;
        XrtValueKind kind = rbc_value_kind(module,code,args[0]);
        bool json = kind == XRT_VALUE_MAP_STRING_JSON_SCALAR;
        bool records = kind == XRT_VALUE_MAP_STRING_RECORD;
        bool strings = kind == XRT_VALUE_MAP_STRING_STRING;
        bool local_set = records || strings || kind == XRT_VALUE_MAP_STRING_BOOL || kind == XRT_VALUE_MAP_STRING_F64;
        if ((!json && !local_set && kind!=XRT_VALUE_MAP_STRING_I64) ||
            (local_set && a.index != XR_LIR_MAP_OP_SET) ||
            !rbc_value_binding_valid(module,code,function,args[0]) || !code->homes->workspaces ||
            a.window>=code->homes->workspace_count ||
            (a.index==XR_LIR_MAP_OP_REMOVE ? !rbc_value_scalar(code,function,a.result,XR_RBC_BITS) : !!a.result)) return false;
        const XrLirHomeBinding *binding=rbc_value_binding(code,args[0]);
        const XrLirHomeWorkspace *workspace=&code->homes->workspaces[a.window];
        if (local_set && (binding->kind != XR_LIR_HOME_BINDING_LOCAL ||
            workspace->kind != XR_LIR_HOME_WORKSPACE_VALUE || workspace->value != args[0] ||
            workspace->first_owner == binding->first_owner || workspace->offset == binding->offset ||
            workspace->temporary_offset != SIZE_MAX || workspace->temporary_first_owner != SIZE_MAX)) return false;
        uint32_t slot = keyed_edit && xr_rbc_module_code_owner(module) ?
            rbc_local_map_binding_slot(xr_rbc_module_value_image(module), code->homes, args[0]) : 0;
        if (a.source != slot || a.other != (slot ? rbc_local_borrow_operand(code, args[1]) : 0))
            return false;
        bool landing=binding->kind==XR_LIR_HOME_BINDING_LANDING;
        if (landing != (workspace->kind==XR_LIR_HOME_WORKSPACE_LANDING)) return false;
        bool item_valid = count != 3;
        if (count == 3 && (json || records)) {
            const XrtValueImage *image = xr_rbc_module_value_image(module);
            uint32_t element = image->types[binding->type - 1].element;
            item_valid = rbc_value_inline(module,code,args[2],false) && rbc_value_home(code,args[2])->type == element;
        } else if (count == 3) item_valid = strings ? rbc_value_string(module,code,args[2],false) :
            rbc_value_scalar(code,function,args[2],XR_RBC_BITS);
        return workspace->type==binding->type && (landing ? workspace->first_owner==SIZE_MAX :
            workspace->first_owner<code->homes->frame.slot_count &&
            code->homes->frame.owned_offsets && code->homes->frame.owned_offsets[workspace->first_owner]==workspace->offset) &&
            (count==1 || rbc_value_string_borrow_operand(module,code,args[1])) && item_valid;
    }
    bool read = xr_lir_map_reads_key(a.index);
    if ((!read && a.window!=UINT32_MAX) || !a.count || !rbc_value_map(module,code,args[0],false)) return false;
    if (a.index==XR_LIR_MAP_OP_LEN) return a.count==1 && rbc_value_scalar(code,function,a.result,XR_RBC_BITS);
    XrtValueKind kind = rbc_value_kind(module,code,args[0]);
    bool strings = kind == XRT_VALUE_MAP_STRING_STRING;
    bool boolean = kind == XRT_VALUE_MAP_STRING_BOOL;
    bool floating = kind == XRT_VALUE_MAP_STRING_F64;
    bool json = kind == XRT_VALUE_MAP_STRING_JSON_SCALAR;
    bool records = kind == XRT_VALUE_MAP_STRING_RECORD;
    if (xr_lir_map_reads_position(a.index)) {
        if (!json || a.count != 2 || !rbc_value_scalar(code,function,args[1],XR_RBC_BITS)) return false;
        if (a.index == XR_LIR_MAP_OP_KEY_AT) return rbc_value_string(module,code,a.result,true);
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        return rbc_value_inline(module,code,a.result,true) &&
            rbc_value_home(code,a.result)->type == image->types[rbc_value_home(code,args[0])->type - 1].element;
    }
    if (records && a.index != XR_LIR_MAP_OP_INDEX && a.index != XR_LIR_MAP_OP_KEYS) return false;
    if ((json || boolean || floating) && !read && !xr_lir_map_is_snapshot(a.index)) return false;
    if (strings && a.index != XR_LIR_MAP_OP_GET && a.index != XR_LIR_MAP_OP_INDEX &&
        !xr_lir_map_is_snapshot(a.index)) return false;
    if (a.index==XR_LIR_MAP_OP_DISPLAY) return a.count==1 && rbc_value_string(module,code,a.result,true);
    if (xr_lir_map_is_snapshot(a.index)) {
        XrtValueKind result = rbc_value_kind(module,code,a.result);
        if (a.count != 1 || !rbc_value_container(module,code,a.result,true)) return false;
        if (a.index == XR_LIR_MAP_OP_KEYS || strings) return result == XRT_VALUE_ARRAY_STRING;
        if (!json) return result == (boolean ? XRT_VALUE_ARRAY_BOOL :
            floating ? XRT_VALUE_ARRAY_F64 : XRT_VALUE_ARRAY_I64);
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        return result == XRT_VALUE_ARRAY_INLINE &&
            image->types[rbc_value_home(code,a.result)->type - 1].element ==
                image->types[rbc_value_home(code,args[0])->type - 1].element;
    }
    if (!read || a.count!=2 || a.window != rbc_map_formal(code, args[0]) ||
        (a.window != UINT32_MAX && !code->map_formal_reads) ||
        !rbc_value_string_borrow_operand(module,code,args[1]) ||
        a.source != rbc_local_borrow_slot(code->homes, args[0]) ||
        a.other != rbc_local_borrow_operand(code, args[1])) return false;
    if ((json || records) && a.index != XR_LIR_MAP_OP_CONTAINS) {
        if (!rbc_value_inline(module,code,a.result,true)) return false;
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        const XrtValueImageType *map = &image->types[rbc_value_home(code,args[0])->type - 1];
        const XrLirValueHome *result = rbc_value_home(code,a.result);
        const XrtValueImageType *type = &image->types[result->type - 1];
        if (a.index == XR_LIR_MAP_OP_INDEX) return result->type == map->element;
        return a.index == XR_LIR_MAP_OP_GET && type->kind == XRT_VALUE_NULLABLE &&
            type->nullable_element == map->element;
    }
    if (strings && a.index == XR_LIR_MAP_OP_INDEX)
        return rbc_value_string(module, code, a.result, true);
    if (a.index==XR_LIR_MAP_OP_GET) return strings ?
        rbc_value_host_nullable_backing(module,code,a.result,XRT_VALUE_STRING) :
        rbc_value_nullable_map_scalar(module,code,function,a.result,kind);
    return rbc_value_scalar(code,function,a.result,XR_RBC_BITS);
}
