/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_map_admission.inc.c - Closed Map operations over authentic homes
 */
static bool rbc_value_nullable_i64(const XrRbcModule *module,const XrRbcValueCode *code,
    const XrRbcFunction *function,uint32_t value) {
    const XrLirValueHome *home=rbc_value_home(code,value);
    const XrtValueImage *image=xr_rbc_module_value_image(module);
    if (!home || !image || !image->types || !home->type || home->type>image->type_count || home->owner_count ||
        !rbc_value_location_valid(function,code->locations[value]) ||
        code->locations[value].kind!=XR_RBC_VALUE_AGGREGATE) return false;
    const XrtValueImageType *type=&image->types[home->type-1];
    if (type->kind!=XRT_VALUE_NULLABLE || !type->nullable_element || type->nullable_element>image->type_count ||
        image->types[type->nullable_element-1].kind!=XRT_VALUE_I64 || type->size!=home->size ||
        type->nullable_tag>=home->size || type->nullable_payload>home->size ||
        home->size-type->nullable_payload<sizeof(int64_t)) return false;
    XrRbcAggregateValue aggregate=function->aggregate_values[code->locations[value].index];
    if (aggregate.type>=module->aggregate_type_count || !module->aggregate_types) return false;
    XrPodType packed=module->aggregate_types[aggregate.type];
    return packed.kind==XR_POD_NULLABLE && packed.element==XR_POD_I64 &&
        packed.physical.size==home->size && packed.physical.alignment==type->alignment;
}
/* An operand or a result of exactly TYPE. A String operand can also be a
 * borrowed literal. */
static bool rbc_hash_item_valid(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, uint32_t value, uint32_t type, bool destination) {
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    if (image->types[type - 1].kind != XRT_VALUE_STRING)
        return rbc_value_inline_operand(module, code, function, value, type, destination);
    return destination ? rbc_value_string(module, code, value, true) : rbc_value_string_borrow_operand(module, code, value);
}
/* An Array whose elements are exactly TYPE. */
static bool rbc_hash_array_valid(const XrRbcModule *module, const XrRbcValueCode *code, uint32_t value,
    uint32_t type, bool destination) {
    if (!rbc_value_array(module, code, value, destination)) return false;
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    const XrtValueImageType *array = &image->types[rbc_value_home(code, value)->type - 1];
    const XrtBackingArrayKind packed = xrt_backing_array_kind_from_value(array->kind);
    return packed == XRT_BACKING_ARRAY_COUNT ? array->kind == XRT_VALUE_ARRAY_INLINE && array->element == type :
        image->types[type - 1].kind == xrt_backing_array_element_kind(packed);
}
/* The type of the keys in ROW and of its values, which a Set does not have. */
static inline uint32_t rbc_hash_key_type(const XrtValueImageType *row) {
    return row->kind == XRT_VALUE_SET ? row->element : row->key;
}
static inline uint32_t rbc_hash_value_type(const XrtValueImageType *row) {
    return row->kind == XRT_VALUE_SET ? 0 : row->element;
}
static bool rbc_value_map_literal_valid(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, XrRbcValueAccess access) {
    if (!xr_rbc_module_code_owner(module) || !access.index || access.index > module->map_literal_count ||
        !module->map_literals || access.source || access.other || access.window != UINT32_MAX ||
        access.first > code->argument_count || access.count > code->argument_count - access.first ||
        (access.count && !code->arguments) || !rbc_value_map(module,code,access.result,true)) return false;
    XrtValueKind family = rbc_value_kind(module, code, access.result);
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    const uint32_t destination = rbc_value_home(code,access.result)->type;
    const XrtValueImageType *table = family == XRT_VALUE_MAP ? &image->types[destination - 1] : NULL;
    if (family != XRT_VALUE_MAP_STRING_I64 && !table) return false;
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
                rbc_value_home(code,value)->type != destination) return false;
        } else {
            if (table ? !rbc_hash_item_valid(module, code, function, value, table->key, false) :
                    !rbc_value_string(module,code,value,false)) return false;
            if (operand >= access.count) return false;
            value = code->arguments[access.first + operand++];
            if (!rbc_value_id(code,value) || (table ?
                    !rbc_hash_item_valid(module, code, function, value, table->element, false) :
                    !rbc_value_scalar(code,function,value,XR_RBC_BITS))) return false;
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
        if (a.window!=UINT32_MAX || !rbc_value_map(module,code,a.result,true)) return false;
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        const XrtValueImageType *table = &image->types[rbc_value_home(code, a.result)->type - 1];
        if (xrt_value_kind_is_hash(table->kind)) {
            const uint32_t value = rbc_hash_value_type(table);
            return !a.count || (a.count == (value ? 2u : 1u) &&
                rbc_hash_array_valid(module, code, args[0], rbc_hash_key_type(table), false) &&
                (!value || rbc_hash_array_valid(module, code, args[1], value, false)));
        }
        if (a.count & 1u) return false;
        for (uint32_t p=0;p<a.count;p+=2)
            if (!rbc_value_string(module,code,args[p],false) || !rbc_value_scalar(code,function,args[p+1],XR_RBC_BITS)) return false;
        return true;
    }
    bool mutate=a.index==XR_LIR_MAP_OP_SET || a.index==XR_LIR_MAP_OP_REMOVE || a.index==XR_LIR_MAP_OP_CLEAR;
    if (mutate) {
        if (!a.count || !xrt_value_kind_is_map_or_set(rbc_value_kind(module, code, args[0])) ||
            !rbc_value_binding_valid(module, code, function, args[0])) return false;
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        const XrtValueImageType *table = &image->types[rbc_value_binding(code, args[0])->type - 1];
        const bool hash = xrt_value_kind_is_hash(table->kind);
        const uint32_t count = a.index == XR_LIR_MAP_OP_CLEAR ? 1u :
            a.index == XR_LIR_MAP_OP_SET && table->kind != XRT_VALUE_SET ? 3u : 2u;
        if (a.count != count || a.window != UINT32_MAX || (a.index == XR_LIR_MAP_OP_REMOVE ?
                !rbc_value_scalar(code, function, a.result, XR_RBC_BITS) : !!a.result)) return false;
        uint32_t slot = keyed_edit && xr_rbc_module_code_owner(module) ?
            rbc_local_map_binding_slot(image, code->homes, args[0]) : 0;
        if (a.source != slot || a.other) return false;
        if (hash) return (count == 1 ||
                rbc_hash_item_valid(module, code, function, args[1], rbc_hash_key_type(table), false)) &&
            (count != 3 || rbc_hash_item_valid(module, code, function, args[2], table->element, false));
        return (count == 1 || rbc_value_string_borrow_operand(module, code, args[1])) &&
            (count != 3 || rbc_value_scalar(code, function, args[2], XR_RBC_BITS));
    }
    bool read = xr_lir_map_reads_key(a.index);
    if ((!read && a.window!=UINT32_MAX) || !a.count || !rbc_value_map(module,code,args[0],false)) return false;
    if (a.index==XR_LIR_MAP_OP_LEN) return a.count==1 && rbc_value_scalar(code,function,a.result,XR_RBC_BITS);
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    const XrtValueImageType *table = &image->types[rbc_value_home(code, args[0])->type - 1];
    const bool hash = xrt_value_kind_is_hash(table->kind);
    const uint32_t key = hash ? rbc_hash_key_type(table) : 0, value = hash ? rbc_hash_value_type(table) : 0;
    const bool set = table->kind == XRT_VALUE_SET;
    if (a.index == XR_LIR_MAP_OP_DISPLAY) return !hash && a.count == 1 && rbc_value_string(module, code, a.result, true);
    if (xr_lir_map_reads_position(a.index)) {
        if (a.count != 2 || !rbc_value_scalar(code, function, args[1], XR_RBC_BITS)) return false;
        if (hash) return a.index == XR_LIR_MAP_OP_KEY_AT ?
            rbc_hash_item_valid(module, code, function, a.result, key, true) :
            value && rbc_hash_item_valid(module, code, function, a.result, value, true);
        return a.index == XR_LIR_MAP_OP_KEY_AT ? rbc_value_string(module, code, a.result, true) :
            rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
    }
    if (xr_lir_map_is_snapshot(a.index)) {
        const bool keys = a.index == XR_LIR_MAP_OP_KEYS;
        if (a.count != 1 || (!keys && set)) return false;
        if (hash) return rbc_hash_array_valid(module, code, a.result, keys ? key : value, true);
        return rbc_value_container(module, code, a.result, true) &&
            rbc_value_kind(module, code, a.result) == (keys ? XRT_VALUE_ARRAY_STRING : XRT_VALUE_ARRAY_I64);
    }
    if (!read || a.count != 2 || a.window != UINT32_MAX || a.source || a.other ||
        !(hash ? rbc_hash_item_valid(module, code, function, args[1], key, false) :
            rbc_value_string_borrow_operand(module, code, args[1]))) return false;
    if (a.index == XR_LIR_MAP_OP_CONTAINS) return rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
    if (set) return false;
    if (a.index == XR_LIR_MAP_OP_INDEX) return hash ? rbc_hash_item_valid(module, code, function, a.result, value, true) :
        rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
    if (!hash) return rbc_value_nullable_i64(module, code, function, a.result);
    const XrLirValueHome *result = rbc_value_home(code, a.result);
    return result && result->type && result->type <= image->type_count &&
        image->types[result->type - 1].kind == XRT_VALUE_NULLABLE &&
        image->types[result->type - 1].nullable_element == value &&
        rbc_value_inline_operand(module, code, function, a.result, result->type, true);
}
