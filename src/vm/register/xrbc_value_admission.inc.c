/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_admission.inc.c - Authentic typed operations and bounded SSA places
 */
#include "xir/xxir_task_result.h"

static const XrRbcValueCode *rbc_value_code(const XrRbcModule *module, const XrRbcFunction *function) {
    size_t index = (size_t)(function - module->functions);
    if (index >= module->function_count || index > UINT32_MAX) return NULL;
    return xr_rbc_module_value_code(module,(uint32_t)index);
}
static const XrLirValueHome *rbc_value_home(const XrRbcValueCode *code, uint32_t value) {
    return code && code->homes && code->homes->values && value && value <= code->value_count &&
        value <= code->homes->value_count ? &code->homes->values[value] : NULL;
}
static bool rbc_value_id(const XrRbcValueCode *code, uint32_t value) {
    return code && code->locations && value && value <= code->value_count;
}
static bool rbc_value_location_valid(const XrRbcFunction *f, XrRbcValueLocation location) {
    return location.kind == XR_RBC_VALUE_REGISTER ? location.index < f->register_count :
        location.kind == XR_RBC_VALUE_SPILL ? location.index >= f->reference_spill_count && location.index < f->spill_count :
        location.kind == XR_RBC_VALUE_AGGREGATE && location.index < f->aggregate_value_count;
}
static bool rbc_value_scalar(const XrRbcValueCode *code, const XrRbcFunction *f,
    uint32_t value, XrRbcRegisterKind kind) {
    if (!rbc_value_id(code,value)) return false;
    XrRbcValueLocation location = code->locations[value];
    const XrLirValueHome *home = rbc_value_home(code,value);
    if ((home && home->type) || !rbc_value_location_valid(f,location) ||
        location.kind == XR_RBC_VALUE_AGGREGATE) return false;
    return location.kind == XR_RBC_VALUE_SPILL ? kind == XR_RBC_BITS || kind == XR_RBC_STATE_REF :
        rbc_register_kind(f,location.index) == kind;
}
static bool rbc_value_string_shape(const XrRbcModule *module, const XrRbcValueCode *code,
    uint32_t value, bool destination) {
    const XrLirValueHome *home = rbc_value_home(code,value);
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    return home && image && image->types && home->type && home->type <= image->type_count &&
        image->types[home->type - 1].kind == XRT_VALUE_STRING && home->owner_count == 1 &&
        home->size == sizeof(XrtManagedHeader *) && code->locations[value].kind == XR_RBC_VALUE_NOWHERE &&
        (!destination || (!home->parameter && home->offset != SIZE_MAX &&
            home->first_owner < code->homes->frame.slot_count));
}
static bool rbc_value_string(const XrRbcModule *module, const XrRbcValueCode *code,
    uint32_t value, bool destination) {
    return rbc_value_string_shape(module,code,value,destination) &&
        !rbc_value_home(code,value)->literal_borrow;
}
static bool rbc_value_leaf_destination(const XrRbcModule *module, const XrRbcValueCode *code, uint32_t value) {
    const XrLirValueHome *home=rbc_value_home(code,value);
    const XrtValueImage *image=xr_rbc_module_value_image(module);
    if (!xr_rbc_module_code_owner(module) || !home || !image || !image->types || !home->type ||
        home->type > image->type_count) return false;
    const XrtValueImageType *type=&image->types[home->type-1];
    const XrtManagedFrameSpec *frame=&code->homes->frame;
    if (home->literal_borrow || type->size!=sizeof(XrtManagedHeader *) ||
        type->alignment!=_Alignof(XrtManagedHeader *) || type->owned_count!=1 ||
        type->first_owned>=image->owned_count || !image->owned_offsets || image->owned_offsets[type->first_owned] ||
        !code->homes->owned_frame_needed || !frame->owned_offsets || frame->payload_alignment<_Alignof(XrtManagedHeader *)) return false;
    return home->first_owner<frame->slot_count && !(home->offset%_Alignof(XrtManagedHeader *)) &&
        home->offset<=frame->payload_size && sizeof(XrtManagedHeader *)<=frame->payload_size-home->offset &&
        frame->owned_offsets[home->first_owner]==home->offset;
}
static bool rbc_value_string_destination(const XrRbcModule *module,const XrRbcValueCode *code,uint32_t value) {
    return rbc_value_string_shape(module, code, value, true) && rbc_value_leaf_destination(module, code, value);
}
static bool rbc_value_string_borrow_operand(const XrRbcModule *module, const XrRbcValueCode *code,
    uint32_t value) {
    const XrLirValueHome *home = rbc_value_home(code,value);
    return home && (home->literal_borrow ? rbc_value_literal_index(code,value) != 0 :
        rbc_value_string(module,code,value,false));
}
static const XrLirHomeBinding *rbc_value_binding(const XrRbcValueCode *code, uint32_t value) {
    return rbc_value_id(code,value) && code->homes && code->homes->bindings &&
        value<=code->homes->value_count && code->homes->bindings[value].type ? &code->homes->bindings[value] : NULL;
}
static bool rbc_value_binding_state_cap(const XrRbcValueCode *code,uint32_t value) {
    const XrLirHomeBinding *binding=rbc_value_binding(code,value);
    return binding && binding->kind==XR_LIR_HOME_BINDING_STATE_BORROW && binding->source==value;
}
static XrtValueKind rbc_value_kind(const XrRbcModule *module,const XrRbcValueCode *code,uint32_t value) {
    const XrLirValueHome *home=rbc_value_home(code,value);
    const XrLirHomeBinding *binding=rbc_value_binding(code,value);
    uint32_t type=binding ? binding->type : home ? home->type : 0;
    const XrtValueImage *image=xr_rbc_module_value_image(module);
    return type && image && image->types && type<=image->type_count ? image->types[type-1].kind : XRT_VALUE_UNIT;
}
static bool rbc_value_i64_ref(const XrRbcModule *module,const XrRbcValueCode *code,uint32_t value) {
    const XrLirHomeBinding *binding=rbc_value_binding(code,value);
    return binding && binding->kind==XR_LIR_HOME_BINDING_PARAMETER && !binding->source &&
        binding->parameter && binding->parameter<=code->parameter_count && code->parameters &&
        code->parameters[binding->parameter-1]==value && binding->offset==SIZE_MAX && binding->first_owner==SIZE_MAX &&
        code->locations[value].kind==XR_RBC_VALUE_NOWHERE && rbc_value_kind(module,code,value)==XRT_VALUE_I64;
}
static bool rbc_value_array(const XrRbcModule *module,const XrRbcValueCode *code,uint32_t value,bool destination) {
    const XrLirValueHome *home=rbc_value_home(code,value); XrtValueKind kind=rbc_value_kind(module,code,value);
    return home && xrt_value_kind_is_array(kind) && home->owner_count==1 &&
        home->size==sizeof(XrtManagedHeader *) && code->locations[value].kind==XR_RBC_VALUE_NOWHERE &&
        (!destination || (!home->parameter && home->offset!=SIZE_MAX &&
            home->first_owner<code->homes->frame.slot_count));
}
static bool rbc_protected_payload(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, uint32_t value, bool create) {
    XrtValueKind kind = rbc_value_kind(module, code, value);
    return ((kind == XRT_VALUE_UNIT || kind == XRT_VALUE_I64) &&
            rbc_value_scalar(code, function, value, XR_RBC_BITS)) ||
        (kind == XRT_VALUE_STRING && (create ? rbc_value_string_borrow_operand(module, code, value) :
            rbc_value_string_destination(module, code, value))) ||
        (kind == XRT_VALUE_ARRAY_I64 && rbc_value_array(module, code, value, !create) &&
            (create || rbc_value_leaf_destination(module, code, value)));
}
static bool rbc_value_module_array(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, uint32_t value) {
    const XrLirValueHome *home = rbc_value_home(code, value);
    const XrtModuleLayoutSpec *state = module->state_spec;
    if (!xr_rbc_module_code_owner(module) || !home || !home->module_array_slot || !state || !state->slots ||
        home->module_array_slot > state->slot_count || home->owner_count || home->parameter ||
        home->size != sizeof(XrtManagedHeader *)) return false;
    XrRbcValueLocation location = code->locations[value];
    if (!rbc_value_location_valid(function, location) || location.kind == XR_RBC_VALUE_AGGREGATE ||
        (location.kind == XR_RBC_VALUE_REGISTER && rbc_register_kind(function, location.index) != XR_RBC_BITS))
        return false;
    XrtModuleSlotSpec slot = state->slots[home->module_array_slot - 1];
    XrtValueKind kind = rbc_value_kind(module, code, value);
    return !(slot.flags & XRT_MODULE_SLOT_MUTABLE) && slot.type == home->type &&
        (kind == XRT_VALUE_ARRAY_I64 || kind == XRT_VALUE_ARRAY_U8 ||
         kind == XRT_VALUE_ARRAY_F64 || kind == XRT_VALUE_ARRAY_U64);
}
static bool rbc_value_map(const XrRbcModule *module,const XrRbcValueCode *code,uint32_t value,bool destination) {
    const XrLirValueHome *home=rbc_value_home(code,value);
    XrtValueKind kind = rbc_value_kind(module,code,value);
    return home && (kind == XRT_VALUE_MAP_STRING_I64 || kind == XRT_VALUE_MAP_STRING_STRING ||
        kind == XRT_VALUE_MAP_STRING_JSON_SCALAR || ((kind == XRT_VALUE_MAP_STRING_RECORD ||
            kind == XRT_VALUE_MAP_STRING_BOOL || kind == XRT_VALUE_MAP_STRING_F64) &&
            xr_rbc_module_code_owner(module))) && home->owner_count==1 &&
        home->size==sizeof(XrtManagedHeader *) && code->locations[value].kind==XR_RBC_VALUE_NOWHERE &&
        (!destination || (!home->parameter && home->offset!=SIZE_MAX &&
            home->first_owner<code->homes->frame.slot_count));
}
static bool rbc_value_set(const XrRbcModule *module,const XrRbcValueCode *code,uint32_t value,bool destination) {
    const XrLirValueHome *home=rbc_value_home(code,value);
    return xr_rbc_module_code_owner(module) && home && rbc_value_kind(module,code,value)==XRT_VALUE_SET_I64 &&
        home->owner_count==1 && home->size==sizeof(XrtManagedHeader *) &&
        code->locations[value].kind==XR_RBC_VALUE_NOWHERE &&
        (!destination || (!home->parameter && home->offset!=SIZE_MAX &&
            home->first_owner<code->homes->frame.slot_count));
}
static bool rbc_value_container(const XrRbcModule *module,const XrRbcValueCode *code,uint32_t value,bool destination) {
    return rbc_value_array(module,code,value,destination) || rbc_value_map(module,code,value,destination) || rbc_value_set(module,code,value,destination);
}
static bool rbc_value_function(const XrRbcModule *module,const XrRbcValueCode *code,uint32_t value,bool destination) {
    const XrLirValueHome *home=rbc_value_home(code,value);
    const XrtValueImage *image=xr_rbc_module_value_image(module);
    if (!home || !image || !home->type || home->type>image->type_count ||
        code->locations[value].kind!=XR_RBC_VALUE_NOWHERE) return false;
    const XrtValueImageType *type=&image->types[home->type-1];
    if (type->kind!=XRT_VALUE_FUNCTION || type->size!=sizeof(XrtFunction) ||
        type->alignment!=_Alignof(XrtFunction) || type->owned_count!=1 ||
        image->owned_offsets[type->first_owned]!=offsetof(XrtFunction,owner) || home->size!=type->size) return false;
    bool owned=home->transport==XR_LIR_CALLABLE_TRANSPORT_OWNED;
    if ((!owned && home->transport!=XR_LIR_CALLABLE_TRANSPORT_FRAME &&
            home->transport!=XR_LIR_CALLABLE_TRANSPORT_BORROW) || home->owner_count!=(owned ? 1u : 0u) ||
        (!owned && home->first_owner!=SIZE_MAX)) return false;
    return !destination || (!home->parameter && home->offset!=SIZE_MAX &&
        (!owned || home->first_owner<code->homes->frame.slot_count));
}
static bool rbc_value_cell(const XrRbcModule *module,const XrRbcValueCode *code,uint32_t value,bool destination) {
    if (!xr_rbc_module_code_owner(module)) return false;
    const XrLirValueHome *home=rbc_value_home(code,value);
    const XrtValueImage *image=xr_rbc_module_value_image(module);
    if (!home || !home->type || !image || !image->types || home->type>image->type_count ||
        code->locations[value].kind!=XR_RBC_VALUE_NOWHERE || home->size!=sizeof(XrtManagedHeader *) ||
        home->transport!=XR_LIR_CALLABLE_TRANSPORT_NONE || home->borrow_source || home->environment_type || home->view_workspace)
        return false;
    const XrtValueImageType *type=&image->types[home->type-1];
    if (type->kind!=XRT_VALUE_CELL || type->size!=sizeof(XrtManagedHeader *) || type->alignment!=_Alignof(XrtManagedHeader *) ||
        type->owned_count!=1 || !image->owned_offsets || type->first_owned>=image->owned_count ||
        image->owned_offsets[type->first_owned] || !type->element || type->element!=home->cell_payload_type ||
        type->element>image->type_count) return false;
    XrtValueKind payload=image->types[type->element-1].kind;
    if (payload!=XRT_VALUE_I64 && payload!=XRT_VALUE_MAP_STRING_I64) return false;
    if (home->parameter)
        return !destination && home->cell_transport==XR_LIR_CELL_TRANSPORT_BORROW && !home->owner_count &&
            home->offset==SIZE_MAX && home->first_owner==SIZE_MAX && home->parameter<=code->parameter_count &&
            code->parameters && code->parameters[home->parameter-1]==value && home->byte_count==1 &&
            code->homes->bytes && home->first_bytes<code->homes->byte_count &&
            !code->homes->bytes[home->first_bytes].offset && code->homes->bytes[home->first_bytes].size==home->size;
    const XrtManagedFrameSpec *frame=&code->homes->frame;
    if (home->cell_transport!=XR_LIR_CELL_TRANSPORT_OWNED || home->owner_count!=1 || home->byte_count ||
        !code->homes->owned_frame_needed || !frame->owned_offsets || frame->payload_alignment<type->alignment) return false;
    return home->first_owner<frame->slot_count && !(home->offset%type->alignment) && home->offset<=frame->payload_size &&
        home->size<=frame->payload_size-home->offset && frame->owned_offsets[home->first_owner]==home->offset;
}
/* A value whose owners its sum tag selects. An owned one has its own frame
 * value-home row, which leave and drain retire through the row's plan, and a
 * temporary row for replacement; a borrowed formal reads its caller's bytes
 * and has no row. Only an owned one is written. A borrowed value never names
 * a row, so no row is retired through two owners. */
static bool rbc_value_dynamic(const XrRbcValueCode *code,const XrLirValueHome *home,const XrtValueImageType *type,
    bool destination) {
    const XrtManagedFrameSpec *frame=&code->homes->frame;
    if ((type->kind!=XRT_VALUE_SUM && type->kind!=XRT_VALUE_NULLABLE && !xrt_value_kind_has_fields(type->kind)) ||
        !type->dynamic_owners ||
        home->owner_count || home->byte_count ||
        home->first_owner!=SIZE_MAX || home->size!=type->size || home->borrow_source) return false;
    if (!home->value_home) return !destination && !home->temporary_value_home && home->parameter &&
        home->offset==SIZE_MAX;
    if (home->value_home>frame->value_home_count || home->temporary_value_home>frame->value_home_count ||
        !home->temporary_value_home || home->temporary_value_home==home->value_home || !frame->value_homes ||
        !code->homes->value_home_types) return false;
    /* Each row names its type; execution resolves the plan. */
    const XrtManagedValueHome *row=&frame->value_homes[home->value_home-1];
    const XrtManagedValueHome *temporary=&frame->value_homes[home->temporary_value_home-1];
    return code->homes->value_home_types[home->value_home-1]==home->type &&
        code->homes->value_home_types[home->temporary_value_home-1]==home->type &&
        row->offset==home->offset && row->size==home->size &&
        temporary->size==home->size;
}
static bool rbc_value_dynamic_home(const XrRbcModule *module,const XrRbcValueCode *code,uint32_t value,bool destination) {
    const XrLirValueHome *home=rbc_value_home(code,value);
    const XrtValueImage *image=xr_rbc_module_value_image(module);
    return home && home->type && image && image->types && home->type<=image->type_count &&
        code->locations[value].kind==XR_RBC_VALUE_NOWHERE && image->types[home->type-1].dynamic_owners &&
        rbc_value_dynamic(code,home,&image->types[home->type-1],destination);
}
static bool rbc_value_inline(const XrRbcModule *module,const XrRbcValueCode *code,uint32_t value,bool destination) {
    const XrLirValueHome *home=rbc_value_home(code,value);
    const XrtValueImage *image=xr_rbc_module_value_image(module);
    if (!home || !home->type || !image || !image->types || home->type>image->type_count) return false;
    const XrtValueImageType *type=&image->types[home->type-1];
    if (xrt_value_image_record_has_atomic_field(image, type)) return false;
    /* A value with fields, a Nullable or a sum borrowed from its sum is read
     * in place through its address; it can never be a destination. */
    if (home->borrow_source && (type->dynamic_owners || xrt_value_kind_has_fields(type->kind) ||
        type->kind==XRT_VALUE_NULLABLE || type->kind==XRT_VALUE_SUM))
        return !destination && code->locations[value].kind==XR_RBC_VALUE_REGISTER && !home->value_home &&
            !home->owner_count && home->size==type->size;
    if (code->locations[value].kind!=XR_RBC_VALUE_NOWHERE) return false;
    if (type->kind==XRT_VALUE_FUNCTION) return rbc_value_function(module,code,value,destination);
    if (type->kind==XRT_VALUE_CELL) return rbc_value_cell(module,code,value,destination);
    if (type->dynamic_owners) return rbc_value_dynamic(code,home,type,destination);
    return (xrt_value_kind_has_fields(type->kind) || type->kind==XRT_VALUE_NULLABLE ||
        xrt_value_kind_is_atomic(type->kind) || type->kind==XRT_VALUE_PANIC_INFO || type->kind==XRT_VALUE_ERASED_ERROR ||
        xrt_value_kind_is_iterator(type->kind) || type->kind==XRT_VALUE_CLASS || type->kind==XRT_VALUE_MAP_STRING_JSON_SCALAR ||
        type->kind==XRT_VALUE_MAP_STRING_RECORD || xrt_value_kind_is_channel_endpoint(type->kind) || type->kind==XRT_VALUE_SUM) && home->size==type->size &&
        !type->dynamic_owners && home->owner_count==type->owned_count && (!destination || (!home->parameter && home->offset!=SIZE_MAX &&
            (!home->owner_count || home->first_owner<code->homes->frame.slot_count)));
}
static bool rbc_worker_callback_entry(const XrRbcModule *module, const XrRbcCallableEntry *entry) {
    if (!entry || entry->kind != XR_RBC_CALLABLE_ENTRY_CODE || entry->physical_function >= module->function_count)
        return false;
    const XrRbcFunction *target = &module->functions[entry->physical_function];
    if (target->state_capture || !target->callable || target->callable > module->callable_type_count ||
        (module->callable_types[target->callable - 1].flags & XR_LIR_CALLABLE_C_ABI)) return false;
    for (uint32_t p = 0; p < target->capture_count; ++p)
        if (target->captures[p].kind != XR_RBC_CALLABLE_SCALAR || target->captures[p].type != XR_POD_I64)
            return false;
    return true;
}

static bool rbc_task_argument(const XrRbcModule *module, const XrRbcValueCode *code, uint32_t value) {
    XrtValueKind kind=rbc_value_kind(module,code,value);
    if (kind == XRT_VALUE_FUNCTION) return rbc_value_function(module, code, value, false);
    if (kind==XRT_VALUE_STRING) return rbc_value_string_borrow_operand(module,code,value);
    if (kind==XRT_VALUE_ARRAY_I64) return rbc_value_array(module,code,value,false);
    if (kind==XRT_VALUE_CLASS) {
        const XrtValueImage *image=xr_rbc_module_value_image(module);
        uint32_t type=rbc_value_home(code,value)->type;
        return rbc_value_inline(module,code,value,false) &&
            (xrt_value_image_task_key_shape(image,type) || xrt_value_image_context_shape(image,type) ||
             xrt_value_image_net_storage(image,type));
    }
    return (kind == XRT_VALUE_ATOMIC_I64 || kind == XRT_VALUE_ATOMIC_BOOL ||
        (xrt_value_kind_is_channel_endpoint(kind) && !xrt_value_kind_is_local_channel(kind))) &&
        rbc_value_inline(module,code,value,false);
}
static bool rbc_task_error_row(const XrRbcModule *module, uint32_t error) {
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    return error && xr_rbc_module_code_owner(module) && image && image->types && error <= image->type_count &&
        rbc_callable_payloadless_sum_signature(&image->types[error - 1]);
}

static uint32_t rbc_task_value_error(const XrRbcValueCode *code, uint32_t value) {
    return code->task_value_errors && rbc_value_id(code, value) ? code->task_value_errors[value] : 0;
}

/* A worker without typed values takes scalar words, at least one of them a
 * Task handle that the spawn retains for the worker's run. */
static bool rbc_task_spawn_handles_valid(const XrRbcModule *module, const XrRbcValueCode *caller,
    const XrRbcFunction *function, const XrRbcFunction *worker, XrRbcValueAccess a, uint32_t logical, uint32_t hidden) {
    if ((hidden && !module->state_spec) || !worker->register_kinds || logical != a.count || worker->spill_parameter_count ||
        worker->capture_count || worker->state_capture || worker->cleanup_only ||
        worker->aggregate_parameter_count || worker->aggregate_result_type || worker->result_kind != XR_RBC_BITS) return false;
    const uint32_t *args = rbc_value_arguments(caller, a);
    bool task = false;
    for (uint32_t p = 0; p < a.count; ++p) {
        XrRbcRegisterKind kind = worker->register_kinds[p];
        if ((kind != XR_RBC_BITS && !xr_rbc_task_handle(kind)) || !rbc_value_scalar(caller, function, args[p], kind)) return false;
        task |= kind != XR_RBC_BITS;
    }
    /* Scalar spawns use the register form; only a Thread, which has no
     * register form, starts here without a managed argument. */
    return (task || (a.window & XR_RBC_SPAWN_THREAD)) &&
        rbc_value_scalar(caller, function, a.result, rbc_scalar_task_kind(worker));
}

/* A generator binds scalar words only, one for each of its formals; its
 * body keeps every managed value inside one step between yields. */
/* A stream's sources are borrowed: produce's Iterator after its capacity,
 * merge's receivers in the argument span. The Receiver is result's own. */
static bool rbc_stream_valid(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, XrRbcValueAccess a) {
    if (!xr_rbc_module_code_owner(module) || a.index || a.window ||
        rbc_value_kind(module, code, a.result) != XRT_VALUE_RECEIVER_I64 || !rbc_value_inline(module, code, a.result, true))
        return false;
    if (a.operation == XR_RBC_VALUE_CHANNEL_PRODUCE)
        return !a.first && !a.count && rbc_value_scalar(code, function, a.source, XR_RBC_BITS) &&
            rbc_value_kind(module, code, a.other) == XRT_VALUE_ITERATOR_I64 && rbc_value_inline(module, code, a.other, false);
    if (a.source || a.other || !a.count || a.count > XRT_STREAM_SOURCES || !code->arguments || a.first > code->argument_count ||
        a.count > code->argument_count - a.first) return false;
    const uint32_t *args = rbc_value_arguments(code, a);
    for (uint32_t p = 0; p < a.count; ++p)
        if (rbc_value_kind(module, code, args[p]) != XRT_VALUE_RECEIVER_I64 || !rbc_value_inline(module, code, args[p], false))
            return false;
    return true;
}
static bool rbc_generator_new_valid(const XrRbcModule *module, const XrRbcValueCode *caller,
    const XrRbcFunction *function, XrRbcValueAccess a) {
    if (a.index >= module->function_count || !xr_rbc_module_code_owner(module) || a.source || a.other || a.window ||
        a.count > XRT_GENERATOR_ARGUMENTS || (a.count && !caller->arguments) ||
        a.first > caller->argument_count || a.count > caller->argument_count - a.first ||
        !rbc_value_inline(module,caller,a.result,true))
        return false;
    const XrRbcFunction *body = &module->functions[a.index];
    const XrRbcValueCode *callee = xr_rbc_module_value_code(module, a.index);
    XrtValueKind iterator = rbc_value_kind(module, caller, a.result);
    if (!xrt_value_kind_is_iterator(iterator) ||
        body->generator_element != (iterator == XRT_VALUE_ITERATOR_RUNE ? XRT_VALUE_RUNE : XRT_VALUE_I64) ||
        !callee || !body->unit_result || body->parameter_count != a.count ||
        body->parameter_count > body->register_count || callee->parameter_count != a.count ||
        (a.count && !callee->parameters) || callee->error_type || body->callable || body->capture_count ||
        body->state_capture || body->cleanup_only || body->spill_parameter_count ||
        body->aggregate_parameter_count || body->aggregate_result_type) return false;
    const uint32_t *args = rbc_value_arguments(caller, a);
    for (uint32_t p = 0; p < a.count; ++p) {
        uint32_t formal = callee->parameters[p];
        if (rbc_value_string(module, callee, formal, false)) {
            if (!rbc_value_string_borrow_operand(module, caller, args[p])) return false;
        } else if (!rbc_value_scalar(callee, body, formal, XR_RBC_BITS) ||
            !rbc_value_scalar(caller, function, args[p], XR_RBC_BITS) ||
            rbc_value_boolean(caller, args[p]) != rbc_value_boolean(callee, formal)) return false;
    }
    return true;
}

/* Each formal receives its own retained header, Task owner or complete scalar bits. */
/* A spawned worker's captures arrive as its leading arguments, as a closure
 * call copies them in; only by-value captures can. */
static bool rbc_task_captures_valid(const XrRbcFunction *worker) {
    for (uint32_t p = 0; p < worker->capture_count; ++p)
        if (worker->captures[p].kind != XR_RBC_CALLABLE_SCALAR && worker->captures[p].kind != XR_RBC_CALLABLE_HOME) return false;
    return true;
}
static bool rbc_task_spawn_valid(const XrRbcModule *module, const XrRbcValueCode *caller,
    const XrRbcFunction *function, XrRbcValueAccess a) {
    if (a.index >= module->function_count || !xr_rbc_module_code_owner(module) ||
        (a.window & ~(uint32_t)(XR_RBC_SPAWN_MAIN | XR_RBC_SPAWN_BACKGROUND | XR_RBC_SPAWN_PINNED | XR_RBC_SPAWN_THREAD)) ||
        ((a.window & XR_RBC_SPAWN_MAIN) && (a.window & XR_RBC_SPAWN_PINNED)) ||
        ((a.window & XR_RBC_SPAWN_THREAD) && a.window != (XR_RBC_SPAWN_THREAD | XR_RBC_SPAWN_PINNED)) || a.source || a.other ||
        (a.count && !caller->arguments) ||
        a.first > caller->argument_count || a.count > caller->argument_count - a.first) return false;
    const XrRbcFunction *worker = &module->functions[a.index];
    const XrRbcValueCode *callee = xr_rbc_module_value_code(module, a.index);
    if (worker->parameter_count > worker->register_count || worker->generator_element) return false;
    uint32_t logical = rbc_worker_arguments(worker);
    uint32_t hidden = worker->parameter_count - logical;
    if (!callee) return rbc_task_spawn_handles_valid(module, caller, function, worker, a, logical, hidden);
    if ((hidden && !module->state_spec) || (callee->parameter_count && !callee->parameters) ||
        callee->parameter_count != (uint64_t)a.count + hidden ||
        !rbc_task_captures_valid(worker) || worker->state_capture || worker->cleanup_only ||
        worker->aggregate_parameter_count || worker->aggregate_result_type ||
        logical > a.count || worker->spill_parameter_count != a.count - logical ||
        (worker->result_kind != XR_RBC_BITS && worker->result_kind != XR_RBC_STRING && worker->result_kind != XR_RBC_ARRAY_I64)) return false;
    if (callee->error_type) {
        /* The observer rebuilds a business error from its variant ordinal. */
        const XrtValueImage *image=xr_rbc_module_value_image(module);
        if (worker->callable || !image || !image->types || callee->error_type>image->type_count ||
            !rbc_callable_payloadless_sum_signature(&image->types[callee->error_type-1])) return false;
    }
    const uint32_t *args = rbc_value_arguments(caller, a);
    bool managed = false;
    for (uint32_t p = 0; p < a.count; ++p) {
        uint32_t param = callee->parameters[p];
        if (rbc_value_scalar(callee, worker, param, XR_RBC_BITS)) {
            if (!rbc_value_scalar(caller, function, args[p], XR_RBC_BITS) ||
                rbc_value_boolean(caller, args[p]) != rbc_value_boolean(callee, param)) return false;
            continue;
        }
        XrRbcRegisterKind task = worker->register_kinds && p < worker->register_count ? worker->register_kinds[p] : XR_RBC_BITS;
        if (xr_rbc_task_handle(task) && rbc_value_scalar(callee, worker, param, task)) {
            if (!rbc_value_scalar(caller, function, args[p], task)) return false;
            managed = true;
            continue;
        }
        const XrLirValueHome *home = rbc_value_home(callee, param);
        if (!home || home->parameter != p + 1) return false;
        XrtValueKind kind = rbc_value_kind(module, callee, param);
        if (kind == XRT_VALUE_FUNCTION) {
            const XrLirValueHome *incoming = rbc_value_home(caller, args[p]);
            if (a.window || !incoming || incoming->type != home->type) return false;
            if (incoming->transport != XR_LIR_CALLABLE_TRANSPORT_OWNED) {
                const XrtValueImage *image = xr_rbc_module_value_image(module);
                if (incoming->transport != XR_LIR_CALLABLE_TRANSPORT_BORROW || !incoming->parameter ||
                    incoming->parameter > caller->parameter_count || !caller->parameters ||
                    caller->parameters[incoming->parameter - 1] != args[p] ||
                    incoming->parameter - 1 < function->capture_count ||
                    !rbc_callable_parameter_owned(module, function, incoming->parameter - 1) ||
                    !image || !image->types || !home->type || home->type > image->type_count ||
                    !(image->types[home->type - 1].flags & XRT_VALUE_SENDABLE)) return false;
            }
        }
        if (kind == XRT_VALUE_CLASS && (a.window & ~(uint32_t)XR_RBC_SPAWN_MAIN) &&
            xrt_value_image_net_storage(xr_rbc_module_value_image(module), home->type)) return false;
        if ((kind == XRT_VALUE_ARRAY_I64 && a.count != 1) ||
            !rbc_task_argument(module, callee, param) || !rbc_task_argument(module, caller, args[p]) ||
            rbc_value_kind(module, caller, args[p]) != kind ||
            (kind==XRT_VALUE_CLASS && rbc_value_home(caller,args[p])->type!=home->type)) return false;
        managed = true;
    }
    bool array = worker->result_kind == XR_RBC_ARRAY_I64;
    bool string = worker->result_kind == XR_RBC_STRING;
    XrtValueKind expected = array ? XRT_VALUE_ARRAY_I64 : string ? XRT_VALUE_STRING :
        worker->unit_result ? XRT_VALUE_UNIT : worker->bool_result ? XRT_VALUE_BOOL : XRT_VALUE_I64;
    /* A worker with no value homes, only ever a Thread's scalar body here,
     * returns its scalar in a register. */
    uint32_t result_type = rbc_result_value_type(callee);
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    if (xrt_value_image_capture_result(image, result_type))
        return !callee->error_type && worker->result_kind == XR_RBC_BITS &&
            !(a.window & (XR_RBC_SPAWN_THREAD | XR_RBC_SPAWN_BACKGROUND)) &&
            rbc_value_scalar(caller, function, a.result, XR_RBC_TASK_CAPTURE);
    bool result = result_type ? rbc_image_value_kind(xr_rbc_module_value_image(module), result_type) == expected :
        !array && !string;
    return (managed || string || array || callee->error_type || (a.window & XR_RBC_SPAWN_THREAD)) && result &&
        rbc_value_scalar(caller, function, a.result, array ? XR_RBC_TASK_ARRAY_I64 : string ? XR_RBC_TASK_STRING : rbc_scalar_task_kind(worker));
}
static bool rbc_value_owner(const XrRbcModule *module,const XrRbcValueCode *code,uint32_t value,bool destination) {
    return rbc_value_string(module,code,value,destination) || rbc_value_container(module,code,value,destination) ||
        rbc_value_inline(module,code,value,destination);
}
static bool rbc_value_exact_home(const XrRbcModule *module, const XrRbcValueCode *code,
    uint32_t value, uint32_t type, bool destination) {
    const XrLirValueHome *home = rbc_value_home(code, value);
    return home && home->type == type && (rbc_value_array(module, code, value, destination) ||
        rbc_value_inline(module, code, value, destination));
}
static const XrtValueImageType *rbc_value_host_nullable_element(const XrRbcModule *module,
    const XrRbcValueCode *code, uint32_t value) {
    if (!rbc_value_inline(module, code, value, true)) return NULL;
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    const XrLirValueHome *home = rbc_value_home(code, value);
    const XrtValueImageType *type = &image->types[home->type - 1];
    const XrtManagedFrameSpec *frame = &code->homes->frame;
    const size_t owner = offsetof(XrtHostNullableOwner, owner);
    if (type->kind != XRT_VALUE_NULLABLE || !type->nullable_element || type->nullable_element >= home->type ||
        type->size != sizeof(XrtHostNullableOwner) || type->alignment != _Alignof(XrtHostNullableOwner) ||
        type->nullable_tag != offsetof(XrtHostNullableOwner, present) || type->nullable_payload != owner ||
        type->owned_count != 1 || !image->owned_offsets || type->first_owned >= image->owned_count ||
        image->owned_offsets[type->first_owned] != owner || !frame->owned_offsets ||
        frame->payload_alignment < type->alignment || home->first_owner >= frame->slot_count) return NULL;
    size_t base = home->offset;
    if (base % type->alignment || base > frame->payload_size || type->size > frame->payload_size - base ||
        frame->owned_offsets[home->first_owner] != base + owner) return NULL;
    return &image->types[type->nullable_element - 1];
}
static bool rbc_value_pipe_open_home(const XrRbcModule *module, const XrRbcValueCode *code, uint32_t value) {
    if (!rbc_value_inline(module, code, value, true)) return false;
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    const XrLirValueHome *home = rbc_value_home(code, value);
    const XrtValueImageType *type = &image->types[home->type - 1];
    if (type->kind != XRT_VALUE_NULLABLE || !xrt_value_image_type_owner_free(type) ||
        !type->nullable_element || type->nullable_element >= home->type) return false;
    const XrtValueImageType *pair = &image->types[type->nullable_element - 1];
    if (pair->kind != XRT_VALUE_TUPLE || pair->field_count != 2 ||
        pair->first_field > image->slot_count || image->slot_count - pair->first_field < 2) return false;
    const XrtValueImageSlot *fields = image->slots + pair->first_field;
    return rbc_image_value_kind(image, fields[0].type) == XRT_VALUE_I64 &&
        rbc_image_value_kind(image, fields[1].type) == XRT_VALUE_I64;
}
static bool rbc_value_file_storage(const XrRbcModule *module, const XrRbcValueCode *code, uint32_t value, bool optional) {
    const XrtValueImageType *type;
    if (optional) type = rbc_value_host_nullable_element(module, code, value);
    else {
        if (!rbc_value_inline(module, code, value, false)) return false;
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        type = &image->types[rbc_value_home(code, value)->type - 1];
    }
    return type && type->kind == XRT_VALUE_CLASS && type->class_storage == XR_NATIVE_DECLARATION_FILE_STORAGE;
}
static bool rbc_value_host_nullable_backing(const XrRbcModule *module, const XrRbcValueCode *code,
    uint32_t value, XrtValueKind kind) {
    const XrtValueImageType *type = rbc_value_host_nullable_element(module, code, value);
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    return type && type->kind == kind && type->size == sizeof(XrtManagedHeader *) &&
        type->alignment == _Alignof(XrtManagedHeader *) && type->owned_count == 1 &&
        type->first_owned < image->owned_count && !image->owned_offsets[type->first_owned];
}
/* An owner-free Tuple (possibly wrapped in Nullable) can leave the outer
 * activation as natural bytes and its original image type. */
static bool rbc_inline_tuple_result(const XrtValueImage *image, uint32_t type) {
    if (!image || !image->types || !type || type > image->type_count) return false;
    for (;;) {
        const XrtValueImageType *row = &image->types[type - 1];
        if (!xrt_value_image_type_owner_free(row) || !row->size) return false;
        if (row->kind == XRT_VALUE_TUPLE) return true;
        if (row->kind != XRT_VALUE_NULLABLE || !row->nullable_element || row->nullable_element >= type) return false;
        type = row->nullable_element;
    }
}
static const XrtValueImageType *rbc_select_tuple(const XrtValueImage *image, uint32_t id) {
    if (!id || id > image->type_count) return NULL;
    const XrtValueImageType *row = &image->types[id - 1];
    return row->kind == XRT_VALUE_TUPLE && image->slots && row->first_field <= image->slot_count &&
        row->field_count <= image->slot_count - row->first_field ? row : NULL;
}
static bool rbc_select_field_fits(const XrtValueImageType *row, const XrtValueImageSlot *field, size_t size) {
    return field->offset <= row->size && size <= row->size - field->offset;
}
static bool rbc_select_arm_kind(const XrtValueImage *image, uint32_t id, XrtChannelI64ArmKind *kind) {
    XrtValueKind endpoint = rbc_image_value_kind(image, id);
    if (endpoint == XRT_VALUE_RECEIVER_I64 || endpoint == XRT_VALUE_RECEIVER_STRING) {
        *kind = endpoint == XRT_VALUE_RECEIVER_STRING ? XRT_SELECT_STRING_RECEIVE : XRT_SELECT_I64_RECEIVE;
        return true;
    }
    const XrtValueImageType *row = rbc_select_tuple(image, id);
    if (!row || !row->field_count) return false;
    const XrtValueImageSlot *fields = image->slots + row->first_field;
    if (!rbc_select_field_fits(row, fields, sizeof(XrtManagedHeader *))) return false;
    endpoint = rbc_image_value_kind(image, fields[0].type);
    if (row->field_count == 1 && (endpoint == XRT_VALUE_RECEIVER_I64 || endpoint == XRT_VALUE_RECEIVER_STRING)) {
        *kind = endpoint == XRT_VALUE_RECEIVER_STRING ? XRT_SELECT_STRING_CLOSED : XRT_SELECT_I64_CLOSED;
        return true;
    }
    bool text = endpoint == XRT_VALUE_SENDER_STRING;
    if (row->field_count != 2 || (!text && endpoint != XRT_VALUE_SENDER_I64) ||
        !rbc_select_field_fits(row, &fields[1], text ? sizeof(XrtManagedHeader *) : sizeof(int64_t)) ||
        rbc_image_value_kind(image, fields[1].type) != (text ? XRT_VALUE_STRING : XRT_VALUE_I64)) return false;
    *kind = text ? XRT_SELECT_STRING_SEND : XRT_SELECT_I64_SEND;
    return true;
}
static bool rbc_select_valid(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *fn, XrRbcValueAccess access) {
    bool timed = access.index == XRT_SELECT_I64_AFTER;
    if (access.index > XRT_SELECT_I64_AFTER || access.source || access.other || access.window ||
        access.count <= (uint32_t)timed || access.count - (uint32_t)timed > UINT16_MAX || !code->arguments ||
        access.first > code->argument_count || access.count > code->argument_count - access.first ||
        !rbc_value_inline(module, code, access.result, true)) return false;
    uint32_t arms = access.count - (uint32_t)timed;
    const uint32_t *args = code->arguments + access.first;
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    const XrtValueImageType *tuple = rbc_select_tuple(image, rbc_value_home(code, access.result)->type);
    if (!tuple || tuple->dynamic_owners || tuple->field_count != arms + 1) return false;
    const XrtValueImageSlot *fields = image->slots + tuple->first_field;
    if (!rbc_select_field_fits(tuple, fields, sizeof(int64_t)) ||
        rbc_image_value_kind(image, fields[0].type) != XRT_VALUE_I64) return false;
    size_t owners = 0;
    for (uint32_t i = 0; i < arms; ++i) {
        XrtChannelI64ArmKind kind;
        if (!rbc_value_inline(module, code, args[i], false) ||
            !rbc_select_arm_kind(image, rbc_value_home(code, args[i])->type, &kind) ||
            rbc_image_value_kind(image, fields[i + 1].type) != XRT_VALUE_NULLABLE) return false;
        const XrtValueImageType *option = &image->types[fields[i + 1].type - 1];
        bool text = kind >= XRT_SELECT_STRING_RECEIVE;
        if (!rbc_select_field_fits(tuple, &fields[i + 1], option->size) || option->nullable_tag >= option->size ||
            option->nullable_payload > option->size ||
            (text ? sizeof(XrtManagedHeader *) : sizeof(int64_t)) > option->size - option->nullable_payload ||
            rbc_image_value_kind(image, option->nullable_element) != (text ? XRT_VALUE_STRING : XRT_VALUE_I64)) return false;
        if (text) {
            if (!image->owned_offsets || owners >= tuple->owned_count || tuple->first_owned >= image->owned_count ||
                owners >= image->owned_count - tuple->first_owned ||
                image->owned_offsets[tuple->first_owned+owners] != fields[i+1].offset + option->nullable_payload)
                return false;
            ++owners;
        }
    }
    if (owners != tuple->owned_count) return false;
    return !timed || rbc_value_scalar(code, fn, args[arms], XR_RBC_BITS);
}
static bool rbc_image_optional_i64(const XrtValueImage *image, uint32_t type,
    XrPodLayout scalar, XrPodLayout optional) {
    const XrtValueImageType *row = &image->types[type - 1];
    if (row->kind != XRT_VALUE_NULLABLE || !xrt_value_image_type_owner_free(row) ||
        !row->nullable_element || row->nullable_element >= type || row->nullable_tag ||
        row->nullable_payload != scalar.alignment || row->size != optional.size ||
        row->alignment != optional.alignment) return false;
    const XrtValueImageType *element = &image->types[row->nullable_element - 1];
    return element->kind == XRT_VALUE_I64 && xrt_value_image_type_owner_free(element) &&
        element->size == scalar.size && element->alignment == scalar.alignment;
}
static bool rbc_value_state_group(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, XrRbcValueAccess access) {
    const XrtModuleLayoutSpec *state = module->state_spec;
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    if (access.result || !rbc_value_scalar(code, function, access.source, XR_RBC_STATE) ||
        !rbc_value_inline(module, code, access.other, false) || !state || !state->slots || !state->values ||
        !state->values->types || access.index >= state->slot_count || !image->slots) return false;
    const XrtValueImageType *type = &image->types[rbc_value_home(code, access.other)->type - 1];
    if (type->kind != XRT_VALUE_TUPLE || !type->field_count ||
        type->field_count > state->slot_count - access.index || type->first_field > image->slot_count ||
        type->field_count > image->slot_count - type->first_field) return false;
    bool pair = type->field_count == 2 && type->owned_count == 2 && !type->dynamic_owners;
    bool text = pair && rbc_image_value_kind(image, image->slots[type->first_field].type) == XRT_VALUE_SENDER_STRING;
    if (!pair && !xrt_value_image_type_owner_free(type)) return false;
    size_t offset = 0, alignment = 1;
    uint32_t owner = state->slots[access.index].module;
    for (size_t n = 0; n < type->field_count; ++n) {
        XrtModuleSlotSpec slot = state->slots[access.index + n];
        XrtValueImageSlot field = image->slots[type->first_field + n];
        if (slot.module != owner || !slot.type || slot.type > state->values->type_count ||
            field.type != slot.type || field.type > image->type_count || field.name_length ||
            (pair && (slot.flags & XRT_MODULE_SLOT_MUTABLE))) return false;
        XrtValueKind kind = rbc_image_value_kind(image,field.type);
        size_t width = pair ? sizeof(XrtManagedHeader *) : kind == XRT_VALUE_BOOL ? 1 : sizeof(uint64_t);
        size_t field_alignment = width;
        if (!pair && kind == XRT_VALUE_NULLABLE) {
            XrPodLayout scalar, optional;
            if (!xr_pod_scalar_layout(XR_POD_I64, &scalar) || !xr_pod_nullable_layout(scalar, &optional) ||
                !rbc_image_optional_i64(image, field.type, scalar, optional) ||
                !rbc_image_optional_i64(state->values, slot.type, scalar, optional)) return false;
            width = optional.size;
            field_alignment = optional.alignment;
        } else if (!pair && kind != XRT_VALUE_I64 && kind != XRT_VALUE_BOOL && kind != XRT_VALUE_F64) return false;
        if (offset > SIZE_MAX - (field_alignment - 1)) return false;
        offset = (offset + field_alignment - 1) & ~(field_alignment - 1);
        if (alignment < field_alignment) alignment = field_alignment;
        if (pair) kind = text ? (n ? XRT_VALUE_RECEIVER_STRING : XRT_VALUE_SENDER_STRING) :
            (n ? XRT_VALUE_RECEIVER_I64 : XRT_VALUE_SENDER_I64);
        if (slot.size != width || slot.alignment != field_alignment ||
            field.offset != offset || offset > type->size || width > type->size - offset ||
            image->types[field.type - 1].kind != kind || state->values->types[slot.type - 1].kind != kind) return false;
        offset += width;
    }
    return alignment == type->alignment && offset <= SIZE_MAX - (alignment - 1) &&
        ((offset + alignment - 1) & ~(alignment - 1)) == type->size;
}
static bool rbc_value_pod(const XrRbcModule *module,const XrRbcValueCode *code,
    const XrRbcFunction *function,uint32_t value,uint32_t result) {
    const XrLirValueHome *home=rbc_value_home(code,value);
    const XrtValueImage *image=xr_rbc_module_value_image(module);
    if (!home || !home->type || home->owner_count || !image || !image->types || home->type>image->type_count ||
        !result || result>module->aggregate_type_count || !module->aggregate_types ||
        !rbc_value_location_valid(function,code->locations[value]) ||
        code->locations[value].kind!=XR_RBC_VALUE_AGGREGATE) return false;
    XrtValueKind kind=image->types[home->type-1].kind;
    XrRbcAggregateValue aggregate=function->aggregate_values[code->locations[value].index];
    return aggregate.type==result-1 && (kind==XRT_VALUE_NULLABLE || kind==XRT_VALUE_FIXED_INT) &&
        home->size==module->aggregate_types[result-1].physical.size;
}
static bool rbc_checked_optional_i64_source(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, uint32_t value) {
    const XrLirValueHome *home = rbc_value_home(code, value);
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    XrPodLayout scalar, optional;
    if (!home || !home->type || !image || !image->types || home->type > image->type_count ||
        !xr_pod_scalar_layout(XR_POD_I64, &scalar) || !xr_pod_nullable_layout(scalar, &optional) ||
        !rbc_image_optional_i64(image, home->type, scalar, optional)) return false;
    if (rbc_value_inline(module, code, value, false)) return true;
    XrRbcValueLocation location = code->locations[value];
    if (location.kind != XR_RBC_VALUE_AGGREGATE || location.index >= function->aggregate_value_count ||
        !function->aggregate_values) return false;
    uint32_t aggregate = function->aggregate_values[location.index].type;
    if (!module->aggregate_types || aggregate >= module->aggregate_type_count ||
        !rbc_value_pod(module, code, function, value, aggregate + 1)) return false;
    const XrPodType *shape = &module->aggregate_types[aggregate];
    return shape->kind == XR_POD_NULLABLE && shape->element == XR_POD_I64 &&
        shape->physical.size == optional.size && shape->physical.alignment == optional.alignment;
}
static bool rbc_value_inline_operand(const XrRbcModule *, const XrRbcValueCode *,
    const XrRbcFunction *, uint32_t value, uint32_t type, bool destination);
#include "xrbc_value_array_admission.inc.c"
#include "xrbc_value_map_admission.inc.c"
#include "xrbc_value_set_admission.inc.c"
#include "xrbc_value_slice_admission.inc.c"
static const XrLirHomeWorkspace *rbc_value_cell_stage(const XrRbcValueCode *code,XrLirHomeTransfer transfer) {
    const XrLirValueHomes *homes=code->homes;
    if (!homes || !homes->workspaces || transfer.borrowed_owner_workspace>=homes->workspace_count) return NULL;
    const XrLirHomeWorkspace *workspace=&homes->workspaces[transfer.borrowed_owner_workspace];
    const XrLirValueHome *source=rbc_value_home(code,transfer.source),*target=rbc_value_home(code,transfer.target);
    if (!source || !target || !source->parameter || workspace->kind!=XR_LIR_HOME_WORKSPACE_CELL_BORROW_STAGE ||
        workspace->type!=source->type || workspace->value!=transfer.source || !workspace->block || !workspace->instruction ||
        !homes->frame.owned_offsets || workspace->first_owner>=homes->frame.slot_count ||
        workspace->first_owner==target->first_owner ||
        workspace->offset%_Alignof(XrtManagedHeader *) || workspace->offset>homes->frame.payload_size ||
        sizeof(XrtManagedHeader *)>homes->frame.payload_size-workspace->offset ||
        homes->frame.owned_offsets[workspace->first_owner]!=workspace->offset) return NULL;
    return workspace;
}
static const XrLirHomeWorkspace *rbc_value_header_stage(const XrRbcValueCode *code,XrLirHomeTransfer transfer) {
    const XrLirValueHomes *homes=code ? code->homes : NULL;
    if (!homes || !homes->workspaces || transfer.borrowed_owner_workspace>=homes->workspace_count) return NULL;
    const XrLirHomeWorkspace *workspace=&homes->workspaces[transfer.borrowed_owner_workspace];
    const XrLirValueHome *source=rbc_value_home(code,transfer.source),*target=rbc_value_home(code,transfer.target);
    if (!source || !target || !source->parameter || source->cell_transport || source->transport || source->view_storage ||
        source->owner_count!=1 || source->offset!=SIZE_MAX || source->first_owner!=SIZE_MAX ||
        target->parameter || target->cell_transport || target->transport || target->view_storage || target->owner_count!=1 ||
        source->type!=target->type || target->offset==SIZE_MAX ||
        transfer.transfer_mode!=XR_LIR_OWNERSHIP_TRANSFER_COPY ||
        transfer.hold_transfer_mode!=XR_LIR_OWNERSHIP_TRANSFER_NONE ||
        transfer.source_storage!=XR_LIR_SLICE_STORAGE_NONE || transfer.source_workspace || transfer.target_workspace ||
        workspace->kind!=XR_LIR_HOME_WORKSPACE_HEADER_BORROW_STAGE || workspace->type!=source->type ||
        workspace->value!=transfer.source || !workspace->block || !workspace->instruction ||
        !homes->frame.owned_offsets || workspace->first_owner>=homes->frame.slot_count ||
        target->first_owner>=homes->frame.slot_count ||
        workspace->first_owner==target->first_owner ||
        workspace->offset%_Alignof(XrtManagedHeader *) || workspace->offset>homes->frame.payload_size ||
        sizeof(XrtManagedHeader *)>homes->frame.payload_size-workspace->offset ||
        homes->frame.owned_offsets[workspace->first_owner]!=workspace->offset) return NULL;
    return workspace;
}
static bool rbc_value_edge_valid(const XrRbcModule *module,const XrRbcValueCode *code, XrRbcValueAccess access) {
    if (access.first > code->argument_count || access.count > (code->argument_count - access.first) / 2 ||
        (access.count && !code->arguments)) return false;
    const XrLirHomeEdge *edge = NULL;
    if (access.index != UINT32_MAX) {
        if (!code->homes || !code->homes->edges || access.index >= code->homes->edge_count) return false;
        edge = &code->homes->edges[access.index];
        if (edge->first > code->homes->transfer_count || edge->count > code->homes->transfer_count - edge->first ||
            (edge->count && !code->homes->transfers)) return false;
    }
    size_t typed = 0;
    for (uint32_t p = 0; p < access.count; ++p) {
        uint32_t source = code->arguments[access.first + (size_t)p * 2];
        uint32_t target = code->arguments[access.first + (size_t)p * 2 + 1];
        if (!rbc_value_id(code,source) || !rbc_value_id(code,target)) return false;
        const XrLirValueHome *from = rbc_value_home(code,source), *to = rbc_value_home(code,target);
        if (to && to->type) {
            if (!from || from->type != to->type || !edge || typed >= edge->count) return false;
            XrLirHomeTransfer transfer = code->homes->transfers[edge->first + typed++];
            if (transfer.source != source || transfer.target != target || to->parameter) return false;
            /* An owned value moves into its target's row; a borrowed formal is
             * copied, every owner retained. */
            if (rbc_value_dynamic_home(module,code,target,true)) {
                if (!rbc_value_dynamic_home(module,code,source,false) || transfer.borrowed_owner_workspace!=SIZE_MAX ||
                    transfer.source_storage!=XR_LIR_SLICE_STORAGE_NONE ||
                    transfer.hold_transfer_mode!=XR_LIR_OWNERSHIP_TRANSFER_NONE || transfer.source_workspace ||
                    transfer.target_workspace || transfer.transfer_mode!=(from->value_home ?
                        XR_LIR_OWNERSHIP_TRANSFER_MOVE : XR_LIR_OWNERSHIP_TRANSFER_COPY)) return false;
                continue;
            }
            if (from->parameter && rbc_value_set(module,code,target,true)) {
                if (!rbc_value_set(module,code,source,false)) return false;
                const XrLirHomeWorkspace *stage=rbc_value_header_stage(code,transfer);
                if (!stage || stage->block!=edge->block) return false;
                continue;
            }
            if (rbc_value_cell(module,code,target,true)) {
                if (!rbc_value_cell(module,code,source,false) || transfer.transfer_mode!=XR_LIR_OWNERSHIP_TRANSFER_COPY ||
                    transfer.source_storage!=XR_LIR_SLICE_STORAGE_NONE || transfer.hold_transfer_mode!=XR_LIR_OWNERSHIP_TRANSFER_NONE || transfer.source_workspace || transfer.target_workspace)
                    return false;
                if (from->parameter) {
                    const XrLirHomeWorkspace *stage=rbc_value_cell_stage(code,transfer);
                    if (!stage || stage->block!=edge->block) return false;
                } else if (transfer.borrowed_owner_workspace!=SIZE_MAX) return false;
                continue;
            }
            if (rbc_value_slice(module,code,target)) {
                if (!rbc_value_slice(module,code,source) || transfer.transfer_mode!=XR_LIR_OWNERSHIP_TRANSFER_BORROW ||
                    transfer.hold_transfer_mode!=XR_LIR_OWNERSHIP_TRANSFER_COPY ||
                    transfer.source_workspace!=from->view_workspace || transfer.target_workspace!=to->view_workspace ||
                    transfer.source_storage!=from->view_storage) return false;
                if (from->view_storage==XR_LIR_SLICE_STORAGE_BORROWED_FORMAL) {
                    const XrLirHomeWorkspace *stage=rbc_value_slice_stage(code,transfer);
                    if (!stage || stage->block!=edge->block) return false;
                } else if (transfer.borrowed_owner_workspace!=SIZE_MAX) return false;
            } else if (transfer.borrowed_owner_workspace!=SIZE_MAX) return false;
            else if (transfer.source_storage!=XR_LIR_SLICE_STORAGE_NONE || transfer.hold_transfer_mode!=XR_LIR_OWNERSHIP_TRANSFER_NONE ||
                transfer.source_workspace || transfer.target_workspace) return false;
            else if (to->transport!=XR_LIR_CALLABLE_TRANSPORT_NONE) {
                if (to->borrow_source || transfer.transfer_mode!=(from->transport==XR_LIR_CALLABLE_TRANSPORT_OWNED ?
                        XR_LIR_OWNERSHIP_TRANSFER_COPY : XR_LIR_OWNERSHIP_TRANSFER_BORROW)) return false;
            } else if (transfer.transfer_mode!=(to->owner_count ?
                    XR_LIR_OWNERSHIP_TRANSFER_MOVE : XR_LIR_OWNERSHIP_TRANSFER_NONE)) return false;
        } else if (from && from->type) return false;
    }
    return typed == (edge ? edge->count : 0);
}
static bool rbc_value_display_valid(const XrRbcModule *module,const XrRbcValueCode *code,
    const XrRbcFunction *function,XrRbcValueAccess access) {
    if (access.other || !rbc_value_id(code,access.source) || !rbc_value_string(module,code,access.result,true)) return false;
    const XrLirValueHome *home=rbc_value_home(code,access.source);
    const XrtValueImage *image=xr_rbc_module_value_image(module);
    if (home && image && image->types && home->type && home->type <= image->type_count) {
        const XrtValueImageType *row = &image->types[home->type - 1];
        if (row->kind == XRT_VALUE_TUPLE)
            return !access.index && (row->flags & XRT_VALUE_INLINE_DISPLAY) &&
                rbc_value_inline(module, code, access.source, false);
        if (row->kind == XRT_VALUE_SUM)
            return !access.index && xrt_value_image_json_scalar(row) && !home->owner_count &&
                rbc_value_inline(module, code, access.source, false);
    }
    if (access.index>=code->display_count || !code->displays) return false;
    const XrtPodDisplay *display=&code->displays[access.index];
    XrPodLayout expected={0};
    if (!xr_pod_scalar_layout(display->scalar,&expected)) return false;
    if (!display->nullable_depth)
        return (display->scalar==XR_POD_BOOL || display->scalar==XR_POD_U8 || display->scalar==XR_POD_U32 ||
                display->scalar==XR_POD_U64 || display->scalar==XR_POD_F32) &&
            rbc_value_scalar(code,function,access.source,XR_RBC_BITS) &&
            display->physical.size==expected.size && display->physical.alignment==expected.alignment &&
            display->physical.scalar_count==expected.scalar_count;
    if (!home || !home->type || home->owner_count || !image || !image->types || home->type>image->type_count ||
        display->nullable_depth>image->type_count || !rbc_value_location_valid(function,code->locations[access.source]) ||
        code->locations[access.source].kind!=XR_RBC_VALUE_AGGREGATE) return false;
    uint32_t type=home->type;
    for (uint32_t n=0;n<display->nullable_depth;++n) {
        const XrtValueImageType *row=&image->types[type-1];
        if (row->kind!=XRT_VALUE_NULLABLE || !xrt_value_image_type_owner_free(row) || !row->nullable_element ||
            row->nullable_element>=type ||
            row->nullable_tag || row->nullable_payload!=image->types[row->nullable_element-1].alignment ||
            !xr_pod_nullable_layout(expected,&expected)) return false;
        type=row->nullable_element;
    }
    XrtValueKind leaf;
    if (!xr_pod_value_kind(display->scalar,&leaf) || image->types[type-1].kind!=leaf ||
        home->size!=expected.size || display->physical.size!=expected.size ||
        display->physical.alignment!=expected.alignment || display->physical.scalar_count!=expected.scalar_count) return false;
    XrRbcAggregateValue aggregate=function->aggregate_values[code->locations[access.source].index];
    uint32_t ordinal=aggregate.type;
    for (uint32_t n=0;n<display->nullable_depth;++n) {
        if (ordinal>=module->aggregate_type_count || !module->aggregate_types) return false;
        XrPodType packed=module->aggregate_types[ordinal];
        if (packed.kind!=XR_POD_NULLABLE) return false;
        if (n+1==display->nullable_depth) return packed.element==(uint32_t)display->scalar;
        if (packed.element<XR_POD_SCALAR_COUNT || packed.element-XR_POD_SCALAR_COUNT>=ordinal) return false;
        ordinal=packed.element-XR_POD_SCALAR_COUNT;
    }
    return false;
}
static bool rbc_value_optional_scalar(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, uint32_t value, XrtValueKind kind, XrPodScalar pod) {
    const XrLirValueHome *home = rbc_value_home(code, value);
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    if (!home || !home->type || home->parameter || home->owner_count ||
        !image || !image->types || home->type > image->type_count) return false;
    XrRbcValueLocation location = code->locations[value];
    if (location.kind != XR_RBC_VALUE_AGGREGATE || !rbc_value_location_valid(function, location) ||
        !function->aggregate_values || !module->aggregate_types) return false;
    const XrtValueImageType *result = &image->types[home->type - 1];
    if (result->kind != XRT_VALUE_NULLABLE || !xrt_value_image_type_owner_free(result) ||
        !result->nullable_element || result->nullable_element >= home->type || result->nullable_tag) return false;
    const XrtValueImageType *element = &image->types[result->nullable_element - 1];
    uint32_t ordinal = function->aggregate_values[location.index].type;
    if (ordinal >= module->aggregate_type_count || element->kind != kind) return false;
    XrPodType packed = module->aggregate_types[ordinal];
    XrPodLayout scalar, expected;
    return xr_pod_scalar_layout(pod, &scalar) && xr_pod_nullable_layout(scalar, &expected) &&
        packed.kind == XR_POD_NULLABLE && packed.element == (uint32_t)pod &&
        packed.physical.size == expected.size && packed.physical.alignment == expected.alignment &&
        packed.physical.scalar_count == expected.scalar_count && home->size == expected.size &&
        result->size == expected.size && result->alignment == expected.alignment &&
        result->nullable_payload == scalar.alignment;
}
static bool rbc_value_try_parse_valid(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, XrRbcValueAccess access, XrtValueKind kind, XrPodScalar pod) {
    return xr_rbc_module_code_owner(module) && !access.other && !access.index &&
        rbc_value_string_borrow_operand(module, code, access.source) &&
        rbc_value_optional_scalar(module, code, function, access.result, kind, pod);
}
#include "xrbc_value_inline_admission.inc.c"
#include "xrbc_value_callable_admission.inc.c"
#include "xrbc_value_cell_admission.inc.c"
static bool rbc_value_string_append_valid(const XrRbcModule *module,const XrRbcValueCode *code,
    XrRbcValueAccess access) {
    const XrLirHomeEvent *transfer=rbc_value_event(code,access.index,XR_LIR_OWNERSHIP_APPEND_TRANSFER);
    if (!xr_rbc_module_code_owner(module) || !transfer ||
        !transfer->block || !transfer->instruction ||
        transfer->source!=access.source || transfer->argument || transfer->target || transfer->edge || transfer->target_block ||
        transfer->transfer_mode!=XR_LIR_OWNERSHIP_TRANSFER_MOVE ||
        !rbc_value_string(module,code,access.source,false) ||
        !rbc_value_string_borrow_operand(module,code,access.other) ||
        !rbc_value_string(module,code,access.result,true)) return false;
    const XrLirValueHome *source=rbc_value_home(code,access.source),*result=rbc_value_home(code,access.result);
    const XrtManagedFrameSpec *frame=&code->homes->frame;
    if (source->parameter || source->offset==SIZE_MAX || !frame->owned_offsets ||
        source->first_owner>=frame->slot_count || result->first_owner>=frame->slot_count ||
        source->first_owner==result->first_owner || frame->owned_offsets[source->first_owner]!=source->offset ||
        frame->owned_offsets[result->first_owner]!=result->offset) return false;
    bool borrowed=false,owned=false;
    for (size_t n=0;n<code->homes->event_count;++n) {
        const XrLirHomeEvent *event=&code->homes->events[n];
        if (event->block!=transfer->block || event->instruction!=transfer->instruction) continue;
        if (event->target || event->edge || event->target_block) continue;
        if (event->kind==XR_LIR_OWNERSHIP_OPERAND_BORROW && event->source==access.other && event->argument==1 &&
            event->transfer_mode==XR_LIR_OWNERSHIP_TRANSFER_BORROW) borrowed=true;
        if (event->kind==XR_LIR_OWNERSHIP_RESULT_OWNER && event->source==access.result && !event->argument &&
            event->transfer_mode==XR_LIR_OWNERSHIP_TRANSFER_NONE) owned=true;
    }
    return borrowed && owned;
}
static bool rbc_value_typed_error_op(XrRbcValueOperation operation) {
    return operation==XR_RBC_VALUE_INVOKE || operation==XR_RBC_VALUE_INVOKE_INDIRECT || operation==XR_RBC_VALUE_INVOKE_RESULT ||
        operation==XR_RBC_VALUE_INVOKE_ERROR || operation==XR_RBC_VALUE_RETURN_ERROR ||
        operation==XR_RBC_VALUE_PANIC_ERROR || operation==XR_RBC_VALUE_UNCAUGHT_ERROR ||
        operation==XR_RBC_VALUE_ERROR_IS || operation==XR_RBC_VALUE_ERROR_NARROW ||
        operation==XR_RBC_VALUE_REPLACED_ERROR || operation==XR_RBC_VALUE_FAIL_REPLACE;
}

/* The operation's arm was selected from the canonical LIR union. Reprove
 * its physical image here and return the member type required from the owner. */
static uint32_t rbc_typed_timeout_shape(const XrtValueImage *image, uint32_t type, uint32_t arm,
    size_t *failed_at, XrtValueImageSlot *business) {
    if (!image || !image->types || !image->slots || !type || type>image->type_count || arm>1) return 0;
    const XrtValueImageType *tuple=&image->types[type-1];
    if (tuple->kind!=XRT_VALUE_TUPLE || tuple->field_count!=2 || !xrt_value_image_type_owner_free(tuple) ||
        tuple->first_field>image->slot_count || image->slot_count-tuple->first_field<2) return 0;
    const XrtValueImageSlot *fields=image->slots+tuple->first_field;
    if (!fields[0].type || fields[0].type>=type || fields[0].offset || fields[1].offset>=tuple->size ||
        rbc_image_value_kind(image,fields[1].type)!=XRT_VALUE_BOOL) return 0;
    const XrtValueImageType *bound=&image->types[fields[0].type-1];
    XrtValueImageSlot member, deadline;
    if (bound->kind!=XRT_VALUE_SUM || !xrt_value_image_type_owner_free(bound) || bound->variant_count!=2 ||
        bound->sum_tag || bound->sum_tag_size!=1 || bound->size>fields[1].offset ||
        !rbc_value_member_slot(image,bound,arm,&member) || !rbc_value_member_slot(image,bound,1-arm,&deadline) ||
        !member.type || member.type>=fields[0].type || !deadline.type || deadline.type>=fields[0].type ||
        member.type==deadline.type) return 0;
    const XrtValueImageType *error=&image->types[member.type-1], *timeout=&image->types[deadline.type-1];
    if (!rbc_callable_payloadless_sum_signature(error) || !rbc_callable_payloadless_sum_signature(timeout) ||
        timeout->variant_count!=1 || member.offset>bound->size || error->size>bound->size-member.offset ||
        deadline.offset>bound->size || timeout->size>bound->size-deadline.offset) return 0;
    if (failed_at) *failed_at=fields[1].offset;
    if (business) *business=member;
    return member.type;
}

static bool rbc_error_home(const XrRbcModule *module,const XrRbcValueCode *code,uint32_t value,
    uint32_t type,bool output) {
    const XrtValueImage *image=xr_rbc_module_value_image(module);
    const XrLirValueHome *home=rbc_value_home(code,value);
    /* An error is a sum: owner-free bytes, or a value whose owners its tag
     * selects, moved between frames through its value home. */
    return image && image->types && type && type<=image->type_count && home && home->type==type &&
        image->types[type-1].kind==XRT_VALUE_SUM && (xrt_value_image_type_owner_free(&image->types[type-1]) ||
            image->types[type-1].dynamic_owners) && rbc_value_inline(module,code,value,output);
}

static bool rbc_full_json_value_shape(const XrtValueImage *image, uint32_t type) {
    return type && type<=image->type_count && image->types[type-1].variant_count==XR_XIR_JSON_ARM_COUNT &&
        xrt_value_image_json_scalar_shape(image,type-1);
}

static bool rbc_invoke_result_home(const XrRbcModule *module,const XrRbcFunction *caller,
    const XrRbcValueCode *code,const XrRbcFunction *target,const XrRbcValueCode *callee,uint32_t result) {
    uint32_t aggregate=target->aggregate_result_type;
    if (target->result_kind==XR_RBC_STRING)
        return !callee->error_unit && !aggregate && rbc_value_string_destination(module,code,result) &&
            rbc_value_home(code,result)->type==rbc_result_value_type(callee);
    XrtValueKind kind=rbc_value_kind(module,code,result);
    if (target->result_kind==XR_RBC_MAP_STRING_I64)
        return !callee->error_unit && !aggregate && kind==XRT_VALUE_MAP_STRING_I64 &&
            rbc_value_map(module,code,result,true) && rbc_value_home(code,result)->type==rbc_result_value_type(callee);
    if (xrt_value_kind_is_array(kind)) {
        uint32_t family=xr_rbc_array_family(target->result_kind);
        return !callee->error_unit && !aggregate && rbc_value_array(module,code,result,true) &&
            rbc_value_home(code,result)->type==rbc_result_value_type(callee) &&
            (family < XR_RBC_ARRAY_FAMILY_COUNT ? kind==xrt_backing_array_value_kind((XrtBackingArrayKind)family) :
                target->result_kind==XR_RBC_BITS &&
                    (kind==XRT_VALUE_ARRAY_INLINE || kind==XRT_VALUE_ARRAY_RUNE));
    }
    if (target->result_kind!=XR_RBC_BITS) return false;
    if (callee->error_unit) return !aggregate && !result;
    if (!aggregate && kind==XRT_VALUE_CLASS) {
        const XrLirValueHome *home = rbc_value_home(code, result);
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        return rbc_value_inline(module,code,result,true) && home->type==rbc_result_value_type(callee) &&
            !image->types[home->type-1].class_storage;
    }
    if (!aggregate && kind == XRT_VALUE_TUPLE) {
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        uint32_t type = rbc_result_value_type(callee);
        if (!rbc_value_exact_home(module, code, result, type, true)) return false;
        const XrtValueImageType *tuple = rbc_select_tuple(image, type);
        if (!tuple || !tuple->size || !tuple->field_count) return false;
        for (uint32_t i = 0; i < tuple->field_count; ++i) {
            XrtValueKind field = rbc_image_value_kind(image, image->slots[tuple->first_field + i].type);
            bool scalar_array = field == XRT_VALUE_ARRAY_I64 || field == XRT_VALUE_ARRAY_U8 ||
                field == XRT_VALUE_ARRAY_BOOL || field == XRT_VALUE_ARRAY_F64 || field == XRT_VALUE_ARRAY_STRING;
            if ((field < XRT_VALUE_BOOL || field > XRT_VALUE_F64) && !scalar_array) return false;
        }
        return true;
    }
    if (!aggregate && kind==XRT_VALUE_RECORD)
        return rbc_value_exact_home(module,code,result,rbc_result_value_type(callee),true);
    if (!aggregate && (kind==XRT_VALUE_MAP_STRING_JSON_SCALAR || kind==XRT_VALUE_MAP_STRING_STRING ||
        kind==XRT_VALUE_MAP_STRING_BOOL || kind==XRT_VALUE_MAP_STRING_F64 || kind==XRT_VALUE_MAP_STRING_RECORD))
        return rbc_value_map(module,code,result,true) && rbc_value_home(code,result)->type==rbc_result_value_type(callee);
    if (!aggregate && kind==XRT_VALUE_SUM) {
        const XrtValueImage *image=xr_rbc_module_value_image(module);
        const uint32_t type=rbc_result_value_type(callee);
        return rbc_value_exact_home(module,code,result,type,true) &&
            (xrt_value_image_json_scalar(&image->types[type-1]) ||
             (image->types[type-1].dynamic_owners && xrt_value_image_sum_fields(image,type-1,false)));
    }
    if (!aggregate && kind==XRT_VALUE_NULLABLE) {
        const XrLirValueHome *home=rbc_value_home(code,result);
        const XrtValueImage *image=xr_rbc_module_value_image(module);
        if (!home || !image || !image->types || !home->type || home->type>image->type_count ||
            home->type!=rbc_result_value_type(callee)) return false;
        const XrtValueImageType *type=&image->types[home->type-1];
        if (!type->nullable_element || type->nullable_element>=home->type) return false;
        const XrtValueImageType *element=&image->types[type->nullable_element-1];
        if (element->kind==XRT_VALUE_CLASS)
            return !element->class_storage && rbc_value_host_nullable_backing(module,code,result,XRT_VALUE_CLASS);
        if (element->kind==XRT_VALUE_RECORD)
            return !type->nullable_tag && type->nullable_payload==element->alignment &&
                type->alignment==element->alignment && type->size>=element->size &&
                type->size-element->size==type->nullable_payload && type->owned_count==element->owned_count &&
                type->dynamic_owners==element->dynamic_owners && rbc_value_inline(module,code,result,true);
        if (type->dynamic_owners)
            return !type->owned_count && rbc_full_json_value_shape(image,type->nullable_element) &&
                rbc_value_dynamic_home(module,code,result,true);
        if (type->owned_count!=1) return false;
        if (element->kind==XRT_VALUE_MAP_STRING_RECORD)
            return xrt_value_image_record_map_shape(image,type->nullable_element-1) &&
                rbc_value_host_nullable_backing(module,code,result,XRT_VALUE_MAP_STRING_RECORD);
        if (element->kind == XRT_VALUE_MAP_STRING_BOOL || element->kind == XRT_VALUE_MAP_STRING_F64)
            return rbc_value_host_nullable_backing(module,code,result,element->kind);
        /* These exact backings use the same tag and distinct landing owners as host results. */
        if (element->kind==XRT_VALUE_ARRAY_BOOL || element->kind==XRT_VALUE_ARRAY_I64 ||
            element->kind==XRT_VALUE_ARRAY_U8 || element->kind==XRT_VALUE_ARRAY_F64 ||
            element->kind==XRT_VALUE_ARRAY_STRING)
            return rbc_value_host_nullable_backing(module,code,result,element->kind);
        if (element->kind==XRT_VALUE_ARRAY_INLINE && element->element && element->element<type->nullable_element &&
            ((image->types[element->element-1].kind==XRT_VALUE_RECORD &&
                xrt_value_image_inline_array_element(image,element->element-1)) ||
             xrt_value_kind_is_scalar_map(image->types[element->element-1].kind) ||
             xrt_value_image_nested_array_element(image,element->element-1) ||
             xrt_value_image_nullable_array_element(image,element->element-1)))
            return rbc_value_host_nullable_backing(module,code,result,XRT_VALUE_ARRAY_INLINE);
        const uint32_t json=element->element;
        const bool json_collection=(element->kind==XRT_VALUE_MAP_STRING_JSON_SCALAR ||
            element->kind==XRT_VALUE_ARRAY_INLINE) && json<type->nullable_element &&
            rbc_full_json_value_shape(image,json);
        return (element->kind==XRT_VALUE_STRING || element->kind==XRT_VALUE_MAP_STRING_I64 ||
                element->kind==XRT_VALUE_MAP_STRING_STRING || json_collection) &&
            rbc_value_inline(module,code,result,true);
    }
    if (!aggregate) return rbc_value_scalar(code,caller,result,XR_RBC_BITS);
    if (!rbc_value_pod(module,code,caller,result,aggregate)) return false;
    const XrLirValueHome *home=rbc_value_home(code,result);
    const XrtValueImage *image=xr_rbc_module_value_image(module);
    const XrtValueImageType *type=&image->types[home->type-1];
    return !home->parameter && home->type==rbc_result_value_type(callee) &&
        type->kind==XRT_VALUE_NULLABLE && xrt_value_image_type_owner_free(type);
}

/* The value kind of a Class receiver's field, or UNIT when it has none. */
static XrtValueKind rbc_class_field_kind(const XrRbcModule *module, const XrRbcValueCode *code,
    uint32_t receiver, uint64_t field) {
    const XrLirValueHome *home = rbc_value_home(code, receiver);
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    if (!home || !home->type || home->type > image->type_count) return XRT_VALUE_UNIT;
    const XrtValueImageType *object = &image->types[home->type - 1];
    if (object->kind != XRT_VALUE_CLASS || !object->element || object->element > image->type_count)
        return XRT_VALUE_UNIT;
    const XrtValueImageType *row = &image->types[object->element - 1];
    if (field >= row->field_count || !image->slots || row->first_field > image->slot_count ||
        row->field_count > image->slot_count - row->first_field) return XRT_VALUE_UNIT;
    uint32_t type = image->slots[row->first_field + field].type;
    return type && type <= image->type_count ? image->types[type - 1].kind : XRT_VALUE_UNIT;
}

static bool rbc_checked_receivers(const XrRbcModule *module,const XrRbcFunction *function,
    const XrRbcValueCode *code,size_t pc,uint32_t ordinal,XrRbcValueAccess access) {
    bool primitive = rbc_value_checked_primitive(access.operation);
    uint32_t forwards = primitive ? access.count : access.source, stride = 2 + forwards;
    if (forwards>1 || function->code_count-pc<3+2*stride ||
        xr_rbc_word_base(function->code[pc+1]) != (XR_RBC_EQI | (access.window<<8)) ||
        xr_rbc_word_base(function->code[pc+2]) != (XR_RBC_JMP | (stride<<8))) return false;
    for (uint32_t n=0;n<2;++n) {
        size_t site=pc+3+stride*n;
        uint32_t word=function->code[site];
        if ((word&65535u)!=XR_RBC_VALUE_ACCESS || (word>>16)>=code->access_count ||
            xr_rbc_word_op(function->code[site+stride-1])!=XR_RBC_JMP) return false;
        XrRbcValueAccess receiver=code->accesses[word>>16];
        XrRbcValueOperation operation = primitive ?
            (n ? XR_RBC_VALUE_CHECKED_RESULT : XR_RBC_VALUE_CHECKED_ERROR) :
            (n ? XR_RBC_VALUE_INVOKE_RESULT : XR_RBC_VALUE_INVOKE_ERROR);
        if (receiver.operation!=operation ||
            receiver.index!=ordinal || receiver.result!=(n ? access.result : access.other)) return false;
        if (forwards) {
            uint32_t transfer=function->code[site+1], edge=transfer>>16;
            if (edge>=code->access_count || (transfer&65535u)!=xr_rbc_module_value_opcode(module,code,edge) ||
                code->accesses[edge].operation!=XR_RBC_VALUE_EDGE) return false;
        }
    }
    return true;
}

static size_t rbc_append_jump(const XrRbcFunction *f, size_t pc) {
    uint32_t word = f->code[pc], offset = word >> 8;
    return xr_rbc_word_op(word) == XR_RBC_JMP && offset <= XR_RBC_JUMP_MAX &&
        offset < f->code_count - pc - 1 ? pc + 1 + offset : f->code_count;
}

static const XrRbcValueAccess *rbc_append_access(const XrRbcFunction *f, const XrRbcValueCode *code, size_t pc) {
    uint32_t word = f->code[pc];
    XrRbcOp op = xr_rbc_word_op(word);
    return (op == XR_RBC_VALUE_ACCESS || op == XR_RBC_OWNER_RETURN) && (word >> 16) < code->access_count ?
        &code->accesses[word >> 16] : NULL;
}

static bool rbc_append_failure_edge(const XrRbcFunction *f, const XrRbcValueCode *code,
    size_t pc, XrRbcValueAccess push, size_t *failure) {
    if (f->code_count - pc < 6 || !rbc_value_scalar(code, f, push.result, XR_RBC_BITS) ||
        !f->source_ids[pc]) return false;
    uint32_t zero_word = xr_rbc_word_base(f->code[pc + 1]);
    uint32_t zero = (zero_word >> 8) & 255u, status = code->locations[push.result].index;
    uint32_t test = xr_rbc_word_base(f->code[pc + 2]);
    if (zero == status || zero >= f->register_count || zero_word != (XR_RBC_LOADI | (zero << 8)) ||
        test != (XR_RBC_EQ | (status << 8) | (zero << 16))) return false;
    size_t success = rbc_append_jump(f, pc + 3);
    *failure = rbc_append_jump(f, pc + 4);
    if (success <= pc + 4 || success == f->code_count || *failure == f->code_count || success == *failure) return false;
    const XrRbcValueAccess *ret = rbc_append_access(f, code, *failure);
    if (!ret || ret->operation != XR_RBC_VALUE_RETURN || ret->source != push.result) return false;
    /* A normal path cannot enter the guard after the append or enter its
     * propagated failure through another jump or fallthrough. */
    XrRbcOp previous = xr_rbc_word_op(f->code[*failure - 1]);
    const XrRbcValueAccess *before = rbc_append_access(f, code, *failure - 1);
    if (previous != XR_RBC_JMP && (!before || before->operation != XR_RBC_VALUE_RETURN)) return false;
    for (size_t n = 0; n < *failure; ++n) {
        size_t target = rbc_append_jump(f, n);
        if ((target > pc && target <= pc + 4) || (target == *failure && n != pc + 4)) return false;
    }
    return true;
}

/* The sealed worker may branch on scalars and write only its borrowed
 * Class. A failure leaf cannot return across a second mutation. */
static bool rbc_checked_append_body(const XrRbcFunction *f, const XrRbcValueCode *code) {
    bool append = false;
    for (size_t pc = 0; pc < f->code_count; ++pc) {
        const XrRbcValueAccess *access = rbc_append_access(f, code, pc);
        if (access) {
            switch (access->operation) {
            case XR_RBC_VALUE_CLASS_FIELD: case XR_RBC_VALUE_CLASS_SCALAR_WRITE:
                if (access->source != code->parameters[0]) return false;
                break;
            case XR_RBC_VALUE_CLASS_ARRAY_PUSH_STATUS: {
                size_t failure;
                if (access->source != code->parameters[0] || !rbc_append_failure_edge(f, code, pc, *access, &failure))
                    return false;
                append = true;
                break;
            }
            case XR_RBC_VALUE_RETURN: {
                if (!pc || !rbc_value_scalar(code, f, access->source, XR_RBC_BITS)) return false;
                uint32_t reg = code->locations[access->source].index;
                if (xr_rbc_word_base(f->code[pc - 1]) == (XR_RBC_LOADI | (reg << 8))) {
                    for (size_t n = 0; n < pc; ++n)
                        if (rbc_append_jump(f, n) == pc) return false;
                    break;
                }
                bool returned_fault = false;
                for (size_t n = 0; n + 4 < pc && !returned_fault; ++n) {
                    const XrRbcValueAccess *origin = rbc_append_access(f, code, n);
                    returned_fault = origin && origin->operation == XR_RBC_VALUE_CLASS_ARRAY_PUSH_STATUS &&
                        origin->result == access->source && rbc_append_jump(f, n + 4) == pc;
                }
                if (!returned_fault) return false;
                break;
            }
            default: return false;
            }
        } else {
            switch (xr_rbc_word_op(f->code[pc])) {
            case XR_RBC_LOADI: case XR_RBC_LOADK: case XR_RBC_EQ: case XR_RBC_EQI:
                break;
            case XR_RBC_JMP:
                if (rbc_append_jump(f, pc) == f->code_count) return false;
                break;
            default: return false;
            }
        }
    }
    return append;
}

static bool rbc_checked_array_home(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, XrRbcValueAccess access) {
    if (!rbc_value_array_access_valid(module,code,function,(XrRbcValueAccess){.operation=XR_RBC_VALUE_ARRAY,
        .index=XR_LIR_ARRAY_OP_NEW,.result=access.result,.window=UINT32_MAX})) return false;
    const XrLirValueHome *home = rbc_value_home(code,access.result);
    const XrtManagedFrameSpec *frame = &code->homes->frame;
    return access.index == home->type && home->first_owner < frame->slot_count && frame->owned_offsets &&
        frame->owned_offsets[home->first_owner] == home->offset;
}

/* Block order need not match the semantic entry. The entry prefix may
 * contain only the compiler's direct jump to that initial instruction. */
static bool rbc_directory_frame_entry(const XrRbcFunction *function, size_t pc) {
    return !pc || (pc < function->code_count && pc - 1 <= XR_RBC_JUMP_MAX &&
        xr_rbc_word_op(function->code[0]) == XR_RBC_JMP && (function->code[0] >> 8) == pc - 1);
}

/* Held Array owners keep fixed scalar elements in a local home with staging
 * for copy-on-hold and growth. The view register is a plain bits register;
 * the bytecode flow decides which view it holds at each word. */
static bool rbc_value_held_owner(const XrRbcModule *module, const XrRbcValueCode *code, uint32_t value) {
    XrtValueKind kind = rbc_value_kind(module, code, value);
    return (rbc_value_array(module, code, value, true) ||
            rbc_value_landing_owner(xr_rbc_module_value_image(module), code, value)) &&
        kind != XRT_VALUE_ARRAY_STRING && xrt_value_kind_is_scalar_array(kind);
}
static bool rbc_value_held_access_valid(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, XrRbcValueAccess a) {
    if (!xr_rbc_module_code_owner(module) || a.first || a.count || a.window >= function->register_count ||
        rbc_register_kind(function, a.window) != XR_RBC_BITS || !rbc_value_held_owner(module, code, a.source))
        return false;
    if (a.operation == XR_RBC_VALUE_ARRAY_HELD_DROP) {
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        return !a.result && !a.index && !a.other &&
            (rbc_value_header_owner(image, code, a.source) || rbc_value_landing_owner(image, code, a.source));
    }
    if (a.operation == XR_RBC_VALUE_ARRAY_HELD_WRITE) return !a.result && !a.index && !a.other;
    return !a.other && a.index <= (a.operation == XR_RBC_VALUE_ARRAY_HOLD ? 1u : 0u) &&
        rbc_value_held_owner(module, code, a.result) &&
        rbc_value_home(code, a.result)->type == rbc_value_home(code, a.source)->type;
}
static bool rbc_channel_pair_home(const XrRbcModule *module, const XrRbcValueCode *code,
    uint32_t value, bool writable) {
    if (!rbc_value_inline(module, code, value, writable)) return false;
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    const XrtValueImageType *pair = &image->types[rbc_value_home(code, value)->type - 1];
    if (pair->kind != XRT_VALUE_TUPLE || pair->field_count != 2 || pair->owned_count != 2) return false;
    const XrtValueImageSlot *fields = image->slots + pair->first_field;
    XrtValueKind sender = image->types[fields[0].type - 1].kind;
    XrtValueKind receiver = image->types[fields[1].type - 1].kind;
    XrtValueKind element = xrt_value_channel_element(sender, true);
    return element != XRT_VALUE_KIND_COUNT && element == xrt_value_channel_element(receiver, false);
}
static bool rbc_channel_access_valid(const XrRbcModule *module,const XrRbcValueCode *code,
    const XrRbcFunction *fn,XrRbcValueAccess a) {
    bool timed_send=a.operation==XR_RBC_VALUE_CHANNEL_SEND_TIMEOUT;
    bool timed_recv=a.operation==XR_RBC_VALUE_CHANNEL_RECV_TIMEOUT;
    if (!xr_rbc_module_code_owner(module) || a.first || a.count || a.window ||
        (timed_send ? !rbc_value_scalar(code,fn,a.index,XR_RBC_BITS) : a.index!=0)) return false;
    const XrtValueImage *image=xr_rbc_module_value_image(module);
    if (a.operation==XR_RBC_VALUE_CHANNEL_NEW)
        return !a.other && rbc_value_scalar(code,fn,a.source,XR_RBC_BITS) &&
            rbc_channel_pair_home(module, code, a.result, true);
    XrtValueKind kind=rbc_value_kind(module,code,a.source);
    if (!xrt_value_kind_is_channel_endpoint(kind) || !rbc_value_inline(module,code,a.source,false)) return false;
    if (a.operation==XR_RBC_VALUE_CHANNEL_CLOSE) return !a.other && !a.result;
    if (a.operation==XR_RBC_VALUE_CHANNEL_CAPACITY || a.operation==XR_RBC_VALUE_CHANNEL_IS_CLOSED)
        return !a.other && rbc_value_scalar(code,fn,a.result,XR_RBC_BITS);
    if (a.operation==XR_RBC_VALUE_CHANNEL_RECV_DISCARD_GUARD)
        return (kind==XRT_VALUE_RECEIVER_I64 || kind==XRT_VALUE_RECEIVER_STRING) &&
            !a.other && rbc_value_scalar(code,fn,a.result,XR_RBC_BITS);
    if ((a.operation==XR_RBC_VALUE_CHANNEL_SEND || a.operation==XR_RBC_VALUE_CHANNEL_SEND_GUARD) && kind==XRT_VALUE_SENDER_STRING)
        return rbc_value_string_borrow_operand(module,code,a.other) && rbc_value_scalar(code,fn,a.result,XR_RBC_BITS);
    if (a.operation==XR_RBC_VALUE_CHANNEL_SEND || a.operation==XR_RBC_VALUE_CHANNEL_SEND_GUARD || a.operation==XR_RBC_VALUE_CHANNEL_RECV_OR)
        return kind==(a.operation==XR_RBC_VALUE_CHANNEL_RECV_OR ? XRT_VALUE_RECEIVER_I64 : XRT_VALUE_SENDER_I64) && rbc_value_scalar(code,fn,a.other,XR_RBC_BITS) &&
            rbc_value_scalar(code,fn,a.result,XR_RBC_BITS);
    bool receive=timed_recv || a.operation==XR_RBC_VALUE_CHANNEL_TRY_RECV || a.operation==XR_RBC_VALUE_CHANNEL_RECV;
    XrtValueKind element = xrt_value_channel_element(kind, !receive);
    if (element == XRT_VALUE_KIND_COUNT || (element == XRT_VALUE_ARRAY_U8 &&
        a.operation != XR_RBC_VALUE_CHANNEL_TRY_SEND && a.operation != XR_RBC_VALUE_CHANNEL_TRY_RECV &&
        a.operation != XR_RBC_VALUE_CHANNEL_RECV)) return false;
    if (receive) {
        if (timed_recv ? !rbc_value_scalar(code,fn,a.other,XR_RBC_BITS) : a.other != 0) return false;
    } else if (element == XRT_VALUE_ARRAY_U8) {
        if (rbc_value_kind(module, code, a.other) != element || !rbc_value_array(module, code, a.other, false)) return false;
    } else if (element == XRT_VALUE_STRING) {
        if ((!timed_send && a.operation != XR_RBC_VALUE_CHANNEL_TRY_SEND) ||
            !rbc_value_string_borrow_operand(module,code,a.other)) return false;
    } else if (!rbc_value_scalar(code,fn,a.other,XR_RBC_BITS)) return false;
    if (!rbc_value_inline(module,code,a.result,true)) return false;
    const XrtValueImageType *sum=&image->types[rbc_value_home(code,a.result)->type-1];
    bool managed = element != XRT_VALUE_I64;
    if (sum->kind!=XRT_VALUE_SUM || (managed && receive ? !sum->dynamic_owners : !xrt_value_image_type_owner_free(sum)) ||
        sum->variant_count!=4 ||
        sum->sum_tag_size!=1 || sum->sum_tag>=sum->size || sum->field_count!=(receive ? 1u : 0u)) return false;
    for (uint32_t v=0;v<4;++v)
        if (image->variants[sum->first_variant+v].field_count!=(receive && !v ? 1u : 0u)) return false;
    if (!receive) return true;
    const XrtValueImageSlot field=image->slots[sum->first_field];
    return image->types[field.type-1].kind == element &&
        field.offset<=sum->size && (managed ? sizeof(XrtManagedHeader *) : sizeof(int64_t))<=sum->size-field.offset;
}

static bool rbc_process_optional_owner(const XrRbcModule *module, const XrRbcValueCode *code,
    uint32_t operand, XrtValueKind element) {
    if (!rbc_value_inline(module, code, operand, false)) return false;
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    const XrtValueImageType *type = &image->types[rbc_value_home(code, operand)->type - 1];
    return type->kind == XRT_VALUE_NULLABLE && type->size == sizeof(XrtHostNullableOwner) &&
        !type->nullable_tag && type->nullable_payload == offsetof(XrtHostNullableOwner, owner) &&
        type->nullable_element && type->nullable_element <= image->type_count &&
        image->types[type->nullable_element - 1].kind == element;
}

static bool rbc_process_optional_token(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, uint32_t operand) {
    if (!rbc_value_id(code, operand)) return false;
    XrRbcValueLocation location = code->locations[operand];
    if (location.kind != XR_RBC_VALUE_AGGREGATE || !rbc_value_location_valid(function, location)) return false;
    uint32_t type = function->aggregate_values[location.index].type;
    return type < module->aggregate_type_count && module->aggregate_types[type].kind == XR_POD_NULLABLE &&
        module->aggregate_types[type].element == XR_POD_I64;
}

static bool rbc_process_spawn_access(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, XrRbcValueAccess access) {
    if (function->cleanup_only || access.index != XR_NATIVE_CALLABLE_SYS_PROCESS_SPAWN ||
        access.source || access.other || access.window || !code->arguments || access.count != 9 ||
        access.first > code->argument_count || access.count > code->argument_count - access.first) return false;
    const uint32_t *args = code->arguments + access.first;
    if (!rbc_value_string(module, code, args[0], false) || !rbc_value_array(module, code, args[1], false) ||
        rbc_value_kind(module, code, args[1]) != XRT_VALUE_ARRAY_STRING ||
        !rbc_process_optional_owner(module, code, args[2], XRT_VALUE_STRING) ||
        !rbc_process_optional_owner(module, code, args[3], XRT_VALUE_ARRAY_STRING) ||
        !rbc_process_optional_owner(module, code, args[4], XRT_VALUE_ARRAY_STRING)) return false;
    for (uint32_t p = 5; p < 8; ++p)
        if (!rbc_process_optional_token(module, code, function, args[p])) return false;
    return rbc_value_scalar(code, function, args[8], XR_RBC_BITS) &&
        rbc_value_scalar(code, function, access.result, XR_RBC_BITS);
}

XR_FUNC bool xr_rbc_value_instruction_valid(const XrRbcModule *module,
    const XrRbcFunction *function, size_t pc) {
    if (!module || !function || !function->code || pc>=function->code_count) return false;
    uint32_t word=function->code[pc];
    XrRbcOp op = xr_rbc_word_op(word);
    if ((word >> 8) & 255) return false;
    const XrRbcValueCode *code = rbc_value_code(module,function);
    size_t index = word >> 16;
    if (!code || !code->accesses || index >= code->access_count || code->access_count > 65536 ||
        !code->locations || (code->homes && code->homes->value_count != code->value_count)) return false;
    XrRbcValueAccess a = code->accesses[index];
    if ((code->error_type || rbc_value_typed_error_op(a.operation)) && !xr_rbc_module_code_owner(module))
        return false;
    XrRbcOp access_op = xr_rbc_module_value_opcode(module, code, (uint32_t)index);
    /* Owned code carries exactly the selected word. Without a code owner an
     * owner word takes the generic step for the same access, so raw code may
     * carry either; Map and literal words read owned Frame state directly. */
    bool owned = xr_rbc_module_code_owner(module) != NULL, fallback = rbc_value_owner_word(access_op);
    if (op == XR_RBC_STRING_LITERAL_MAP_READ) {
        if (access_op != XR_RBC_STRING_LITERAL_BORROW || function->code_count - pc < 2 ||
            !rbc_literal_map_pair(code, word, function->code[pc + 1])) return false;
    } else if (op != access_op && (owned || !fallback || op != XR_RBC_VALUE_ACCESS)) return false;
    if (op != XR_RBC_VALUE_ACCESS && !owned && !fallback) return false;
    bool receiver = a.operation == XR_RBC_VALUE_CHECKED_RESULT || a.operation == XR_RBC_VALUE_CHECKED_ERROR;
    bool directory = (a.operation >= XR_RBC_VALUE_HOST_DIRECTORY_FRAME &&
        a.operation <= XR_RBC_VALUE_HOST_DIRECTORY_FAIL && !receiver) ||
        a.operation == XR_RBC_VALUE_CHECKED_ARRAY_PUSH;
    XrRbcValueOperation origin = receiver && a.index < code->access_count ?
        code->accesses[a.index].operation : a.operation;
    uint32_t observed = receiver && a.index < code->access_count ? code->accesses[a.index].result : a.result;
    bool register_guard = (origin == XR_RBC_VALUE_SCOPE_AWAIT_RESULT && rbc_value_scalar(code,function,observed,XR_RBC_BITS)) ||
        origin == XR_RBC_VALUE_CHECKED_TASK_AGGREGATE ||
        origin == XR_RBC_VALUE_CHECKED_PIPE_OPEN || origin == XR_RBC_VALUE_CHECKED_PROCESS_WAIT;
    bool checked = rbc_value_checked_primitive(a.operation);
    bool push_status = a.operation == XR_RBC_VALUE_CLASS_ARRAY_PUSH_STATUS;
    /* Class Array mutators build their replacement in a pending backing. */
    XrRbcValueOperation edited = receiver && a.index < code->access_count ?
        code->accesses[a.index].operation : a.operation;
    bool class_edit = edited == XR_RBC_VALUE_CHECKED_CLASS_ARRAY_PUSH ||
        edited == XR_RBC_VALUE_CHECKED_CLASS_ARRAY_SHIFT_I64;
    bool requires_frame = directory || ((receiver || checked) && !register_guard && !class_edit) ||
        (a.operation == XR_RBC_VALUE_MANAGED_FAILURE && a.other);
    if ((directory || receiver || checked || push_status || a.operation == XR_RBC_VALUE_MANAGED_FAILURE) &&
        (!xr_rbc_module_code_owner(module) || (directory && !code->directory_frame_source) ||
         (requires_frame && (!code->homes || !code->homes->owned_frame_needed)) || !function->source_ids ||
         function->source_id_count != function->code_count || !function->source_ids[pc])) return false;
    if (a.operation!=XR_RBC_VALUE_CALL && a.operation!=XR_RBC_VALUE_INVOKE &&
        a.operation!=XR_RBC_VALUE_INVOKE_INDIRECT && !rbc_value_checked_primitive(a.operation) && a.operation!=XR_RBC_VALUE_EDGE && a.operation!=XR_RBC_VALUE_ARRAY &&
        a.operation!=XR_RBC_VALUE_CHECKED_ARRAY_PUSH &&
        a.operation!=XR_RBC_VALUE_MAP && a.operation!=XR_RBC_VALUE_SET && a.operation!=XR_RBC_VALUE_MAP_LITERAL && a.operation!=XR_RBC_VALUE_RECORD_NEW && a.operation!=XR_RBC_VALUE_CLASS_NEW &&
        a.operation!=XR_RBC_VALUE_BINDING_NEW && a.operation!=XR_RBC_VALUE_BINDING_WRITE &&
        a.operation!=XR_RBC_VALUE_STRING_APPEND_BINDING &&
        a.operation!=XR_RBC_VALUE_FUNCTION_NEW && a.operation!=XR_RBC_VALUE_FUNCTION_CALL &&
        a.operation!=XR_RBC_VALUE_GUARDED_UNIT_CALL && a.operation!=XR_RBC_VALUE_GUARDED_I64_CALL &&
        a.operation!=XR_RBC_VALUE_GUARDED_CLASS_SLOT_WRITE && a.operation!=XR_RBC_VALUE_GUARDED_I64_READ_CALL && a.operation!=XR_RBC_VALUE_GUARDED_CLASS_SLOT_READ && a.operation!=XR_RBC_VALUE_CLASS_I64_REF_CALL &&
        a.operation!=XR_RBC_VALUE_PARALLEL_RANGE && a.operation!=XR_RBC_VALUE_PARALLEL_MAP &&
        a.operation!=XR_RBC_VALUE_PARALLEL_REDUCE && a.operation!=XR_RBC_VALUE_PARALLEL_MAP_INTO &&
        a.operation!=XR_RBC_VALUE_PARALLEL_PLAN_RANGE && a.operation!=XR_RBC_VALUE_PARALLEL_PLAN_REDUCE &&
        a.operation!=XR_RBC_VALUE_PARALLEL_PLAN_MAP && a.operation!=XR_RBC_VALUE_PARALLEL_PLAN_MAP_INTO &&
        a.operation!=XR_RBC_VALUE_FUNCTION_ALIAS && a.operation!=XR_RBC_VALUE_SLICE &&
        a.operation!=XR_RBC_VALUE_SUM_NEW && a.operation!=XR_RBC_VALUE_SUM_WIDEN &&
        a.operation!=XR_RBC_VALUE_HOST_FILE_WRITE && a.operation!=XR_RBC_VALUE_NET_CONNECT &&
        a.operation!=XR_RBC_VALUE_NET_UDP_SEND && a.operation!=XR_RBC_VALUE_NET_TLS_HANDSHAKE && a.operation!=XR_RBC_VALUE_NET_TLS_READ_OWNED &&
        a.operation!=XR_RBC_VALUE_NET_TCP_READ_OWNED && a.operation!=XR_RBC_VALUE_NET_STREAM_READ_OWNED &&
        a.operation!=XR_RBC_VALUE_NET_READ_INTO &&
        a.operation!=XR_RBC_VALUE_NET_LISTEN && a.operation!=XR_RBC_VALUE_NET_CONN_SET_DEADLINE &&
        a.operation!=XR_RBC_VALUE_NET_UDP_MULTICAST_BIND && a.operation!=XR_RBC_VALUE_NET_TLS_SERVER_CONTEXT &&
        a.operation!=XR_RBC_VALUE_HOST_EXEC_SHELL_SPAWN && a.operation!=XR_RBC_VALUE_HOST_PROCESS_SPAWN &&
        a.operation!=XR_RBC_VALUE_BUFFER_PTR_STORE &&
        a.operation!=XR_RBC_VALUE_BUFFER_PTR_COPY && a.operation!=XR_RBC_VALUE_BUFFER_PTR_MOVE &&
        a.operation!=XR_RBC_VALUE_CLASS_ARRAY_PUSH && a.operation!=XR_RBC_VALUE_CLASS_ARRAY_REPEAT_BYTES &&
        a.operation!=XR_RBC_VALUE_CLASS_ARRAY_SET && a.operation!=XR_RBC_VALUE_STRING_REPLACE &&
        a.operation!=XR_RBC_VALUE_CLASS_ARRAY_PUSH_STATUS &&
        a.operation!=XR_RBC_VALUE_CLASS_ATOMIC_I64_RMW &&
        a.operation!=XR_RBC_VALUE_ARRAY_HOLD && a.operation!=XR_RBC_VALUE_ARRAY_UNHOLD &&
        a.operation!=XR_RBC_VALUE_ARRAY_HELD_WRITE && a.operation!=XR_RBC_VALUE_ARRAY_HELD_DROP &&
        a.operation!=XR_RBC_VALUE_CHANNEL_SELECT &&
        a.operation!=XR_RBC_VALUE_TASK_OWNER_SPAWN && a.operation!=XR_RBC_VALUE_ATOMIC_COMPARE_EXCHANGE &&
        a.operation!=XR_RBC_VALUE_TASK_ERROR && a.operation!=XR_RBC_VALUE_SCOPE_ERROR &&
        a.operation!=XR_RBC_VALUE_GENERATOR_NEW && a.operation!=XR_RBC_VALUE_CHANNEL_MERGE &&
        a.operation!=XR_RBC_VALUE_PRINT && (a.first || a.count || a.window)) return false;
    if (a.operation!=XR_RBC_VALUE_STRING_LITERAL && a.operation!=XR_RBC_VALUE_STATE_CONSTRUCT &&
        a.operation!=XR_RBC_VALUE_STATE_INITIALIZE && a.operation!=XR_RBC_VALUE_STATE_GROUP_INITIALIZE &&
        a.operation!=XR_RBC_VALUE_CALL && a.operation!=XR_RBC_VALUE_TASK_OWNER_SPAWN &&
        a.operation!=XR_RBC_VALUE_EDGE && a.operation!=XR_RBC_VALUE_ARRAY && a.operation!=XR_RBC_VALUE_MAP &&
        a.operation!=XR_RBC_VALUE_DISPLAY && a.operation!=XR_RBC_VALUE_RECORD_FIELD && a.operation!=XR_RBC_VALUE_CLASS_FIELD &&
        a.operation!=XR_RBC_VALUE_CLASS_IS &&
        a.operation!=XR_RBC_VALUE_SUM_NEW && a.operation!=XR_RBC_VALUE_SUM_GET && a.operation!=XR_RBC_VALUE_SUM_TAKE &&
        a.operation!=XR_RBC_VALUE_SUM_WIDEN && a.operation!=XR_RBC_VALUE_RETURN &&
        !(a.operation>=XR_RBC_VALUE_BINDING_NEW && a.operation<=XR_RBC_VALUE_BINDING_DROP) &&
        (a.operation<XR_RBC_VALUE_FUNCTION_NEW && a.operation!=XR_RBC_VALUE_STRING_REPLACE) && a.index) return false;
    if (a.operation == XR_RBC_VALUE_ARRAY_HELD_WRITE) {
        /* The completion reads its operands from the held word it follows. */
        uint32_t prior = pc ? function->code[pc - 1] : 0, prior_op = xr_rbc_word_op(prior);
        if ((prior_op != XR_RBC_ARRAY_HELD_SET && prior_op != XR_RBC_ARRAY_HELD_SET_U8 &&
             prior_op != XR_RBC_ARRAY_HELD_PUSH && prior_op != XR_RBC_ARRAY_HELD_PUSH_U8) ||
            ((prior >> 8) & 255u) != a.window) return false;
    }
    switch (a.operation) {
    case XR_RBC_VALUE_ATOMIC_COMPARE_EXCHANGE: {
        XrtValueKind kind = rbc_value_kind(module,code,a.source);
        if (!xr_atomic_i64_lock_free() || !xrt_value_kind_is_atomic(kind) || a.index > XR_ORDER_SEQ_CST ||
            a.window || a.count != 1 || !code->arguments || a.first >= code->argument_count ||
            !rbc_value_inline(module,code,a.source,false) || !rbc_value_scalar(code,function,a.other,XR_RBC_BITS) ||
            !rbc_value_scalar(code,function,code->arguments[a.first],XR_RBC_BITS) ||
            !rbc_value_inline(module,code,a.result,true)) return false;
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        const XrtValueImageType *tuple = &image->types[rbc_value_home(code,a.result)->type - 1];
        if (tuple->kind != XRT_VALUE_TUPLE || !xrt_value_image_type_owner_free(tuple) || tuple->field_count != 2 ||
            !image->slots || tuple->first_field > image->slot_count || image->slot_count - tuple->first_field < 2) return false;
        const XrtValueImageSlot *fields = image->slots + tuple->first_field;
        size_t payload = kind == XRT_VALUE_ATOMIC_BOOL ? 1 : sizeof(int64_t);
        return rbc_image_value_kind(image,fields[0].type) == (kind == XRT_VALUE_ATOMIC_BOOL ? XRT_VALUE_BOOL :
                kind == XRT_VALUE_ATOMIC_F64 ? XRT_VALUE_F64 : XRT_VALUE_I64) &&
            rbc_image_value_kind(image,fields[1].type) == XRT_VALUE_BOOL && fields[0].offset == 0 &&
            fields[1].offset == payload && fields[1].offset < tuple->size;
    }
    case XR_RBC_VALUE_ATOMIC_TOGGLE:
        return xr_atomic_i64_lock_free() && a.index <= XR_ORDER_SEQ_CST && !a.count && !a.first && !a.window && !a.other &&
            rbc_value_kind(module,code,a.source) == XRT_VALUE_ATOMIC_BOOL && rbc_value_inline(module,code,a.source,false) &&
            rbc_value_scalar(code,function,a.result,XR_RBC_BITS);
    case XR_RBC_VALUE_ATOMIC_FETCH_ADD: case XR_RBC_VALUE_ATOMIC_FETCH_SUB: case XR_RBC_VALUE_ATOMIC_SWAP:
        return xr_atomic_i64_lock_free() && a.index <= XR_ORDER_SEQ_CST && !a.count && !a.first && !a.window &&
            (rbc_value_kind(module,code,a.source) == XRT_VALUE_ATOMIC_I64 ||
                rbc_value_kind(module,code,a.source) == XRT_VALUE_ATOMIC_F64 ||
                (a.operation == XR_RBC_VALUE_ATOMIC_SWAP && rbc_value_kind(module,code,a.source) == XRT_VALUE_ATOMIC_BOOL)) &&
            rbc_value_inline(module,code,a.source,false) &&
            rbc_value_scalar(code,function,a.other,XR_RBC_BITS) &&
            (a.result ? rbc_value_scalar(code,function,a.result,XR_RBC_BITS) : a.operation != XR_RBC_VALUE_ATOMIC_SWAP);
    case XR_RBC_VALUE_ATOMIC_NEW: case XR_RBC_VALUE_ATOMIC_STORE: case XR_RBC_VALUE_ATOMIC_LOAD: {
        bool create = a.operation == XR_RBC_VALUE_ATOMIC_NEW, store = a.operation == XR_RBC_VALUE_ATOMIC_STORE;
        uint32_t cell = create ? a.result : a.source;
        if (!xr_atomic_i64_lock_free() || (create ? a.index != 0 : store ? !xr_atomic_write_order(a.index) : !xr_atomic_read_order(a.index)) ||
            a.count || a.first || a.window || !xrt_value_kind_is_atomic(rbc_value_kind(module, code, cell)) ||
            !rbc_value_inline(module, code, cell, create)) return false;
        uint32_t scalar = create ? a.source : store ? a.other : a.result;
        return rbc_value_scalar(code, function, scalar, XR_RBC_BITS) &&
            (store ? !a.result : !a.other);
    }
    case XR_RBC_VALUE_CHANNEL_SELECT: return rbc_select_valid(module, code, function, a);
    case XR_RBC_VALUE_CHANNEL_SEND_TIMEOUT: case XR_RBC_VALUE_CHANNEL_RECV_TIMEOUT:
    case XR_RBC_VALUE_CHANNEL_RECV_DISCARD_GUARD:
    case XR_RBC_VALUE_CHANNEL_SEND_GUARD: case XR_RBC_VALUE_CHANNEL_SEND: case XR_RBC_VALUE_CHANNEL_RECV: case XR_RBC_VALUE_CHANNEL_RECV_OR:
    case XR_RBC_VALUE_CHANNEL_NEW: case XR_RBC_VALUE_CHANNEL_TRY_SEND: case XR_RBC_VALUE_CHANNEL_TRY_RECV:
    case XR_RBC_VALUE_CHANNEL_CAPACITY: case XR_RBC_VALUE_CHANNEL_IS_CLOSED: case XR_RBC_VALUE_CHANNEL_CLOSE:
        return rbc_channel_access_valid(module,code,function,a);
    case XR_RBC_VALUE_PANIC_TAKE:
        return function->recovered && !a.source && !a.other && !a.index && !a.first && !a.count && !a.window &&
            rbc_value_kind(module,code,a.result) == XRT_VALUE_PANIC_INFO && rbc_value_inline(module,code,a.result,false);
    /* A function with a business error leaves a failure the same way: its
     * caller resumes at the mark before its INVOKE. */
    case XR_RBC_VALUE_FAIL_RETURN:
        return function->recovered && !a.source && !a.result && !a.other && !a.index && !a.first && !a.count &&
            !a.window;
    case XR_RBC_VALUE_PANIC_INFO_CODE: case XR_RBC_VALUE_PANIC_INFO_MESSAGE:
    case XR_RBC_VALUE_PANIC_INFO_REPLACED_ERROR:
        return !a.other && !a.index && rbc_value_kind(module,code,a.source) == XRT_VALUE_PANIC_INFO &&
            rbc_value_inline(module,code,a.source,false) && (a.operation == XR_RBC_VALUE_PANIC_INFO_REPLACED_ERROR ?
            rbc_process_optional_owner(module,code,a.result,XRT_VALUE_ERASED_ERROR) &&
            rbc_value_inline(module,code,a.result,true) : a.operation == XR_RBC_VALUE_PANIC_INFO_MESSAGE ?
            rbc_value_string(module,code,a.result,true) : rbc_value_scalar(code,function,a.result,XR_RBC_BITS));
    case XR_RBC_VALUE_TASK_POLL: {
        const XrLirValueHome *result = rbc_value_home(code, a.result);
        XrtValueKind success = XRT_VALUE_UNIT;
        return result && !a.first && rbc_task_value_error(code, a.result) == a.index &&
            (!a.index || rbc_task_error_row(module, a.index)) && !a.count && !a.other && !a.window &&
            rbc_value_inline(module, code, a.result, true) &&
            xrt_task_observation_shape(xr_rbc_module_value_image(module), result->type, &success) &&
            rbc_value_scalar(code, function, a.source, success == XRT_VALUE_ARRAY_I64 ? XR_RBC_TASK_ARRAY_I64 :
                success == XRT_VALUE_STRING ? XR_RBC_TASK_STRING :
                success == XRT_VALUE_UNIT ? XR_RBC_TASK_UNIT : success == XRT_VALUE_BOOL ? XR_RBC_TASK_BOOL : XR_RBC_TASK_I64);
    }
    case XR_RBC_VALUE_ERROR_IS: case XR_RBC_VALUE_ERROR_NARROW: {
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        if (!image || !image->types || a.first || a.count || a.window || !a.other ||
            !module->literals || a.index >= module->literal_count ||
            rbc_value_kind(module, code, a.source) != XRT_VALUE_ERASED_ERROR ||
            !rbc_value_inline(module, code, a.source, false)) return false;
        const XrRbcLiteral *metadata = &module->literals[a.index];
        const uint8_t *bytes = (const uint8_t *)metadata->bytes;
        if (!bytes || metadata->length < XR_ERROR_METADATA_HEADER_BYTES + 12 ||
            xr_error_metadata_u32(bytes) != XR_ERROR_METADATA_VERSION ||
            xr_error_metadata_u32(bytes + 4) != XR_ERROR_METADATA_IMAGE_IDS ||
            xr_error_metadata_u32(bytes + 8) != XR_ERROR_METADATA_ENUM) return false;
        if (xr_error_metadata_u32(bytes + XR_ERROR_METADATA_HEADER_BYTES) != a.other) return false;
        uint32_t type = xr_error_metadata_u32(bytes + XR_ERROR_METADATA_HEADER_BYTES + 8);
        if (!type || type > image->type_count || image->types[type - 1].kind != XRT_VALUE_SUM ||
            xr_error_metadata_u32(bytes + XR_ERROR_METADATA_HEADER_BYTES + 4) != image->types[type - 1].size) return false;
        return a.operation == XR_RBC_VALUE_ERROR_IS ? rbc_value_scalar(code, function, a.result, XR_RBC_BITS) :
            rbc_error_home(module, code, a.result, type, true);
    }
    case XR_RBC_VALUE_TASK_ERROR_EXACT: {
        const XrLirValueHome *home = rbc_value_home(code, a.result);
        return !a.other && !a.index && home && rbc_task_value_error(code, a.source) == home->type &&
            rbc_task_error_row(module, home->type) && rbc_value_kind(module,code,a.source) == XRT_VALUE_ERASED_ERROR &&
            rbc_value_inline(module,code,a.source,false) && rbc_error_home(module, code, a.result, home->type, true);
    }
    case XR_RBC_VALUE_SCOPE_ERROR: {
        /* A finished group's first member business error. The join word just
         * before it left the variant ordinal plus one, or zero, in the window. */
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        const XrLirValueHome *home = rbc_value_home(code, a.result);
        uint32_t prior = pc ? function->code[pc - 1] : 0;
        if (!xr_rbc_module_code_owner(module) || a.source || a.first || a.count || a.other || !image || !home ||
            a.window >= function->register_count ||
            (rbc_register_kind(function, a.window) != XR_RBC_BITS &&
             rbc_register_kind(function, a.window) != XR_RBC_CALL_WINDOW) ||
            xr_rbc_word_op(prior) != XR_RBC_SCOPE_JOIN_ERROR || ((prior >> 16) & 255u) != a.window) return false;
        return rbc_error_home(module, code, a.result, home->type, true) &&
            rbc_callable_payloadless_sum_signature(&image->types[home->type - 1]);
    }
    case XR_RBC_VALUE_TASK_ERROR: {
        /* A finished task's business error, rebuilt from its variant ordinal
         * into the error edge's home; the window says whether there is one. */
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        const XrLirValueHome *home = rbc_value_home(code, a.result);
        if (!xr_rbc_module_code_owner(module) || a.first || a.count || a.other || !image || !home ||
            !rbc_value_id(code, a.source) || a.window >= function->register_count ||
            (rbc_register_kind(function, a.window) != XR_RBC_BITS &&
             rbc_register_kind(function, a.window) != XR_RBC_CALL_WINDOW)) return false;
        XrRbcValueLocation task = code->locations[a.source];
        return task.kind == XR_RBC_VALUE_REGISTER && rbc_value_location_valid(function, task) &&
            xr_rbc_task_kind(rbc_register_kind(function, task.index)) &&
            rbc_error_home(module, code, a.result, home->type, true) &&
            rbc_callable_payloadless_sum_signature(&image->types[home->type - 1]);
    }
    case XR_RBC_VALUE_TASK_TIMEOUT_ERROR:
        return xr_rbc_module_code_owner(module) && !function->cleanup_only && !a.first && !a.count && !a.window &&
            rbc_value_scalar(code,function,a.source,XR_RBC_TASK_UNIT) &&
            rbc_value_scalar(code,function,a.other,XR_RBC_BITS) && rbc_value_inline(module,code,a.result,true) &&
            rbc_typed_timeout_shape(xr_rbc_module_value_image(module),rbc_value_home(code,a.result)->type,a.index,NULL,NULL);
    case XR_RBC_VALUE_TASK_TIMEOUT_I64: {
        if (!xr_rbc_module_code_owner(module) || function->cleanup_only || a.index ||
            !rbc_value_scalar(code,function,a.source,XR_RBC_TASK_I64) ||
            !rbc_value_scalar(code,function,a.other,XR_RBC_BITS) || !rbc_value_inline(module,code,a.result,true)) return false;
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        const XrtValueImageType *tuple = &image->types[rbc_value_home(code,a.result)->type - 1];
        if (tuple->kind != XRT_VALUE_TUPLE || !xrt_value_image_type_owner_free(tuple) || tuple->field_count != 2 ||
            !image->slots || tuple->first_field > image->slot_count || image->slot_count - tuple->first_field < 2) return false;
        const XrtValueImageSlot *fields = image->slots + tuple->first_field;
        return rbc_image_value_kind(image,fields[0].type) == XRT_VALUE_I64 &&
            rbc_image_value_kind(image,fields[1].type) == XRT_VALUE_BOOL && fields[0].offset == 0 &&
            fields[1].offset == sizeof(int64_t) && fields[1].offset < tuple->size;
    }
    case XR_RBC_VALUE_TASK_ARRAY_RESULT: return !a.source && !a.other && rbc_value_container(module, code, a.result, true) &&
        rbc_value_kind(module, code, a.result) == XRT_VALUE_ARRAY_I64;
    case XR_RBC_VALUE_TASK_STRING_RESULT: return !a.source && !a.other && rbc_value_string(module, code, a.result, true);
    case XR_RBC_VALUE_TASK_CAPTURE_RESULT:
        return owned && !a.source && !a.other && !a.index && rbc_value_host_nullable_element(module, code, a.result) &&
            xrt_value_image_capture_result(xr_rbc_module_value_image(module), rbc_value_home(code, a.result)->type);
    case XR_RBC_VALUE_TASK_OWNER_SPAWN: return rbc_task_spawn_valid(module, code, function, a);
    case XR_RBC_VALUE_STRING_RUNES:
        return !a.index && !a.other && !a.window && !a.first && !a.count &&
            rbc_value_string_borrow_operand(module, code, a.source) &&
            rbc_value_kind(module, code, a.result) == XRT_VALUE_ITERATOR_RUNE &&
            rbc_value_inline(module, code, a.result, true);
    case XR_RBC_VALUE_GENERATOR_NEW: return rbc_generator_new_valid(module, code, function, a);
    case XR_RBC_VALUE_CHANNEL_PRODUCE: case XR_RBC_VALUE_CHANNEL_MERGE:
        return rbc_stream_valid(module, code, function, a);
    case XR_RBC_VALUE_GENERATOR_YIELD:
        /* The yield parks the body's own private stack, never a caller's. */
        return function->generator_element && !a.index && !a.other && !a.window &&
            rbc_value_scalar(code,function,a.source,XR_RBC_BITS) && rbc_value_scalar(code,function,a.result,XR_RBC_BITS);
    case XR_RBC_VALUE_ITERATOR_HAS_NEXT: case XR_RBC_VALUE_ITERATOR_NEXT: case XR_RBC_VALUE_ITERATOR_CLOSE:
        return !a.index && !a.other && !a.window && !a.first && !a.count &&
            xrt_value_kind_is_iterator(rbc_value_kind(module,code,a.source)) &&
            rbc_value_inline(module,code,a.source,false) &&
            (a.operation == XR_RBC_VALUE_ITERATOR_CLOSE ? !a.result : rbc_value_scalar(code,function,a.result,XR_RBC_BITS));
    case XR_RBC_VALUE_ITERATOR_NTH:
        return !a.index && !a.window && !a.first && !a.count &&
            xrt_value_kind_is_iterator(rbc_value_kind(module,code,a.source)) &&
            rbc_value_inline(module,code,a.source,false) && rbc_value_scalar(code,function,a.other,XR_RBC_BITS) &&
            rbc_value_scalar(code,function,a.result,XR_RBC_BITS);
    case XR_RBC_VALUE_PARALLEL_PLAN_LIMIT:
        return owned && !a.other && !a.index &&
            rbc_value_scalar(code, function, a.source, XR_RBC_BITS) &&
            rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
    case XR_RBC_VALUE_PARALLEL_PLAN_RANGE: case XR_RBC_VALUE_PARALLEL_PLAN_REDUCE:
    case XR_RBC_VALUE_PARALLEL_PLAN_MAP: {
        bool map = a.operation == XR_RBC_VALUE_PARALLEL_PLAN_MAP;
        bool reduce = a.operation == XR_RBC_VALUE_PARALLEL_PLAN_REDUCE;
        if (!owned || a.source || a.other || a.window || a.count != (reduce ? 7u : 5u) ||
            (reduce ? !rbc_parallel_reduce_type(a.index) : a.index) ||
            a.first > code->argument_count || a.count > code->argument_count - a.first || !code->arguments) return false;
        if (map ? !rbc_value_array(module, code, a.result, true) :
            !rbc_value_scalar(code, function, a.result, XR_RBC_BITS)) return false;
        const uint32_t *args = code->arguments + a.first;
        if (!rbc_value_inline(module, code, args[0], false) ||
            rbc_value_kind(module, code, args[0]) != XRT_VALUE_CLASS) return false;
        uint32_t first_callback = reduce ? 5 : 4;
        for (uint32_t p = 1; p < first_callback; ++p)
            if (!rbc_value_scalar(code, function, args[p], XR_RBC_BITS)) return false;
        XrPodScalar result = map ? rbc_parallel_map_result(
            xrt_backing_array_kind_from_value(rbc_value_kind(module, code, a.result))) :
            reduce ? (XrPodScalar)a.index : XR_POD_UNIT;
        return rbc_parallel_signature(module, rbc_value_signature(module, code, args[first_callback]), 2, XR_POD_I64, result) &&
            (!reduce || rbc_parallel_signature(module, rbc_value_signature(module, code, args[6]), 2, result, result));
    }
    case XR_RBC_VALUE_PARALLEL_MAP_INTO: case XR_RBC_VALUE_PARALLEL_PLAN_MAP_INTO: {
        bool plan = a.operation == XR_RBC_VALUE_PARALLEL_PLAN_MAP_INTO;
        const XrRbcCodeOwner *owner = xr_rbc_module_code_owner(module);
        const XrLirValueHomes *homes = code->homes;
        size_t ordinal = (size_t)(function - module->functions);
        if (!owner || ordinal >= owner->function_count || !owner->value_codes || !owner->value_homes ||
            owner->value_codes[ordinal] != code || owner->value_homes[ordinal] != homes ||
            a.result || a.source || a.other || a.count != (plan ? 6u : 5u) || a.first > code->argument_count ||
            a.count > code->argument_count - a.first || !code->arguments) return false;
        const uint32_t *args = code->arguments + a.first;
        uint32_t callback = plan ? 4 : 3, output = args[callback + 1];
        if (plan && (!rbc_value_inline(module, code, args[0], false) ||
            rbc_value_kind(module, code, args[0]) != XRT_VALUE_CLASS)) return false;
        const XrLirHomeEvent *event = rbc_value_event(code, a.index, XR_LIR_OWNERSHIP_ARRAY_OPERATION);
        if (!event || event->operation != XR_LIR_ARRAY_OP_REPLACE_BATCH || event->source != output || event->target ||
            !event->block || !event->instruction || event->forwarding_mode || event->forwarding_drop ||
            !rbc_value_binding_valid(module, code, function, output) ||
            rbc_value_binding(code, output)->kind != XR_LIR_HOME_BINDING_PARAMETER || a.window) return false;
        XrtValueKind kind = rbc_value_kind(module, code, output);
        XrPodScalar scalar = rbc_parallel_map_result(xrt_backing_array_kind_from_value(kind));
        XrLirHomeEvent plain = *event;
        plain.operation = 0;
        if (!rbc_value_binding_forwarding_event_plain(&plain)) return false;
        for (uint32_t p = plan ? 1u : 0u; p < callback; ++p)
            if (!rbc_value_scalar(code, function, args[p], XR_RBC_BITS)) return false;
        return rbc_parallel_signature(module, rbc_value_signature(module, code, args[callback]), plan ? 2 : 1,
            XR_POD_I64, scalar);
    }
    case XR_RBC_VALUE_PARALLEL_RANGE: case XR_RBC_VALUE_PARALLEL_MAP: case XR_RBC_VALUE_PARALLEL_REDUCE: {
        bool map = a.operation == XR_RBC_VALUE_PARALLEL_MAP;
        bool reduce = a.operation == XR_RBC_VALUE_PARALLEL_REDUCE;
        uint32_t words = reduce ? 4 : 3;
        if (!owned || a.source || a.other || a.window || a.count != (reduce ? 6 : 4) ||
            (reduce ? !rbc_parallel_reduce_type(a.index) : a.index) ||
            a.first > code->argument_count || a.count > code->argument_count - a.first || !code->arguments) return false;
        if (map ? !rbc_value_array(module, code, a.result, true) :
            reduce ? !rbc_value_scalar(code, function, a.result, XR_RBC_BITS) : a.result) return false;
        const uint32_t *args = code->arguments + a.first;
        XrPodScalar result = map ? rbc_parallel_map_result(
            xrt_backing_array_kind_from_value(rbc_value_kind(module, code, a.result))) :
            reduce ? (XrPodScalar)a.index : XR_POD_UNIT;
        for (uint32_t p = 0; p < words; ++p)
            if (!rbc_value_scalar(code, function, args[p], XR_RBC_BITS)) return false;
        uint32_t signature = rbc_value_signature(module, code, args[words]);
        if (map && rbc_value_kind(module, code, a.result) == XRT_VALUE_ARRAY_STRING)
            return rbc_parallel_string_signature(module, signature);
        return rbc_parallel_signature(module, signature, 1, XR_POD_I64, result) &&
            (!reduce || rbc_parallel_signature(module, rbc_value_signature(module, code, args[5]), 2, result, result));
    }
    case XR_RBC_VALUE_ARRAY_HELD_DROP:
    case XR_RBC_VALUE_ARRAY_HOLD: case XR_RBC_VALUE_ARRAY_UNHOLD: case XR_RBC_VALUE_ARRAY_HELD_WRITE:
        return rbc_value_held_access_valid(module,code,function,a);
    case XR_RBC_VALUE_CELL: return rbc_value_cell_access_valid(module,code,function,a);
    case XR_RBC_VALUE_STRING_APPEND_OWNED: return rbc_value_string_append_valid(module,code,a);
    case XR_RBC_VALUE_STRING_APPEND_BINDING: return rbc_value_string_binding_append_valid(module,code,function,a);
    case XR_RBC_VALUE_SLICE: return rbc_value_slice_access_valid(module,code,function,a);
    case XR_RBC_VALUE_CLASS_I64_REF_CALL:
        return function->source_ids && function->source_id_count == function->code_count &&
            function->source_ids[pc] && rbc_class_i64_ref_call_valid(module, code, function, a);
    case XR_RBC_VALUE_GUARDED_UNIT_CALL: case XR_RBC_VALUE_GUARDED_I64_CALL: case XR_RBC_VALUE_GUARDED_I64_READ_CALL: {
        if (!xr_rbc_module_code_owner(module) || !function->source_ids ||
            function->source_id_count != function->code_count || !function->source_ids[pc] ||
            !a.index || a.index > module->callable_type_count ||
            a.index != rbc_value_signature(module, code, a.source) || !module->function_callable_parameters ||
            !code->parameters ||
            code->parameter_count != 2 || a.other != code->parameters[0] || a.source != code->parameters[1]) return false;
        const XrRbcCallableType *signature = &module->callable_types[a.index - 1];
        const XrRbcFunctionCallableParameters parameters = module->function_callable_parameters[function - module->functions];
        const XrRbcValueAccess cleanup = {.operation=a.operation == XR_RBC_VALUE_GUARDED_I64_READ_CALL ?
            XR_RBC_VALUE_CLEANUP_CLASS_READ_RELEASE : XR_RBC_VALUE_CLEANUP_CLASS_BOOL_CLEAR,
            .source=a.other,.other=a.count,.index=a.first};
        if (a.operation == XR_RBC_VALUE_GUARDED_UNIT_CALL) {
            if (a.result || a.window || signature->parameter_count || !rbc_callable_unit_result(signature)) return false;
        } else {
            XrRbcValueAccess invocation = {.operation=XR_RBC_VALUE_FUNCTION_CALL,.source=a.source,
                .result=a.result,.index=a.index,.first=a.window,.count=1};
            if (!a.result || !signature->parameters || signature->parameter_count != 1 ||
                signature->parameters[0].value.kind != XR_RBC_CALLABLE_SCALAR ||
                signature->parameters[0].value.type != XR_POD_I64 ||
                signature->parameters[0].mode != XR_PARAM_READ || signature->parameters[0].escaping ||
                signature->result.kind != XR_RBC_CALLABLE_SCALAR ||
                (signature->result.type != XR_POD_I64 && signature->result.type != XR_POD_BOOL) ||
                !rbc_value_function_access_valid(module, code, function, invocation)) return false;
        }
        return !(signature->flags & ~XR_LIR_CALLABLE_NO_SUSPEND) && !signature->error_type &&
            parameters.count == 1 && parameters.rows && parameters.rows[0].parameter == 1 &&
            parameters.rows[0].contract.mode == XR_PARAM_READ && !parameters.rows[0].contract.escaping &&
            rbc_value_class_release_valid(module, code, cleanup);
    }
    case XR_RBC_VALUE_FUNCTION_NEW: case XR_RBC_VALUE_FUNCTION_CALL:
    case XR_RBC_VALUE_FUNCTION_ALIAS: case XR_RBC_VALUE_FUNCTION_SCOPE_EXIT:
        return rbc_value_function_access_valid(module,code,function,a);
    case XR_RBC_VALUE_STRING_LITERAL:
        /* A borrowed literal reads the execution's table; any other literal
         * fills its own home. */
        if (a.source || a.other || a.index >= module->literal_count) return false;
        if (rbc_value_home(code,a.result) && rbc_value_home(code,a.result)->literal_borrow)
            return xr_rbc_module_code_owner(module) && rbc_value_literal_index(code,a.result) == a.index + 1 &&
                rbc_value_string_shape(module,code,a.result,false);
        return rbc_value_string_destination(module,code,a.result);
    case XR_RBC_VALUE_STRING_I64: case XR_RBC_VALUE_STRING_F64: case XR_RBC_VALUE_STRING_RUNE:
        return !a.other && rbc_value_string(module,code,a.result,true) && rbc_value_scalar(code,function,a.source,XR_RBC_BITS);
    case XR_RBC_VALUE_STRING_CONCAT:
        return rbc_value_string(module,code,a.result,true) && rbc_value_string(module,code,a.source,false) &&
            rbc_value_string(module,code,a.other,false);
    case XR_RBC_VALUE_STRING_REPLACE:
        return a.first <= 1 && !a.count && !a.window && rbc_value_string(module,code,a.result,true) &&
            rbc_value_string(module,code,a.source,false) && rbc_value_string(module,code,a.other,false) &&
            rbc_value_string(module,code,a.index,false);
    case XR_RBC_VALUE_STRING_SLICE:
        return !a.first && !a.count && !a.window && rbc_value_string(module,code,a.result,true) &&
            rbc_value_string(module,code,a.source,false) && rbc_value_scalar(code,function,a.other,XR_RBC_BITS) &&
            rbc_value_scalar(code,function,a.index,XR_RBC_BITS);
    case XR_RBC_VALUE_STRING_HOLD: case XR_RBC_VALUE_STRING_UNHOLD: {
        /* A landing chain holds and unholds in its caller's result landing. */
        const XrtValueImage *image=xr_rbc_module_value_image(module);
        if (!a.other && !a.index && !a.count && !a.window && !a.first &&
            rbc_value_landing_owner(image,code,a.source) && rbc_value_landing_owner(image,code,a.result)) return true;
        return !a.other && !a.index && !a.count && !a.window && !a.first && rbc_value_string(module,code,a.result,true) &&
            rbc_value_string(module,code,a.source,false) && !rbc_value_home(code,a.source)->parameter;
    }
    case XR_RBC_VALUE_STRING_HELD_APPEND:
        return !a.result && !a.index && !a.count && !a.window && !a.first && xr_rbc_module_code_owner(module) &&
            rbc_value_string(module,code,a.source,false) &&
            (!rbc_value_home(code,a.source)->parameter ||
                rbc_value_landing_owner(xr_rbc_module_value_image(module),code,a.source)) &&
            rbc_value_home(code,a.source)->owner_count == 1 && rbc_value_string_borrow_operand(module,code,a.other);
    case XR_RBC_VALUE_PARAMETER_ADOPT:
        return !a.other && !a.index && !a.count && !a.window && rbc_value_owner(module,code,a.result,true) &&
            rbc_value_home(code,a.source)->parameter && !rbc_value_home(code,a.result)->parameter &&
            rbc_value_home(code,a.result)->type==rbc_value_home(code,a.source)->type;
    case XR_RBC_VALUE_COPY: case XR_RBC_VALUE_MOVE: {
        /* A field borrowed from its sum becomes an owner of its own. */
        const XrLirValueHome *from=rbc_value_home(code,a.source);
        if (a.operation==XR_RBC_VALUE_COPY && from && from->borrow_source && !rbc_value_function(module,code,a.source,false))
            return !a.other && rbc_value_field_borrow(module,code,function,a.source,from->borrow_source,from->type) &&
                rbc_value_owner(module,code,a.result,true) && rbc_value_home(code,a.result)->type==from->type;
    }
        return !a.other && !rbc_value_function(module,code,a.result,false) && !rbc_value_cell(module,code,a.result,false) &&
            rbc_value_owner(module,code,a.result,true) && rbc_value_owner(module,code,a.source,false) &&
            rbc_value_home(code,a.result)->type==rbc_value_home(code,a.source)->type && (a.operation == XR_RBC_VALUE_COPY || !rbc_value_home(code,a.source)->parameter);
    case XR_RBC_VALUE_TASK_LOCAL_POP:
        return owned && !a.source && !a.other && !a.result && !a.index;
    case XR_RBC_VALUE_CONTEXT_SPREAD: {
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        if (!owned || a.other || a.result || a.index || !image || !image->types ||
            rbc_value_kind(module, code, a.source) != XRT_VALUE_CLASS || !rbc_value_inline(module, code, a.source, false))
            return false;
        return xrt_value_image_context_shape(image, rbc_value_home(code, a.source)->type);
    }
    case XR_RBC_VALUE_TASK_LOCAL_LOOKUP: case XR_RBC_VALUE_TASK_LOCAL_PUSH: {
        bool lookup = a.operation == XR_RBC_VALUE_TASK_LOCAL_LOOKUP;
        uint32_t peer = lookup ? a.result : a.other;
        if (!owned || a.index || (lookup ? a.other : a.result) ||
            rbc_value_kind(module, code, a.source) != XRT_VALUE_CLASS ||
            !rbc_value_inline(module, code, a.source, false) || !rbc_value_inline(module, code, peer, lookup))
            return false;
        uint32_t type = rbc_value_home(code, a.source)->type;
        return rbc_value_home(code, peer)->type == type && !xr_rbc_module_value_image(module)->types[type - 1].class_storage;
    }
    case XR_RBC_VALUE_CLASS_ADOPT: {
        const XrtValueImage *image=xr_rbc_module_value_image(module);
        const XrLirValueHome *destination=rbc_value_home(code,a.result),*from=rbc_value_home(code,a.source);
        return !a.other && !a.index && image && image->types && destination && from &&
            destination->type && from->type && destination->type<=image->type_count && from->type<=image->type_count &&
            !image->types[destination->type-1].class_storage && !image->types[from->type-1].class_storage &&
            image->types[destination->type-1].kind==XRT_VALUE_CLASS && image->types[from->type-1].kind==XRT_VALUE_CLASS &&
            rbc_value_inline(module,code,a.result,true) && rbc_value_inline(module,code,a.source,false);
    }
    case XR_RBC_VALUE_CLASS_IS: {
        const XrtValueImage *image=xr_rbc_module_value_image(module);
        const XrLirValueHome *from=rbc_value_home(code,a.source);
        return !a.other && image && image->types && from && from->type && from->type<=image->type_count &&
            image->types[from->type-1].kind==XRT_VALUE_CLASS && a.index && a.index<=image->type_count &&
            image->types[a.index-1].kind==XRT_VALUE_CLASS &&
            rbc_value_inline(module,code,a.source,false) && rbc_value_scalar(code,function,a.result,XR_RBC_BITS);
    }
    case XR_RBC_VALUE_DROP:
        return !a.result && !a.other && !rbc_value_cell(module,code,a.source,false) && rbc_value_owner(module,code,a.source,false) &&
            !rbc_value_home(code,a.source)->parameter &&
            (!rbc_value_function(module,code,a.source,false) || rbc_value_home(code,a.source)->owner_count==1);
    case XR_RBC_VALUE_PRINT: {
        if (a.result || a.source || a.other || a.index || a.window || !a.count || !code->arguments ||
            a.first > code->argument_count || a.count > (code->argument_count - a.first) / 2) return false;
        const uint32_t *line = rbc_value_arguments(code, a);
        for (uint32_t p = 0; p < a.count; ++p) {
            uint32_t kind = line[a.count + p];
            if (kind >= XR_RBC_PRINT_KIND_COUNT || !(kind == XR_RBC_PRINT_STRING ?
                    rbc_value_string_borrow_operand(module, code, line[p]) :
                    rbc_value_scalar(code, function, line[p], XR_RBC_BITS))) return false;
        }
        return true;
    }
    case XR_RBC_VALUE_ASSERT_CONDITION:
        return !a.result && !a.index && rbc_value_scalar(code,function,a.source,XR_RBC_BITS) &&
            rbc_value_string_borrow_operand(module,code,a.other);
    case XR_RBC_VALUE_STRING_EQUAL: case XR_RBC_VALUE_STRING_NOT_EQUAL:
        return !a.index && rbc_value_string(module,code,a.source,false) &&
            rbc_value_string(module,code,a.other,false) &&
            rbc_value_scalar(code,function,a.result,XR_RBC_BITS);
    case XR_RBC_VALUE_STRING_LENGTH:
        return !a.other && rbc_value_string(module,code,a.source,false) && rbc_value_scalar(code,function,a.result,XR_RBC_BITS);
    case XR_RBC_VALUE_STRING_BYTE_LENGTH:
        return !a.other && !a.index && rbc_value_string_borrow_operand(module,code,a.source) &&
            rbc_value_scalar(code,function,a.result,XR_RBC_BITS);
    case XR_RBC_VALUE_STRING_INDEX_OF:
        return !a.first && !a.count && !a.window && rbc_value_string(module,code,a.source,false) &&
            rbc_value_string(module,code,a.other,false) && rbc_value_scalar(code,function,a.index,XR_RBC_BITS) &&
            rbc_value_scalar(code,function,a.result,XR_RBC_BITS);
    case XR_RBC_VALUE_STRING_ORDER:
        return a.index >= XR_LIR_LT && a.index <= XR_LIR_GE && !a.first && !a.count && !a.window &&
            rbc_value_string(module,code,a.source,false) && rbc_value_string(module,code,a.other,false) &&
            rbc_value_scalar(code,function,a.result,XR_RBC_BITS);
    case XR_RBC_VALUE_STRING_LAST_INDEX_OF:
        return !a.index && !a.first && !a.count && !a.window &&
            rbc_value_string(module,code,a.source,false) && rbc_value_string(module,code,a.other,false) &&
            rbc_value_scalar(code,function,a.result,XR_RBC_BITS);
    case XR_RBC_VALUE_STRING_TEST:
        return a.index <= 2 && !a.first && !a.count && !a.window &&
            rbc_value_string(module,code,a.source,false) && rbc_value_string(module,code,a.other,false) &&
            rbc_value_scalar(code,function,a.result,XR_RBC_BITS);
    case XR_RBC_VALUE_UNICODE_PROPERTY_ID:
        return owned && !a.other && !a.index &&
            rbc_value_string(module, code, a.source, false) && rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
    case XR_RBC_VALUE_UNICODE_HAS_PROPERTY:
        return owned && !a.index && rbc_value_scalar(code, function, a.source, XR_RBC_BITS) &&
            rbc_value_scalar(code, function, a.other, XR_RBC_BITS) && rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
    case XR_RBC_VALUE_HOST_PATH_BOOL: {
        uint32_t paths = xr_native_blocking_path_count(a.index);
        return paths == (a.other ? 2u : 1u) && rbc_value_string(module,code,a.source,false) &&
            (!a.other || rbc_value_string(module,code,a.other,false)) &&
            rbc_value_scalar(code,function,a.result,XR_RBC_BITS);
    }
    case XR_RBC_VALUE_HOST_FILE_OPEN_WRITE:
        return xr_native_host_shape(a.index) == XR_NATIVE_HOST_FILE_OPEN_WRITE &&
            rbc_value_string(module,code,a.source,false) && rbc_value_scalar(code,function,a.other,XR_RBC_BITS) &&
            rbc_value_file_storage(module,code,a.result,true);
    case XR_RBC_VALUE_HOST_PATH_CLASS: {
        uint32_t storage = xr_native_host_path_result_class(a.index);
        const XrtValueImageType *type = rbc_value_host_nullable_element(module, code, a.result);
        return !a.other && storage && type && type->kind == XRT_VALUE_CLASS && type->class_storage == storage &&
            rbc_value_string(module, code, a.source, false);
    }
    case XR_RBC_VALUE_NET_RESOLVE:
        return !a.other && a.index == XR_NATIVE_CALLABLE_NET_RESOLVE_ALL && xr_rbc_module_code_owner(module) &&
            rbc_value_string(module,code,a.source,false) && rbc_value_array(module,code,a.result,true) &&
            rbc_value_kind(module,code,a.result) == XRT_VALUE_ARRAY_STRING;
    case XR_RBC_VALUE_BUFFER_BORROW_PTR: {
        if (!xr_rbc_module_code_owner(module) || a.index != XR_NATIVE_CALLABLE_BUFFER_BORROW_PTR || a.other ||
            !rbc_value_inline(module, code, a.source, false) || !rbc_value_inline(module, code, a.result, true))
            return false;
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        const XrtValueImageType *from = &image->types[rbc_value_home(code, a.source)->type - 1];
        const XrtValueImageType *to = &image->types[rbc_value_home(code, a.result)->type - 1];
        return from->kind == XRT_VALUE_CLASS && from->class_storage == XR_NATIVE_DECLARATION_BUFFER_STORAGE &&
            to->kind == XRT_VALUE_CLASS && to->class_storage == XR_NATIVE_DECLARATION_BUFFER_MUT_PTR;
    }
    case XR_RBC_VALUE_BUFFER_ALLOC: case XR_RBC_VALUE_BUFFER_LENGTH: case XR_RBC_VALUE_BUFFER_RESIZE: {
        bool allocate = a.operation == XR_RBC_VALUE_BUFFER_ALLOC;
        uint32_t owner = allocate ? a.result : a.source;
        if (!xr_rbc_module_code_owner(module) || !rbc_value_inline(module, code, owner, allocate)) return false;
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        const XrtValueImageType *type = &image->types[rbc_value_home(code, owner)->type - 1];
        if (type->kind != XRT_VALUE_CLASS || type->class_storage != XR_NATIVE_DECLARATION_BUFFER_STORAGE)
            return false;
        if (a.operation == XR_RBC_VALUE_BUFFER_LENGTH)
            return a.index == XR_NATIVE_CALLABLE_BUFFER_LENGTH && !a.other &&
                rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
        if (a.operation == XR_RBC_VALUE_BUFFER_RESIZE)
            return a.index == XR_NATIVE_CALLABLE_BUFFER_RESIZE && !a.first && !a.count && !a.window &&
                rbc_value_scalar(code, function, a.other, XR_RBC_BITS) &&
                rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
        return rbc_value_scalar(code, function, a.source, XR_RBC_BITS) &&
            (a.index == XR_NATIVE_CALLABLE_BUFFER_ALLOCATE_ALIGNED ?
                rbc_value_scalar(code, function, a.other, XR_RBC_BITS) :
                !a.other && (a.index == XR_NATIVE_CALLABLE_BUFFER_ALLOCATE ||
                    a.index == XR_NATIVE_CALLABLE_BUFFER_ALLOCATE_ZEROED));
    }
    case XR_RBC_VALUE_BUFFER_PTR_READONLY: case XR_RBC_VALUE_BUFFER_PTR_OFFSET:
    case XR_RBC_VALUE_BUFFER_PTR_LOAD: case XR_RBC_VALUE_BUFFER_PTR_STORE: {
        if (!xr_rbc_module_code_owner(module) || a.index || a.first || a.count ||
            !rbc_value_inline(module, code, a.source, false)) return false;
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        const XrLirValueHome *source = rbc_value_home(code, a.source);
        const XrtValueImageType *type = &image->types[source->type - 1];
        bool writable = type->class_storage == XR_NATIVE_DECLARATION_BUFFER_MUT_PTR;
        if (type->kind != XRT_VALUE_CLASS || (!writable && type->class_storage != XR_NATIVE_DECLARATION_BUFFER_PTR))
            return false;
        if (a.operation == XR_RBC_VALUE_BUFFER_PTR_READONLY) {
            if (a.other || a.window || !rbc_value_inline(module, code, a.result, true)) return false;
            const XrtValueImageType *result = &image->types[rbc_value_home(code, a.result)->type - 1];
            return result->kind == XRT_VALUE_CLASS && result->class_storage == XR_NATIVE_DECLARATION_BUFFER_PTR;
        }
        if (!rbc_value_scalar(code, function, a.other, XR_RBC_BITS)) return false;
        if (a.operation == XR_RBC_VALUE_BUFFER_PTR_OFFSET)
            return !a.window && rbc_value_inline(module, code, a.result, true) &&
                rbc_value_home(code, a.result)->type == source->type;
        if (a.operation == XR_RBC_VALUE_BUFFER_PTR_LOAD)
            return !a.window && rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
        return writable && !a.result && rbc_value_scalar(code, function, a.window, XR_RBC_BITS);
    }
    case XR_RBC_VALUE_MEM_FENCE:
        return xr_rbc_module_code_owner(module) && !a.result && !a.other && !a.index &&
            !a.first && !a.count && !a.window && rbc_value_scalar(code, function, a.source, XR_RBC_BITS);
    case XR_RBC_VALUE_BUFFER_PTR_COPY: case XR_RBC_VALUE_BUFFER_PTR_MOVE: {
        if (!xr_rbc_module_code_owner(module) || a.result || a.index || a.first || a.count ||
            !rbc_value_inline(module, code, a.source, false) || !rbc_value_inline(module, code, a.other, false) ||
            !rbc_value_scalar(code, function, a.window, XR_RBC_BITS)) return false;
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        const XrtValueImageType *to = &image->types[rbc_value_home(code, a.source)->type - 1];
        const XrtValueImageType *from = &image->types[rbc_value_home(code, a.other)->type - 1];
        return to->kind == XRT_VALUE_CLASS && to->class_storage == XR_NATIVE_DECLARATION_BUFFER_MUT_PTR &&
            from->kind == XRT_VALUE_CLASS && (from->class_storage == XR_NATIVE_DECLARATION_BUFFER_PTR ||
                (a.operation == XR_RBC_VALUE_BUFFER_PTR_COPY && from->class_storage == XR_NATIVE_DECLARATION_BUFFER_MUT_PTR));
    }
    case XR_RBC_VALUE_NET_LISTEN: {
        const XrtValueImageType *type = rbc_value_host_nullable_element(module, code, a.result);
        return xr_rbc_module_code_owner(module) && !a.first && !a.count &&
            a.index == XR_NATIVE_CALLABLE_NET_LISTEN_FD && type && type->kind == XRT_VALUE_CLASS &&
            type->class_storage == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE &&
            rbc_value_scalar(code, function, a.source, XR_RBC_BITS) &&
            rbc_value_scalar(code, function, a.other, XR_RBC_BITS) &&
            rbc_value_scalar(code, function, a.window, XR_RBC_BITS);
    }
    case XR_RBC_VALUE_NET_UDP_BIND: {
        const XrtValueImageType *type = rbc_value_host_nullable_element(module, code, a.result);
        return xr_rbc_module_code_owner(module) &&
            a.index == XR_NATIVE_CALLABLE_NET_UDP_BIND && type && type->kind == XRT_VALUE_CLASS &&
            type->class_storage == XR_NATIVE_DECLARATION_NET_CONN_STORAGE &&
            rbc_value_scalar(code, function, a.source, XR_RBC_BITS) &&
            rbc_value_string_borrow_operand(module, code, a.other);
    }
    case XR_RBC_VALUE_NET_TLS_SERVER_CONTEXT: {
#ifdef XR_PRODUCT_NET_TLS
        const XrtValueImageType *type = rbc_value_host_nullable_element(module, code, a.result);
        if (!owned || a.index != XR_NATIVE_CALLABLE_NET_TLS_SERVER_CONTEXT || !type ||
            type->kind != XRT_VALUE_CLASS || type->class_storage != XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE ||
            a.source || a.other || a.window || a.count != 5 || !code->arguments || a.first > code->argument_count ||
            a.count > code->argument_count - a.first) return false;
        const uint32_t *args = code->arguments + a.first;
        return rbc_value_string_borrow_operand(module, code, args[0]) && rbc_value_string_borrow_operand(module, code, args[1]) &&
            rbc_value_string_borrow_operand(module, code, args[2]) && rbc_value_scalar(code, function, args[3], XR_RBC_BITS) &&
            rbc_value_kind(module, code, args[4]) == XRT_VALUE_ARRAY_U8 && rbc_value_array(module, code, args[4], false);
#else
        return false;
#endif
    }
    case XR_RBC_VALUE_NET_UDP_MULTICAST_BIND: {
        const XrtValueImageType *type = rbc_value_host_nullable_element(module, code, a.result);
        if (!owned || a.index != XR_NATIVE_CALLABLE_NET_UDP_MULTICAST_BIND || !type ||
            type->kind != XRT_VALUE_CLASS || type->class_storage != XR_NATIVE_DECLARATION_NET_CONN_STORAGE ||
            a.source || a.other || a.window || a.count != 4 || !code->arguments ||
            a.first > code->argument_count || a.count > code->argument_count - a.first) return false;
        const uint32_t *args = code->arguments + a.first;
        return rbc_value_string_borrow_operand(module, code, args[0]) &&
            rbc_value_scalar(code, function, args[1], XR_RBC_BITS) &&
            rbc_value_scalar(code, function, args[2], XR_RBC_BITS) &&
            rbc_value_scalar(code, function, args[3], XR_RBC_BITS);
    }
    case XR_RBC_VALUE_NET_SOCKET_FD: case XR_RBC_VALUE_NET_SOCKET_ERRNO: {
        if (!xr_rbc_module_code_owner(module) || a.other || a.window || a.first || a.count ||
            !rbc_value_inline(module, code, a.source, false) ||
            !rbc_value_scalar(code, function, a.result, XR_RBC_BITS)) return false;
        const XrtValueImageType *type = &xr_rbc_module_value_image(module)->types[rbc_value_home(code, a.source)->type - 1];
        const bool fd = a.operation == XR_RBC_VALUE_NET_SOCKET_FD;
        const uint32_t conn = fd ? XR_NATIVE_CALLABLE_NET_CONN_FD : XR_NATIVE_CALLABLE_NET_CONN_ERRNO;
        const uint32_t listener = fd ? XR_NATIVE_CALLABLE_NET_LISTENER_FD : XR_NATIVE_CALLABLE_NET_LISTENER_ERRNO;
        return type->kind == XRT_VALUE_CLASS &&
            ((a.index == conn && type->class_storage == XR_NATIVE_DECLARATION_NET_CONN_STORAGE) ||
             (a.index == listener && type->class_storage == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE));
    }
    case XR_RBC_VALUE_NET_LISTENER_PORT: case XR_RBC_VALUE_NET_LISTENER_CODE:
    case XR_RBC_VALUE_NET_LISTENER_CLOSE: {
        if (!xr_rbc_module_code_owner(module) || a.other || a.window || a.first || a.count ||
            !rbc_value_inline(module, code, a.source, false))
            return false;
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        const XrtValueImageType *type = &image->types[rbc_value_home(code, a.source)->type - 1];
        if (type->kind != XRT_VALUE_CLASS || type->class_storage != XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE)
            return false;
        if (a.operation == XR_RBC_VALUE_NET_LISTENER_CLOSE)
            return !a.result && a.index == XR_NATIVE_CALLABLE_NET_LISTENER_CLOSE;
        uint32_t callable = a.operation == XR_RBC_VALUE_NET_LISTENER_PORT ?
            XR_NATIVE_CALLABLE_NET_LISTENER_PORT : XR_NATIVE_CALLABLE_NET_LISTENER_LAST_CODE;
        return a.index == callable && rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
    }
    case XR_RBC_VALUE_NET_CONN_SET_DEADLINE: case XR_RBC_VALUE_NET_CONN_SHUTDOWN: {
        const bool set_deadline = a.operation == XR_RBC_VALUE_NET_CONN_SET_DEADLINE;
        const uint32_t callable = set_deadline ? XR_NATIVE_CALLABLE_NET_CONN_SET_DEADLINE :
            XR_NATIVE_CALLABLE_NET_CONN_SHUTDOWN;
        if (!xr_rbc_module_code_owner(module) || a.index != callable ||
            a.first || a.count || !rbc_value_inline(module, code, a.source, false)) return false;
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        const XrtValueImageType *source = &image->types[rbc_value_home(code, a.source)->type - 1];
        return source->kind == XRT_VALUE_CLASS && source->class_storage == XR_NATIVE_DECLARATION_NET_CONN_STORAGE &&
            rbc_value_scalar(code, function, a.other, XR_RBC_BITS) &&
            (set_deadline ? rbc_value_scalar(code, function, a.window, XR_RBC_BITS) : !a.window) &&
            rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
    }
    case XR_RBC_VALUE_NET_ACCEPT: case XR_RBC_VALUE_NET_ACCEPT_DEADLINE: {
        if (!xr_rbc_module_code_owner(module) || !rbc_value_inline(module, code, a.source, false))
            return false;
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        const XrtValueImageType *source = &image->types[rbc_value_home(code, a.source)->type - 1];
        if (source->kind != XRT_VALUE_CLASS || source->class_storage != XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE)
            return false;
        if (a.operation == XR_RBC_VALUE_NET_ACCEPT_DEADLINE)
            return a.index == XR_NATIVE_CALLABLE_NET_ACCEPT_DEADLINE &&
                rbc_value_scalar(code, function, a.other, XR_RBC_BITS) &&
                rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
        const XrtValueImageType *type = rbc_value_host_nullable_element(module, code, a.result);
        return !a.other && a.index == XR_NATIVE_CALLABLE_NET_ACCEPT && type && type->kind == XRT_VALUE_CLASS &&
            type->class_storage == XR_NATIVE_DECLARATION_NET_CONN_STORAGE && function->source_ids &&
            function->source_id_count == function->code_count && function->source_ids[pc];
    }

#ifndef XR_PRODUCT_NET_TLS
    case XR_RBC_VALUE_NET_TLS_READ_OWNED:
        return false;
#else
    case XR_RBC_VALUE_NET_TLS_READ_OWNED:
#endif
    case XR_RBC_VALUE_NET_TCP_READ_OWNED: case XR_RBC_VALUE_NET_STREAM_READ_OWNED: {
        const uint32_t callable = a.operation == XR_RBC_VALUE_NET_TCP_READ_OWNED ? XR_NATIVE_CALLABLE_NET_TCP_READ_OWNED :
            a.operation == XR_RBC_VALUE_NET_TLS_READ_OWNED ? XR_NATIVE_CALLABLE_NET_TLS_READ_OWNED :
            XR_NATIVE_CALLABLE_NET_STREAM_READ_OWNED;
        if (!xr_rbc_module_code_owner(module) || a.index != callable ||
            a.first || a.count || !rbc_value_inline(module, code, a.source, false) ||
            !function->source_ids || function->source_id_count != function->code_count ||
            !function->source_ids[pc]) return false;
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        const XrtValueImageType *type = &image->types[rbc_value_home(code, a.source)->type - 1];
        return type->kind == XRT_VALUE_CLASS && type->class_storage == XR_NATIVE_DECLARATION_NET_CONN_STORAGE &&
            rbc_value_scalar(code, function, a.other, XR_RBC_BITS) &&
            rbc_value_scalar(code, function, a.window, XR_RBC_BITS) &&
            rbc_value_host_nullable_backing(module, code, a.result, XRT_VALUE_ARRAY_U8);
    }
    case XR_RBC_VALUE_NET_UDP_PEER_HOST: case XR_RBC_VALUE_NET_UDP_PEER_PORT: {
        if (!xr_rbc_module_code_owner(module) || a.other || !rbc_value_inline(module, code, a.source, false))
            return false;
        const XrtValueImageType *type = &xr_rbc_module_value_image(module)->types[rbc_value_home(code, a.source)->type - 1];
        if (type->kind != XRT_VALUE_CLASS || type->class_storage != XR_NATIVE_DECLARATION_NET_CONN_STORAGE)
            return false;
        return a.operation == XR_RBC_VALUE_NET_UDP_PEER_HOST ?
            a.index == XR_NATIVE_CALLABLE_NET_UDP_PEER_HOST && rbc_value_string(module, code, a.result, true) :
            a.index == XR_NATIVE_CALLABLE_NET_UDP_PEER_PORT && rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
    }
    case XR_RBC_VALUE_NET_UDP_SEND:
        if (a.index != XR_NATIVE_CALLABLE_NET_UDP_SEND || a.count != 2 || !code->arguments ||
            a.first > code->argument_count || a.count > code->argument_count - a.first ||
            !rbc_value_string_borrow_operand(module, code, a.window) ||
            !rbc_value_scalar(code, function, code->arguments[a.first], XR_RBC_BITS) ||
            !rbc_value_scalar(code, function, code->arguments[a.first + 1], XR_RBC_BITS)) return false;
        /* Datagram and stream sends share the connection and payload value homes. */
        /* fall through */
    case XR_RBC_VALUE_NET_WRITE: {
        if (!xr_rbc_module_code_owner(module) ||
            (a.operation == XR_RBC_VALUE_NET_WRITE && a.index != XR_NATIVE_CALLABLE_NET_TCP_WRITE &&
             a.index != XR_NATIVE_CALLABLE_NET_STREAM_WRITE) ||
            !rbc_value_inline(module, code, a.source, false) ||
            !rbc_value_array(module, code, a.other, false) ||
            rbc_value_kind(module, code, a.other) != XRT_VALUE_ARRAY_U8 ||
            !function->source_ids || function->source_id_count != function->code_count ||
            !function->source_ids[pc]) return false;
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        const XrtValueImageType *type = &image->types[rbc_value_home(code, a.source)->type - 1];
        return type->kind == XRT_VALUE_CLASS && type->class_storage == XR_NATIVE_DECLARATION_NET_CONN_STORAGE &&
            rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
    }
    case XR_RBC_VALUE_NET_READ_INTO: {
        const XrRbcCodeOwner *owner = xr_rbc_module_code_owner(module);
        const size_t f = (size_t)(function - module->functions);
        const XrLirValueHomes *homes = code->homes;
        const XrLirHomeBinding *binding = rbc_value_binding(code, a.other);
        if (!owner || f >= owner->function_count || !owner->value_homes || !owner->value_codes ||
            owner->value_homes[f] != homes || owner->value_codes[f] != code ||
            (a.index != XR_NATIVE_CALLABLE_NET_READ_INTO && a.index != XR_NATIVE_CALLABLE_NET_UDP_RECEIVE) ||
            a.count || !a.first ||
            !homes || !homes->workspaces || a.first > homes->workspace_count ||
            !binding || binding->kind != XR_LIR_HOME_BINDING_LOCAL ||
            !rbc_value_binding_valid(module, code, function, a.other) ||
            rbc_value_kind(module, code, a.other) != XRT_VALUE_ARRAY_U8 ||
            !rbc_value_inline(module, code, a.source, false) ||
            !function->source_ids || function->source_id_count != function->code_count || !function->source_ids[pc])
            return false;
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        const XrLirValueHome *source_home = rbc_value_home(code, a.source);
        const XrtValueImageType *type = &image->types[source_home->type - 1];
        const XrLirHomeWorkspace *stage = &homes->workspaces[a.first - 1];
        return type->kind == XRT_VALUE_CLASS && type->class_storage == XR_NATIVE_DECLARATION_NET_CONN_STORAGE &&
            rbc_value_scalar(code, function, a.result, XR_RBC_BITS) &&
            rbc_value_scalar(code, function, a.window, XR_RBC_BITS) &&
            stage->kind == XR_LIR_HOME_WORKSPACE_NET_READ_INTO && stage->value == a.other &&
            stage->type == binding->type && stage->first_owner < homes->frame.slot_count &&
            homes->frame.owned_offsets[stage->first_owner] == stage->offset &&
            stage->first_owner != binding->first_owner && stage->first_owner != source_home->first_owner;
    }
    case XR_RBC_VALUE_NET_TLS_HANDSHAKE:
#ifdef XR_PRODUCT_NET_TLS
        if (a.index == XR_NATIVE_CALLABLE_NET_TLS_SERVER_HANDSHAKE_CONTEXT) {
            if (!xr_rbc_module_code_owner(module) || a.count || a.first || !function->source_ids ||
                function->source_id_count != function->code_count || !function->source_ids[pc] ||
                !rbc_value_inline(module, code, a.source, false) || !rbc_value_inline(module, code, a.other, false))
                return false;
            const XrtValueImage *image = xr_rbc_module_value_image(module);
            const XrtValueImageType *connection = &image->types[rbc_value_home(code, a.source)->type - 1];
            const XrtValueImageType *context = &image->types[rbc_value_home(code, a.other)->type - 1];
            return connection->kind == XRT_VALUE_CLASS && connection->class_storage == XR_NATIVE_DECLARATION_NET_CONN_STORAGE &&
                context->kind == XRT_VALUE_CLASS && context->class_storage == XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE &&
                rbc_value_scalar(code, function, a.window, XR_RBC_BITS) && rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
        }
        if (!xr_rbc_module_code_owner(module) || a.index != XR_NATIVE_CALLABLE_NET_TLS_HANDSHAKE ||
            a.count != 1 || !code->arguments || a.first >= code->argument_count ||
            !rbc_value_inline(module, code, a.source, false) ||
            !function->source_ids || function->source_id_count != function->code_count ||
            !function->source_ids[pc]) return false;
        {
            const uint32_t wire = code->arguments[a.first];
            const XrtValueImage *image = xr_rbc_module_value_image(module);
            const XrtValueImageType *type = &image->types[rbc_value_home(code, a.source)->type - 1];
            return type->kind == XRT_VALUE_CLASS && type->class_storage == XR_NATIVE_DECLARATION_NET_CONN_STORAGE &&
                rbc_value_string_borrow_operand(module, code, a.other) &&
                rbc_value_scalar(code, function, a.window, XR_RBC_BITS) &&
                rbc_value_kind(module, code, wire) == XRT_VALUE_ARRAY_U8 &&
                rbc_value_array(module, code, wire, false) &&
                rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
        }
#else
        return false;
#endif
    case XR_RBC_VALUE_NET_CONNECT: case XR_RBC_VALUE_NET_CONN_CODE:
    case XR_RBC_VALUE_NET_CONN_CLOSE: case XR_RBC_VALUE_NET_CONN_IS_TLS: case XR_RBC_VALUE_NET_TLS_PROTOCOL: {
        bool connect = a.operation == XR_RBC_VALUE_NET_CONNECT;
        uint32_t object = connect ? a.result : a.source;
        if (!xr_rbc_module_code_owner(module) || !rbc_value_inline(module, code, object, connect))
            return false;
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        const XrtValueImageType *type = &image->types[rbc_value_home(code, object)->type - 1];
        if (type->kind != XRT_VALUE_CLASS || type->class_storage != XR_NATIVE_DECLARATION_NET_CONN_STORAGE)
            return false;
        if (a.operation == XR_RBC_VALUE_NET_CONN_CLOSE)
            return !a.result && !a.other && a.index == XR_NATIVE_CALLABLE_NET_CONN_CLOSE;
        if (a.operation == XR_RBC_VALUE_NET_CONN_IS_TLS)
            return !a.other && !a.first && !a.count && !a.window &&
                a.index == XR_NATIVE_CALLABLE_NET_CONN_IS_TLS &&
                rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
        if (a.operation == XR_RBC_VALUE_NET_TLS_PROTOCOL) {
#ifdef XR_PRODUCT_NET_TLS
            return !a.other && !a.first && !a.count && !a.window && a.index == XR_NATIVE_CALLABLE_NET_TLS_PROTOCOL &&
                rbc_value_host_nullable_backing(module, code, a.result, XRT_VALUE_STRING);
#else
            return false;
#endif
        }
        return connect ? !a.first && !a.count && a.index == XR_NATIVE_CALLABLE_NET_CONNECT_FD &&
            rbc_value_string(module, code, a.source, false) &&
            rbc_value_scalar(code, function, a.other, XR_RBC_BITS) &&
            rbc_value_scalar(code, function, a.window, XR_RBC_BITS) :
            a.index == XR_NATIVE_CALLABLE_NET_CONN_LAST_CODE && !a.other &&
            rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
    }
    case XR_RBC_VALUE_HOST_FILE_READ:
        return xr_native_host_shape(a.index) == XR_NATIVE_HOST_FILE_READ &&
            rbc_value_file_storage(module, code, a.source, false) && rbc_value_scalar(code, function, a.other, XR_RBC_BITS) &&
            rbc_value_host_nullable_backing(module, code, a.result, XRT_VALUE_ARRAY_U8);
    case XR_RBC_VALUE_HOST_LOAD_AVERAGE:
        return !a.source && !a.other && !a.index && !a.first && !a.count && !a.window &&
            rbc_value_host_nullable_backing(module, code, a.result, XRT_VALUE_ARRAY_F64);
    case XR_RBC_VALUE_HOST_OPTIONAL_STRING_QUERY:
        return !a.other && !a.first && !a.count && !a.window &&
            xr_native_host_shape(a.index) == XR_NATIVE_HOST_OPTIONAL_STRING_QUERY &&
            (a.index == XR_NATIVE_CALLABLE_OS_GETENV ?
                rbc_value_string(module, code, a.source, false) : !a.source) &&
            rbc_value_host_nullable_backing(module, code, a.result, XRT_VALUE_STRING);
    case XR_RBC_VALUE_HOST_STRING_QUERY:
        return !a.source && !a.other && !a.first && !a.count && !a.window &&
            xr_native_host_shape(a.index) == XR_NATIVE_HOST_OWNED_STRING_QUERY &&
            rbc_value_string(module, code, a.result, true);
    case XR_RBC_VALUE_HOST_CHDIR: case XR_RBC_VALUE_HOST_CHMOD: {
        const bool chmod = a.operation == XR_RBC_VALUE_HOST_CHMOD;
        const uint32_t callable = chmod ? XR_NATIVE_CALLABLE_IO_CHMOD : XR_NATIVE_CALLABLE_IO_CHDIR;
        if (!owned || function->cleanup_only || a.index != callable || a.first || a.count || a.window ||
            !rbc_value_inline(module, code, a.source, false) ||
            (chmod ? !rbc_value_scalar(code, function, a.other, XR_RBC_BITS) : a.other != 0)) return false;
        const XrLirValueHome *home = rbc_value_home(code, a.source);
        return xrt_value_image_io_path_shape(xr_rbc_module_value_image(module), home->type) &&
            rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
    }
    case XR_RBC_VALUE_HOST_ENVIRONMENT_SNAPSHOT:
        return owned && !function->cleanup_only && a.index == XR_NATIVE_CALLABLE_OS_ENVIRON_BLOCK &&
            !a.source && !a.other && !a.first && !a.count && !a.window &&
            rbc_value_array(module, code, a.result, true) &&
            rbc_value_kind(module, code, a.result) == XRT_VALUE_ARRAY_STRING;
    case XR_RBC_VALUE_HOST_ENVIRONMENT_EDIT: {
        const uint32_t arity = xr_native_host_environment_edit_arity(a.index);
        return owned && !function->cleanup_only && arity && !a.first && !a.count && !a.window &&
            rbc_value_string(module, code, a.source, false) &&
            (arity == 2 ? rbc_value_string(module, code, a.other, false) : !a.other) &&
            rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
    }
    case XR_RBC_VALUE_HOST_PROCESS_SIGNAL:
        return owned && !function->cleanup_only && !a.index && !a.first && !a.count && !a.window &&
            rbc_value_scalar(code, function, a.source, XR_RBC_BITS) &&
            rbc_value_scalar(code, function, a.other, XR_RBC_BITS) &&
            rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
    case XR_RBC_VALUE_HOST_EXEC_SHELL_SPAWN:
        return owned && !function->cleanup_only && a.index == XR_NATIVE_CALLABLE_OS_EXEC_SHELL_SPAWN &&
            !a.first && !a.count && rbc_value_string(module, code, a.source, false) &&
            rbc_value_scalar(code, function, a.other, XR_RBC_BITS) &&
            rbc_value_scalar(code, function, a.window, XR_RBC_BITS) &&
            rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
    case XR_RBC_VALUE_HOST_PROCESS_SPAWN:
        return owned && rbc_process_spawn_access(module, code, function, a);
    case XR_RBC_VALUE_HOST_PROCESS_EXIT:
        return owned && !a.other && !a.result && !a.index &&
            rbc_value_scalar(code, function, a.source, XR_RBC_BITS);
    case XR_RBC_VALUE_HOST_ONCE_GATE: case XR_RBC_VALUE_HOST_ONCE_ACQUIRE: {
        const bool create = a.operation == XR_RBC_VALUE_HOST_ONCE_GATE;
        uint32_t cell = create ? a.result : a.source;
        return owned && !function->cleanup_only && xr_rbc_module_code_owner(module) &&
            function->source_ids && function->source_id_count == function->code_count && function->source_ids[pc] &&
            !a.other && !(create ? a.source : a.result) &&
            a.index == (create ? XR_NATIVE_CALLABLE_SYS_ONCE_GATE : XR_NATIVE_CALLABLE_SYS_ONCE_ACQUIRE) &&
            rbc_value_kind(module, code, cell) == XRT_VALUE_ATOMIC_BOOL &&
            rbc_value_inline(module, code, cell, create);
    }
    case XR_RBC_VALUE_HOST_PIPE_OPEN:
        return owned && !function->cleanup_only && !a.source && !a.other && !a.first && !a.count && !a.window &&
            a.index == XR_NATIVE_CALLABLE_SYS_PIPE_OPEN && xr_rbc_module_code_owner(module) &&
            rbc_value_pipe_open_home(module, code, a.result);
    case XR_RBC_VALUE_CHECKED_PIPE_OPEN:
        return owned && !function->cleanup_only && !a.source && !a.first && a.count <= 1 &&
            (a.index == XR_NATIVE_CALLABLE_SYS_PIPE_OPEN || a.index == XR_NATIVE_CALLABLE_OS_EXEC_PIPE_OPEN) &&
            xr_rbc_module_code_owner(module) &&
            rbc_value_pipe_open_home(module, code, a.result) &&
            rbc_value_scalar(code, function, a.other, XR_RBC_BITS) &&
            a.window < function->register_count && rbc_register_kind(function, a.window) == XR_RBC_CALL_WINDOW &&
            rbc_checked_receivers(module, function, code, pc, (uint32_t)index, a);
    case XR_RBC_VALUE_CHECKED_PIPE_CALL: {
        if (!owned || function->cleanup_only || (a.source != 0 && a.source != 2 && a.source != 3) ||
            (!a.source && a.first) || a.count > 1 ||
            a.index >= module->function_count || a.window >= function->register_count ||
            rbc_register_kind(function, a.window) != XR_RBC_CALL_WINDOW ||
            !rbc_value_scalar(code, function, a.other, XR_RBC_BITS)) return false;
        const XrRbcFunction *target = &module->functions[a.index];
        const XrRbcValueCode *callee = xr_rbc_module_value_code(module, a.index);
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        const XrLirValueHome *home = rbc_value_home(code, a.result);
        if (!callee || !callee->homes || !callee->homes->owned_frame_needed || callee->homes->landing_parameter ||
            callee->error_type || callee->parameter_count != a.source || target->parameter_count != a.source ||
            target->capture_count ||
            target->spill_parameter_count || target->cleanup_only || target->generator_element ||
            !image || !home || !rbc_value_inline(module, code, a.result, true) ||
            home->type != rbc_result_value_type(callee)) return false;
        if (a.source) {
            if (!code->arguments || a.first > code->argument_count || a.source > code->argument_count - a.first ||
                !callee->parameters) return false;
            const uint32_t *args = code->arguments + a.first;
            if (a.source == 3 && (!rbc_value_string(module, code, args[0], false) ||
                !rbc_value_string(module, callee, callee->parameters[0], false))) return false;
            uint32_t first_scalar = a.source == 3 ? 1u : 0u;
            for (uint32_t p = first_scalar; p < a.source; ++p)
                if (!rbc_value_scalar(code, function, args[p], XR_RBC_BITS) ||
                    !rbc_value_scalar(callee, target, callee->parameters[p], XR_RBC_BITS)) return false;
        }
        const XrtValueImageType *type = &image->types[home->type - 1];
        if (a.source == 2)
            return type->kind == XRT_VALUE_CLASS && type->owned_count == 1 &&
                rbc_checked_receivers(module, function, code, pc, (uint32_t)index, a);
        return type->kind == XRT_VALUE_NULLABLE && type->owned_count == 1 && type->nullable_element &&
            type->nullable_element <= image->type_count &&
            image->types[type->nullable_element - 1].kind == XRT_VALUE_CLASS &&
            rbc_checked_receivers(module, function, code, pc, (uint32_t)index, a);
    }
    case XR_RBC_VALUE_HOST_PIPE_READ:
        return owned && !function->cleanup_only && !a.first && !a.count && !a.window &&
            a.index == XR_NATIVE_CALLABLE_SYS_PIPE_READ && xr_rbc_module_code_owner(module) &&
            rbc_value_scalar(code, function, a.source, XR_RBC_BITS) &&
            rbc_value_scalar(code, function, a.other, XR_RBC_BITS) &&
            rbc_value_host_nullable_backing(module, code, a.result, XRT_VALUE_ARRAY_U8);
    case XR_RBC_VALUE_SCOPE_AWAIT_RESULT:
        return owned && !function->cleanup_only && !a.first && a.index < XRT_SCOPE_CAPTURE_SLOTS && a.count <= 1 &&
            rbc_value_scalar(code,function,a.source,XR_RBC_TASK_GROUP) &&
            rbc_value_scalar(code,function,a.other,XR_RBC_BITS) &&
            (rbc_value_scalar(code,function,a.result,XR_RBC_BITS) || (rbc_value_host_nullable_element(module,code,a.result) &&
             xrt_value_image_capture_result(xr_rbc_module_value_image(module),rbc_value_home(code,a.result)->type))) &&
            a.window < function->register_count && rbc_register_kind(function,a.window) == XR_RBC_CALL_WINDOW &&
            rbc_checked_receivers(module,function,code,pc,(uint32_t)index,a);
    case XR_RBC_VALUE_CHECKED_PIPE_READ:
        return owned && !function->cleanup_only && !a.first && a.count <= 1 && xr_rbc_module_code_owner(module) &&
            rbc_value_scalar(code, function, a.source, XR_RBC_BITS) &&
            rbc_value_scalar(code, function, a.index, XR_RBC_BITS) &&
            rbc_value_scalar(code, function, a.other, XR_RBC_BITS) &&
            rbc_value_host_nullable_backing(module, code, a.result, XRT_VALUE_ARRAY_U8) &&
            a.window < function->register_count && rbc_register_kind(function, a.window) == XR_RBC_CALL_WINDOW &&
            rbc_checked_receivers(module, function, code, pc, (uint32_t)index, a);
    case XR_RBC_VALUE_CHECKED_CAPTURE_NEW: {
        const XrLirValueHome *home = rbc_value_home(code, a.result);
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        return owned && !function->cleanup_only && !a.source && a.count <= 1 &&
            xr_rbc_module_code_owner(module) && home &&
            (a.index == 5 ? xrt_value_image_exec_result_class(image, home->type) :
                !a.index && xrt_value_image_capture_class(image, home->type)) &&
            a.window < function->register_count && rbc_register_kind(function, a.window) == XR_RBC_CALL_WINDOW &&
            rbc_value_scalar(code, function, a.other, XR_RBC_BITS) &&
            rbc_value_inline_access_valid(module, code, function, rbc_capture_new_access(a)) &&
            rbc_checked_receivers(module, function, code, pc, (uint32_t)index, a);
    }
    case XR_RBC_VALUE_CHECKED_CAPTURE_BYTE:
        return owned && !function->cleanup_only && !a.first && a.count <= 1 &&
            rbc_value_array(module, code, a.source, false) &&
            rbc_value_kind(module, code, a.source) == XRT_VALUE_ARRAY_U8 &&
            rbc_value_scalar(code, function, a.index, XR_RBC_BITS) &&
            rbc_value_scalar(code, function, a.result, XR_RBC_BITS) &&
            rbc_value_scalar(code, function, a.other, XR_RBC_BITS) &&
            a.window < function->register_count && rbc_register_kind(function, a.window) == XR_RBC_CALL_WINDOW &&
            rbc_checked_receivers(module, function, code, pc, (uint32_t)index, a);
    case XR_RBC_VALUE_CHECKED_PROCESS_WAIT: {
        if (!owned || function->cleanup_only || a.first || a.index || a.count > 1 ||
            !xr_rbc_module_code_owner(module) || !rbc_value_inline(module, code, a.source, false) ||
            !rbc_value_scalar(code, function, a.result, XR_RBC_BITS) ||
            !rbc_value_scalar(code, function, a.other, XR_RBC_BITS) ||
            a.window >= function->register_count || rbc_register_kind(function, a.window) != XR_RBC_CALL_WINDOW)
            return false;
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        const XrLirValueHome *home = rbc_value_home(code, a.source);
        const XrtValueImageType *process = &image->types[home->type - 1];
        if (process->kind != XRT_VALUE_CLASS || process->class_storage || process->class_parent ||
            !process->element || process->element > image->type_count) return false;
        const XrtValueImageType *fields = &image->types[process->element - 1];
        if (fields->kind != XRT_VALUE_RECORD || fields->field_count != 2 || !image->slots ||
            fields->first_field > image->slot_count || image->slot_count - fields->first_field < 2) return false;
        const XrtValueImageSlot *slots = image->slots + fields->first_field;
        return rbc_image_value_kind(image, slots[0].type) == XRT_VALUE_I64 &&
            rbc_image_value_kind(image, slots[1].type) == XRT_VALUE_BOOL &&
            (slots[1].flags & XRT_VALUE_FIELD_MUTABLE) &&
            rbc_checked_receivers(module, function, code, pc, (uint32_t)index, a);
    }
    case XR_RBC_VALUE_CHECKED_CAPTURE_EMPTY:
        return owned && !function->cleanup_only && !a.source && !a.first && a.count <= 1 &&
            a.window < function->register_count && rbc_register_kind(function, a.window) == XR_RBC_CALL_WINDOW &&
            rbc_value_scalar(code, function, a.other, XR_RBC_BITS) &&
            rbc_checked_array_home(module, code, function, a) &&
            rbc_value_kind(module, code, a.result) == XRT_VALUE_ARRAY_U8 &&
            rbc_checked_receivers(module, function, code, pc, (uint32_t)index, a);
    case XR_RBC_VALUE_CHECKED_CAPTURE_PUSH: {
        if (!owned || function->cleanup_only || a.source || a.result || a.count > 1 ||
            a.window >= function->register_count || rbc_register_kind(function, a.window) != XR_RBC_CALL_WINDOW ||
            !rbc_value_scalar(code, function, a.other, XR_RBC_BITS) ||
            !rbc_value_array_access_valid(module, code, function, rbc_capture_push_access(a))) return false;
        uint32_t receiver = code->arguments[a.first];
        const XrLirHomeBinding *binding = rbc_value_binding(code, receiver);
        return binding && binding->kind == XR_LIR_HOME_BINDING_LOCAL &&
            rbc_value_kind(module, code, receiver) == XRT_VALUE_ARRAY_U8 &&
            rbc_checked_receivers(module, function, code, pc, (uint32_t)index, a);
    }
    case XR_RBC_VALUE_HOST_PIPE_WRITE:
        return owned && !function->cleanup_only && !a.first && !a.count && !a.window &&
            a.index == XR_NATIVE_CALLABLE_SYS_PIPE_WRITE && xr_rbc_module_code_owner(module) &&
            rbc_value_scalar(code, function, a.source, XR_RBC_BITS) &&
            rbc_value_array(module, code, a.other, false) &&
            rbc_value_kind(module, code, a.other) == XRT_VALUE_ARRAY_U8 &&
            rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
    case XR_RBC_VALUE_HOST_PIPE_CLOSE:
        /* A recovered cleanup may only close the captured exec pipe at
         * its own marked failure site. A direct fatal close needs no mark. */
        return owned && (!function->cleanup_only || !function->recovered ||
            (a.index == XR_NATIVE_CALLABLE_OS_EXEC_PIPE_CLOSE && pc >= 2 &&
                xr_rbc_word_op(function->code[pc - 2]) == XR_RBC_RECOVERY_MARK &&
                xr_rbc_word_op(function->code[pc - 1]) == XR_RBC_JMP)) &&
            !a.first && !a.count && !a.window &&
            (((a.index == XR_NATIVE_CALLABLE_SYS_PIPE_CLOSE || a.index == XR_NATIVE_CALLABLE_OS_EXEC_PIPE_CLOSE_WRITE) &&
                !a.other) ||
             (a.index == XR_NATIVE_CALLABLE_OS_EXEC_PIPE_CLOSE &&
                rbc_value_scalar(code, function, a.other, XR_RBC_BITS))) &&
            xr_rbc_module_code_owner(module) &&
            rbc_value_scalar(code, function, a.source, XR_RBC_BITS) &&
            rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
    case XR_RBC_VALUE_HOST_PIPE_CLEANUP_CLOSE:
        return owned && function->cleanup_only && !a.result && !a.index && function->source_ids &&
            function->source_id_count == function->code_count && function->source_ids[pc] &&
            rbc_value_scalar(code, function, a.source, XR_RBC_BITS) &&
            rbc_value_scalar(code, function, a.other, XR_RBC_BITS);
    case XR_RBC_VALUE_HOST_PIPE_CLEANUP_FINISH:
        return owned && !function->cleanup_only && !a.result && !a.index && !a.source && !a.other;
    case XR_RBC_VALUE_HOST_TEXT_RESULT:
        if (a.index == XR_NATIVE_CALLABLE_IO_MAKE_TEMP_DIR || a.index == XR_NATIVE_CALLABLE_IO_MAKE_TEMP_FILE) {
            const XrtValueImageType *path = rbc_value_host_nullable_element(module, code, a.result);
            const XrtValueImage *image = xr_rbc_module_value_image(module);
            return !a.other && rbc_value_string(module, code, a.source, false) && path &&
                xrt_value_image_io_path_shape(image, (uint32_t)(path - image->types) + 1);
        }
        return !a.other && xr_native_host_shape(a.index) == XR_NATIVE_HOST_TEXT_RESULT &&
            rbc_value_string(module, code, a.source, false) &&
            rbc_value_host_nullable_backing(module, code, a.result, XRT_VALUE_STRING);
    case XR_RBC_VALUE_HOST_DIRECTORY:
        if (a.other || xr_native_host_shape(a.index) != XR_NATIVE_HOST_DIRECTORY ||
            !xr_rbc_module_code_owner(module)) return false;
        switch (a.index) {
        case XR_NATIVE_CALLABLE_IO_DIR_OPEN:
            return rbc_value_string(module, code, a.source, false) &&
                rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
        case XR_NATIVE_CALLABLE_IO_DIR_NEXT:
            return rbc_value_scalar(code, function, a.source, XR_RBC_BITS) &&
                rbc_value_host_nullable_backing(module, code, a.result, XRT_VALUE_STRING);
        case XR_NATIVE_CALLABLE_IO_DIR_CLOSE:
            return rbc_value_scalar(code, function, a.source, XR_RBC_BITS) &&
                rbc_value_scalar(code, function, a.result, XR_RBC_BITS);
        default: return false;
        }
    case XR_RBC_VALUE_HOST_DIRECTORY_CLEANUP_CLOSE:
    case XR_RBC_VALUE_HOST_DIRECTORY_CLEANUP_POLL:
        return xr_rbc_module_code_owner(module) && function->source_ids &&
            function->source_id_count == function->code_count && function->source_ids[pc] &&
            !a.result && !a.other && !a.index &&
            (a.operation == XR_RBC_VALUE_HOST_DIRECTORY_CLEANUP_CLOSE ?
                rbc_value_scalar(code, function, a.source, XR_RBC_BITS) : !a.source);
    case XR_RBC_VALUE_HOST_DIRECTORY_FRAME:
        return rbc_directory_frame_entry(function,pc) && !a.index && !a.result && !a.source && !a.other &&
            function->source_ids[pc] == code->directory_frame_source;
    case XR_RBC_VALUE_CHECKED_CHANNEL_FIELD:
        return !a.first && a.count <= 1 && a.window < function->register_count &&
            rbc_register_kind(function,a.window) == XR_RBC_CALL_WINDOW &&
            rbc_value_scalar(code,function,a.other,XR_RBC_BITS) &&
            rbc_channel_pair_home(module, code, a.source, false) &&
            rbc_value_inline_access_valid(module,code,function,(XrRbcValueAccess){
                .operation=XR_RBC_VALUE_RECORD_FIELD,.index=a.index,.source=a.source,.result=a.result}) &&
            rbc_checked_receivers(module,function,code,pc,(uint32_t)index,a);
    case XR_RBC_VALUE_CHECKED_CHANNEL_NEW:
        return !a.index && !a.first && a.count <= 1 && a.window < function->register_count &&
            rbc_register_kind(function,a.window) == XR_RBC_CALL_WINDOW &&
            rbc_value_scalar(code,function,a.other,XR_RBC_BITS) &&
            rbc_channel_access_valid(module,code,function,(XrRbcValueAccess){
                .operation=XR_RBC_VALUE_CHANNEL_NEW,.source=a.source,.result=a.result}) &&
            rbc_checked_receivers(module,function,code,pc,(uint32_t)index,a);
    case XR_RBC_VALUE_CHECKED_STRING_RECV:
        return !a.first && a.count <= 1 && a.window < function->register_count &&
            rbc_register_kind(function, a.window) == XR_RBC_CALL_WINDOW &&
            rbc_value_kind(module, code, a.source) == XRT_VALUE_RECEIVER_STRING &&
            rbc_value_scalar(code, function, a.other, XR_RBC_BITS) &&
            (!a.index || rbc_value_scalar(code, function, a.index, XR_RBC_BITS)) &&
            rbc_channel_access_valid(module,code,function,(XrRbcValueAccess){
                .operation=XR_RBC_VALUE_CHANNEL_RECV,.source=a.source,.result=a.result}) &&
            rbc_checked_receivers(module,function,code,pc,(uint32_t)index,a);
    case XR_RBC_VALUE_CHECKED_NULLABLE_I64_UNWRAP: {
        if (a.index || a.first || a.count > 1 || a.window >= function->register_count ||
            rbc_register_kind(function, a.window) != XR_RBC_CALL_WINDOW ||
            !rbc_value_scalar(code, function, a.other, XR_RBC_BITS) ||
            !rbc_value_scalar(code, function, a.result, XR_RBC_BITS) || a.result == a.other ||
            !code->parameter_count || !code->parameters ||
            !rbc_class_read_receiver(module, code, code->parameters[0]) ||
            rbc_value_kind(module, code, code->parameters[0]) != XRT_VALUE_CLASS) return false;
        return rbc_checked_optional_i64_source(module, code, function, a.source) &&
            rbc_checked_receivers(module, function, code, pc, (uint32_t)index, a);
    }
    case XR_RBC_VALUE_CHECKED_DIRECT_CALL: {
        const XrLirValueHome *receiver = rbc_class_read_receiver(module, code, a.source);
        if (!receiver || rbc_value_kind(module, code, a.source) != XRT_VALUE_CLASS ||
            a.result || a.first || a.count > 1 || a.index >= module->function_count ||
            a.window >= function->register_count || rbc_register_kind(function, a.window) != XR_RBC_CALL_WINDOW ||
            !rbc_value_scalar(code, function, a.other, XR_RBC_BITS)) return false;
        const XrRbcFunction *target = &module->functions[a.index];
        const XrRbcValueCode *body = xr_rbc_module_value_code(module, a.index);
        if (!body || !body->homes ||
            body->parameter_count != 1 || !body->parameters || target->parameter_count != 1 ||
            target->aggregate_size || target->environment_size || target->cell_count || target->spill_count ||
            target->aggregate_parameter_count || target->aggregate_result_type || target->generator_element ||
            target->callable || target->unit_result || target->result_kind != XR_RBC_BITS || body->string_binding_setup || body->directory_frame_source ||
            !target->code_count || !target->code || !body->access_count || !body->accesses ||
            !target->source_ids || target->source_id_count != target->code_count) return false;
        const XrLirValueHome *formal = rbc_class_read_receiver(module, body, body->parameters[0]);
        return formal && formal->type == receiver->type && rbc_checked_append_body(target, body) &&
            rbc_checked_receivers(module, function, code, pc, (uint32_t)index, a);
    }
    case XR_RBC_VALUE_CLASS_ARRAY_PUSH_STATUS: {
        XrRbcValueAccess edit = a;
        edit.operation = XR_RBC_VALUE_CLASS_ARRAY_PUSH;
        edit.result = 0;
        if (a.count || a.first || !rbc_class_read_receiver(module, code, a.source) ||
            !rbc_value_scalar(code, function, a.result, XR_RBC_BITS) ||
            !rbc_value_scalar(code, function, a.other, XR_RBC_BITS) ||
            !rbc_value_inline_access_valid(module, code, function, edit)) return false;
        return rbc_class_field_kind(module, code, a.source, a.index) == XRT_VALUE_ARRAY_I64;
    }
    case XR_RBC_VALUE_CHECKED_CLASS_ARRAY_PUSH: case XR_RBC_VALUE_CHECKED_CLASS_ARRAY_SHIFT_I64: {
        bool shift = a.operation == XR_RBC_VALUE_CHECKED_CLASS_ARRAY_SHIFT_I64;
        XrRbcValueAccess edit;
        const XrLirValueHome *receiver = rbc_value_home(code, a.source);
        if ((!shift && a.result) || a.count > 1 || a.window >= function->register_count ||
            rbc_register_kind(function, a.window) != XR_RBC_CALL_WINDOW ||
            !rbc_value_scalar(code, function, a.other, XR_RBC_BITS) ||
            !receiver || receiver->parameter != 1 || receiver->first_owner != SIZE_MAX ||
            !code->parameter_count || !code->parameters || code->parameters[0] != a.source ||
            !rbc_value_checked_class_edit(code, a, &edit) ||
            !rbc_value_inline_access_valid(module, code, function, edit)) return false;
        return rbc_class_field_kind(module, code, a.source, a.index) == XRT_VALUE_ARRAY_I64 &&
            rbc_checked_receivers(module, function, code, pc, (uint32_t)index, a);
    }
    case XR_RBC_VALUE_CHECKED_TASK_AGGREGATE: {
        bool all = a.index == XR_LIR_ARRAY_OP_TASK_ALL_I64;
        if ((!all && a.index != XR_LIR_ARRAY_OP_TASK_FIRST) ||
            a.count > 1 || a.window >= function->register_count ||
            rbc_register_kind(function,a.window) != XR_RBC_CALL_WINDOW ||
            a.first > code->argument_count || a.source > code->argument_count - a.first ||
            (a.source && !code->arguments) || !rbc_value_scalar(code,function,a.other,XR_RBC_BITS)) return false;
        XrRbcRegisterKind item = XR_RBC_TASK_I64;
        if (all) {
            if (!rbc_value_scalar(code,function,a.result,XR_RBC_TASK_ARRAY_I64)) return false;
        } else if (rbc_value_scalar(code,function,a.result,XR_RBC_TASK_UNIT)) item = XR_RBC_TASK_UNIT;
        else if (rbc_value_scalar(code,function,a.result,XR_RBC_TASK_STRING)) item = XR_RBC_TASK_STRING;
        else if (!rbc_value_scalar(code,function,a.result,item)) return false;
        for (uint32_t i = 0; i < a.source; ++i)
            if (!rbc_value_scalar(code,function,code->arguments[a.first + i],item)) return false;
        return rbc_checked_receivers(module,function,code,pc,(uint32_t)index,a);
    }
    case XR_RBC_VALUE_HOST_DIRECTORY_NEXT_CHECKED:
    case XR_RBC_VALUE_CHECKED_EMPTY_ARRAY:
        return !a.first && !a.count && a.window < function->register_count &&
            rbc_register_kind(function,a.window) == XR_RBC_CALL_WINDOW &&
            rbc_value_scalar(code,function,a.other,XR_RBC_BITS) &&
            (a.operation == XR_RBC_VALUE_CHECKED_EMPTY_ARRAY ? !a.source && rbc_checked_array_home(module,code,function,a) :
                !a.index && rbc_value_scalar(code,function,a.source,XR_RBC_BITS) &&
                rbc_value_host_nullable_backing(module,code,a.result,XRT_VALUE_STRING)) &&
            rbc_checked_receivers(module,function,code,pc,(uint32_t)index,a);
    case XR_RBC_VALUE_CHECKED_RESULT: case XR_RBC_VALUE_CHECKED_ERROR: {
        bool failed = a.operation == XR_RBC_VALUE_CHECKED_ERROR;
        if (a.source || a.other || a.index >= code->access_count || code->accesses[a.index].count > 1) return false;
        size_t distance = failed ? 3 : 5 + code->accesses[a.index].count;
        if (pc < distance ||
            xr_rbc_word_base(function->code[pc - distance]) != (XR_RBC_VALUE_ACCESS | (a.index << 16))) return false;
        XrRbcValueAccess next = code->accesses[a.index];
        return rbc_value_checked_primitive(next.operation) &&
            a.result == (failed ? next.other : next.result) &&
            rbc_checked_receivers(module,function,code,pc-distance,a.index,next);
    }
    case XR_RBC_VALUE_CHECKED_ARRAY_PUSH: {
        if (!code->directory_frame_source || a.index != XR_LIR_ARRAY_OP_PUSH || a.count != 2 || a.other || a.source ||
            !rbc_value_scalar(code,function,a.result,XR_RBC_BITS)) return false;
        XrRbcValueAccess push = a;
        push.operation = XR_RBC_VALUE_ARRAY;
        push.result = 0;
        if (!rbc_value_array_access_valid(module,code,function,push)) return false;
        uint32_t receiver = code->arguments[a.first];
        return rbc_value_binding(code,receiver)->kind == XR_LIR_HOME_BINDING_LOCAL &&
            rbc_value_kind(module,code,receiver) == XRT_VALUE_ARRAY_STRING;
    }
    case XR_RBC_VALUE_MANAGED_FAILURE: {
        if (a.result || a.index > XR_LIR_MANAGED_PIPE_READ || (a.index && a.other) ||
            !rbc_value_scalar(code,function,a.source,XR_RBC_BITS)) return false;
        if (!a.other) return true;
        if (!code->directory_frame_source || !pc || !rbc_value_scalar(code,function,a.other,XR_RBC_BITS))
            return false;
        uint32_t previous = function->code[pc - 1], close = previous >> 16;
        if (pc > 1 && (previous & 65535u) == XR_RBC_VALUE_ACCESS && close < code->access_count &&
            code->accesses[close].operation == XR_RBC_VALUE_BINDING_DROP) {
            previous = function->code[pc - 2];
            close = previous >> 16;
        }
        return xr_rbc_word_op(previous) == XR_RBC_VALUE_ACCESS && close < code->access_count &&
            code->accesses[close].operation == XR_RBC_VALUE_HOST_DIRECTORY_CLOSE_CHECKED &&
            code->accesses[close].result == a.other;
    }
    case XR_RBC_VALUE_HOST_DIRECTORY_CLOSE_CHECKED:
        return !a.index && rbc_value_scalar(code,function,a.result,XR_RBC_BITS) &&
            rbc_value_scalar(code,function,a.source,XR_RBC_BITS) &&
            (!a.other || rbc_value_scalar(code,function,a.other,XR_RBC_BITS));
    case XR_RBC_VALUE_HOST_DIRECTORY_RETURN_GUARD: {
        if (a.index || a.result || !rbc_value_scalar(code,function,a.other,XR_RBC_BITS)) return false;
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        uint32_t result = rbc_result_value_type(code);
        XrtValueKind kind = rbc_image_value_kind(image,result);
        if (kind == XRT_VALUE_I64) return !a.source && function->result_kind == XR_RBC_BITS;
        if (kind != XRT_VALUE_NULLABLE) return false;
        XrtValueKind element = rbc_image_value_kind(image,image->types[result - 1].nullable_element);
        if (element == XRT_VALUE_STRING)
            return rbc_value_host_nullable_backing(module,code,a.source,XRT_VALUE_STRING);
        if (element != XRT_VALUE_ARRAY_STRING) return false;
        if (!a.source) return true;
        const XrLirHomeBinding *binding = rbc_value_binding(code,a.source);
        return binding && binding->kind == XR_LIR_HOME_BINDING_LOCAL &&
            binding->first_owner < code->homes->frame.slot_count &&
            rbc_value_kind(module,code,a.source) == XRT_VALUE_ARRAY_STRING;
    }
    case XR_RBC_VALUE_HOST_DIRECTORY_FAIL:
        return !a.index && !a.result && rbc_value_scalar(code,function,a.source,XR_RBC_BITS) &&
            rbc_value_scalar(code,function,a.other,XR_RBC_BITS);
    case XR_RBC_VALUE_HOST_FILE_STANDARD:
        return !a.other && xr_native_host_shape(a.index) == XR_NATIVE_HOST_FILE_STANDARD &&
            rbc_value_inline(module, code, a.result, true) && rbc_value_file_storage(module, code, a.result, false) &&
            rbc_value_scalar(code, function, a.source, XR_RBC_BITS);
    case XR_RBC_VALUE_HOST_FILE_FLUSH:
    case XR_RBC_VALUE_HOST_FILE_CLOSE:
        return !a.other && xr_native_host_shape(a.index) ==
            (a.operation == XR_RBC_VALUE_HOST_FILE_FLUSH ? XR_NATIVE_HOST_FILE_FLUSH : XR_NATIVE_HOST_FILE_CLOSE) &&
            rbc_value_file_storage(module,code,a.source,false) && rbc_value_scalar(code,function,a.result,XR_RBC_BITS);
    case XR_RBC_VALUE_HOST_FILE_WRITE: {
        if (a.count != 1 || a.window || a.first >= code->argument_count || !code->arguments ||
            !rbc_value_file_storage(module, code, a.source, false) ||
            !rbc_value_scalar(code, function, code->arguments[a.first], XR_RBC_BITS) ||
            !rbc_value_scalar(code, function, a.result, XR_RBC_BITS)) return false;
        XrNativeHostShape shape = xr_native_host_shape(a.index);
        return (shape == XR_NATIVE_HOST_FILE_WRITE_STRING && rbc_value_string_borrow_operand(module, code, a.other)) ||
            (shape == XR_NATIVE_HOST_FILE_WRITE_BYTES && rbc_value_array(module, code, a.other, false) &&
                rbc_value_kind(module, code, a.other) == XRT_VALUE_ARRAY_U8);
    }
    case XR_RBC_VALUE_BOOL_TRY_PARSE:
        return rbc_value_try_parse_valid(module,code,function,a,XRT_VALUE_BOOL,XR_POD_BOOL);
    case XR_RBC_VALUE_I64_TRY_PARSE:
        return rbc_value_try_parse_valid(module,code,function,a,XRT_VALUE_I64,XR_POD_I64);
    case XR_RBC_VALUE_F64_TRY_PARSE:
        return rbc_value_try_parse_valid(module,code,function,a,XRT_VALUE_F64,XR_POD_F64);
    case XR_RBC_VALUE_STATE_READ:
        return !a.other && rbc_value_scalar(code,function,a.source,XR_RBC_STATE_REF) &&
            (rbc_value_module_array(module,code,function,a.result) || rbc_value_owner(module,code,a.result,true));
    case XR_RBC_VALUE_STATE_WRITE:
        return !a.result && rbc_value_scalar(code,function,a.source,XR_RBC_STATE_REF) &&
            rbc_value_owner(module,code,a.other,false);
    case XR_RBC_VALUE_STATE_GROUP_INITIALIZE:
        return rbc_value_state_group(module,code,function,a);
    case XR_RBC_VALUE_STATE_CONSTRUCT: case XR_RBC_VALUE_STATE_INITIALIZE: {
        const XrtModuleLayoutSpec *spec = module->state_spec;
        if (!spec || !spec->values || !spec->values->types || !spec->slots || a.index >= spec->slot_count ||
            !rbc_value_scalar(code,function,a.source,XR_RBC_STATE) || !rbc_value_owner(module,code,a.other,false)) return false;
        XrtModuleSlotSpec slot = spec->slots[a.index];
        if (!slot.type || slot.type > spec->values->type_count || slot.type != rbc_value_home(code,a.other)->type)
            return false;
        return a.operation == XR_RBC_VALUE_STATE_INITIALIZE ? !a.result && !(slot.flags & XRT_MODULE_SLOT_MUTABLE) :
            (slot.flags & XRT_MODULE_SLOT_MUTABLE) && rbc_value_scalar(code,function,a.result,XR_RBC_STATE_REF);
    }
    case XR_RBC_VALUE_INVOKE_INDIRECT: {
        if (!a.index || a.index>module->callable_type_count || !a.count || !code->arguments ||
            a.first>code->argument_count || a.count>code->argument_count-a.first ||
            a.window>=function->register_count || rbc_register_kind(function,a.window)!=XR_RBC_CALL_WINDOW)
            return false;
        const XrRbcCallableType *signature=&module->callable_types[a.index-1];
        if (!signature->error_type || a.count-1!=signature->parameter_count ||
            a.index!=rbc_value_signature(module,code,code->arguments[a.first])) return false;
        for (uint32_t p=0;p<signature->parameter_count;++p)
            if (!rbc_value_callable_argument(module,code,function,code->arguments[a.first+p+1],
                signature->parameters[p].value)) return false;
        bool result = rbc_callable_unit_result(signature) ?
            !a.result : signature->result.kind == XR_RBC_CALLABLE_HOME &&
                rbc_value_exact_home(module, code, a.result, signature->result.type, true);
        return a.result!=a.other && result && rbc_error_home(module,code,a.other,signature->error_type,true) &&
            rbc_checked_receivers(module,function,code,pc,(uint32_t)index,a);
    }
    case XR_RBC_VALUE_CALL: case XR_RBC_VALUE_INVOKE: {
        if (a.index >= module->function_count || a.first > code->argument_count ||
            a.count > code->argument_count - a.first || (a.count && !code->arguments) || a.window >= function->register_count)
            return false;
        for (uint32_t p = 0; p < a.count; ++p) if (!rbc_value_id(code,code->arguments[a.first + p])) return false;
        const XrRbcValueCode *callee = xr_rbc_module_value_code(module,a.index);
        const XrRbcFunction *target=&module->functions[a.index];
        bool invoke=a.operation==XR_RBC_VALUE_INVOKE;
        if (invoke != (callee && callee->error_type!=0) || target->generator_element) return false;
        /* Only a receiving value code places formals by location, including
         * spill parameters; a bare register window holds no spill parameter. */
        if ((target->spill_parameter_count && !callee) ||
            target->parameter_count>function->register_count-a.window-1 ||
            (callee && (callee->parameter_count!=a.count || (a.count && !callee->parameters))) ||
            (!callee && target->parameter_count!=a.count)) return false;
        bool string_reference = false;
        for (uint32_t p=0;p<a.count;++p) {
            uint32_t source=code->arguments[a.first+p];
            const XrLirValueHome *from=rbc_value_home(code,source),*formal=NULL;
            XrRbcValueLocation location={XR_RBC_VALUE_REGISTER,p};
            if (callee) {
                if (!rbc_value_id(callee,callee->parameters[p])) return false;
                formal=rbc_value_home(callee,callee->parameters[p]); location=callee->locations[callee->parameters[p]];
            }
            const XrLirHomeBinding *binding=rbc_value_binding(callee,callee ? callee->parameters[p] : 0);
            if (rbc_value_i64_ref(module,callee,callee ? callee->parameters[p] : 0)) {
                if (binding->parameter != p+1 || (!rbc_value_i64_ref(module,code,source) &&
                    !rbc_value_scalar(code,function,source,XR_RBC_I64_BINDING) &&
                    !rbc_value_scalar(code,function,source,XR_RBC_STATE_REF))) return false;
            } else if (binding && !rbc_value_binding_state_cap(callee,callee->parameters[p])) {
                const XrLirHomeBinding *actual=rbc_value_binding(code,source);
                if (!actual || binding->kind!=XR_LIR_HOME_BINDING_PARAMETER || binding->parameter!=p+1 ||
                    binding->type!=actual->type || !rbc_value_binding_valid(module,code,function,source)) return false;
                XrtValueKind formal_kind = rbc_value_kind(module,callee,callee->parameters[p]);
                if ((formal_kind == XRT_VALUE_ARRAY_BOOL || formal_kind == XRT_VALUE_ARRAY_RUNE) &&
                    (invoke || !rbc_value_binding_valid(module,callee,target,callee->parameters[p]))) return false;
                if (rbc_value_kind(module, callee, callee->parameters[p]) == XRT_VALUE_CLASS &&
                    (invoke || (target->scoped_class_ref && actual->kind != XR_LIR_HOME_BINDING_LOCAL))) return false;
                if (invoke && rbc_value_kind(module, callee, callee->parameters[p]) == XRT_VALUE_STRING) {
                    /* The sealed direct receiver borrows one live slot in its
                     * immediate caller; neither result receiver gets it. */
                    const XrLirHomeBinding *cell = actual->kind == XR_LIR_HOME_BINDING_CELL_BORROW ?
                        rbc_value_binding(code, actual->source) : NULL;
                    if (string_reference || a.result || !target->unit_result ||
                        !xr_rbc_module_code_owner(module) || !cell ||
                        cell->kind != XR_LIR_HOME_BINDING_LOCAL || cell->type != binding->type) return false;
                    string_reference = true;
                }
            } else if (formal && formal->type) {
                if (!rbc_value_formal_accepts(module,callee,callee->parameters[p],code,source) ||
                    formal->parameter!=p+1) return false;
                if (formal->owner_count && (!rbc_value_owner(module,code,source,false) ||
                    !rbc_value_owner(module,callee,callee->parameters[p],false))) return false;
            } else {
                if (from && from->type) return false;
                XrRbcRegisterKind kind=location.kind==XR_RBC_VALUE_REGISTER ? rbc_register_kind(target,location.index) : XR_RBC_BITS;
                if (!rbc_value_scalar(code,function,source,kind)) return false;
            }
        }
        /* A landing callee runs in the result's own slot, which the argument
         * reaches from another local slot of this Frame. */
        uint32_t landing=callee && callee->homes ? callee->homes->landing_parameter : 0;
        if (landing) {
            const XrLirValueHome *argument=landing<=a.count ? rbc_value_home(code,code->arguments[a.first+landing-1]) : NULL;
            const XrLirValueHome *result=rbc_value_home(code,a.result);
            if (invoke || !argument || !result || !code->homes || argument->parameter || result->parameter ||
                argument->owner_count!=1 || result->owner_count!=1 || argument->type!=result->type ||
                argument->first_owner>=code->homes->frame.slot_count || result->first_owner>=code->homes->frame.slot_count)
                return false;
        }
        if (invoke)
            return a.result!=a.other && rbc_register_kind(function,a.window)==XR_RBC_CALL_WINDOW &&
                rbc_error_home(module,code,a.other,callee->error_type,true) &&
                rbc_invoke_result_home(module,function,code,target,callee,a.result) &&
                rbc_checked_receivers(module,function,code,pc,(uint32_t)index,a);
        uint32_t result_type = rbc_result_value_type(callee);
        if (rbc_callable_home_type(xr_rbc_module_value_image(module), result_type))
            return !a.other && rbc_value_exact_home(module, code, a.result, result_type, true);
        if (callee && rbc_value_slice(module,code,a.result))
            return rbc_value_slice_call(module,code,callee,a)!=NULL;
        if (a.other) return false;
        XrtValueKind result_kind = rbc_value_kind(module,code,a.result);
        if (result_kind == XRT_VALUE_ARRAY_RUNE)
            return rbc_invoke_result_home(module,function,code,target,callee,a.result);
        if (result_kind == XRT_VALUE_MAP_STRING_STRING || result_kind == XRT_VALUE_MAP_STRING_BOOL ||
            result_kind == XRT_VALUE_MAP_STRING_F64)
            return rbc_value_map(module,code,a.result,true) && rbc_value_home(code,a.result)->type==result_type;
        if (callee && rbc_value_inline(module,code,a.result,true))
            return result_type==rbc_value_home(code,a.result)->type;
        if (target->aggregate_result_type)
            return callee && rbc_value_pod(module,code,function,a.result,target->aggregate_result_type) &&
                callee->homes->result_type==rbc_value_home(code,a.result)->type;
        return rbc_managed_kind(target->result_kind) ? callee && rbc_value_owner(module,code,a.result,true) &&
            callee->homes->result_type==rbc_value_home(code,a.result)->type :
            target->result_kind==XR_RBC_BITS && (!a.result || rbc_value_scalar(code,function,a.result,XR_RBC_BITS));
    }
    case XR_RBC_VALUE_INVOKE_RESULT: case XR_RBC_VALUE_INVOKE_ERROR: {
        bool failed=a.operation==XR_RBC_VALUE_INVOKE_ERROR;
        if (a.source || a.other || a.index>=code->access_count) return false;
        XrRbcValueAccess origin=code->accesses[a.index];
        if ((origin.operation!=XR_RBC_VALUE_INVOKE && origin.operation!=XR_RBC_VALUE_INVOKE_INDIRECT) ||
            origin.source>1) return false;
        size_t distance=failed ? 3u : 5u+origin.source;
        if (pc<distance || xr_rbc_word_base(function->code[pc-distance])!=(XR_RBC_VALUE_ACCESS | (a.index<<16))) return false;
        return a.result==(failed ? origin.other : origin.result) &&
            rbc_checked_receivers(module,function,code,pc-distance,a.index,origin);
    }
    case XR_RBC_VALUE_RETURN_ERROR:
        return !a.result && !a.other && !a.index && rbc_error_home(module,code,a.source,code->error_type,false);
    case XR_RBC_VALUE_FAIL_REPLACE:
    case XR_RBC_VALUE_PANIC_ERROR: case XR_RBC_VALUE_UNCAUGHT_ERROR: case XR_RBC_VALUE_REPLACED_ERROR: {
        if (a.operation==XR_RBC_VALUE_UNCAUGHT_ERROR) {
            const XrRbcCodeOwner *owner=xr_rbc_module_code_owner(module);
            size_t ordinal = (size_t)(function - module->functions);
            if (!owner || !owner->uncaught_error_roots || ordinal >= owner->function_count ||
                !owner->uncaught_error_roots[ordinal] || code->error_type) return false;
        }
        const XrLirValueHome *home=rbc_value_home(code,a.source);
        const XrtValueImage *image=xr_rbc_module_value_image(module);
        if (a.operation == XR_RBC_VALUE_FAIL_REPLACE ?
            (!function->recovered || !rbc_value_scalar(code, function, a.result, XR_RBC_BITS)) : a.result != 0)
            return false;
        if (!home || !rbc_error_home(module,code,a.source,home->type,false) ||
            !a.other || a.index>=module->literal_count || !module->literals || !image) return false;
        const XrRbcLiteral *metadata=&module->literals[a.index];
        /* The literal names the compiler's nominal error key, its size, and
         * the actual receiving image row. */
        const uint8_t *bytes=(const uint8_t *)metadata->bytes;
        return bytes && metadata->length>=XR_ERROR_METADATA_HEADER_BYTES+12 &&
            xr_error_metadata_u32(bytes)==XR_ERROR_METADATA_VERSION &&
            xr_error_metadata_u32(bytes+4)==XR_ERROR_METADATA_IMAGE_IDS &&
            (xr_error_metadata_u32(bytes+8)==XR_ERROR_METADATA_ENUM ||
                xr_error_metadata_u32(bytes+8)==XR_ERROR_METADATA_UNION) &&
            xr_error_metadata_u32(bytes+XR_ERROR_METADATA_HEADER_BYTES)==a.other &&
            xr_error_metadata_u32(bytes+XR_ERROR_METADATA_HEADER_BYTES+4)==image->types[home->type-1].size &&
            xr_error_metadata_u32(bytes+XR_ERROR_METADATA_HEADER_BYTES+8)==home->type;
    }
    case XR_RBC_VALUE_GUARDED_CLASS_SLOT_READ: {
        const XrLirValueHome *receiver = rbc_class_read_receiver(module, code, a.source);
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        uint32_t slot = receiver ? rbc_immutable_class_field(image, receiver->type, a.index) : 0;
        XrRbcValueAccess cleanup = {.operation=a.count ? XR_RBC_VALUE_CLEANUP_CLASS_READ_RELEASE : XR_RBC_VALUE_CLEANUP_CLASS_BOOL_CLEAR,
            .source=a.source,.index=a.first,.other=a.other};
        return !a.window && a.count <= 1 && function->source_ids && function->source_id_count == function->code_count &&
            function->source_ids[pc] && slot && slot <= image->type_count && image->types[slot - 1].kind == XRT_VALUE_CLASS &&
            image->types[slot - 1].class_storage == XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE &&
            rbc_value_class_release_valid(module, code, cleanup) &&
            rbc_protected_payload(module, code, function, a.result, false);
    }
    case XR_RBC_VALUE_GUARDED_CLASS_SLOT_WRITE: case XR_RBC_VALUE_PROTECTED_I64_CALL: {
        bool guarded = a.operation == XR_RBC_VALUE_GUARDED_CLASS_SLOT_WRITE;
        if (!xr_rbc_module_code_owner(module) || !function->source_ids || function->source_id_count != function->code_count ||
            !function->source_ids[pc] || !a.index || a.index > module->callable_type_count ||
            !module->callable_types || a.index != rbc_value_signature(module, code, a.source) ||
            !rbc_value_scalar(code, function, a.result, XR_RBC_BITS) || !rbc_value_inline(module, code, a.other, false))
            return false;
        const XrLirValueHome *slot = rbc_value_home(code, a.other);
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        const XrRbcCallableType *signature = &module->callable_types[a.index - 1];
        uint32_t type = slot ? slot->type : 0;
        if (guarded) {
            if (!rbc_class_read_receiver(module, code, a.other) || !module->function_callable_parameters ||
                code->parameter_count != 2 || !code->parameters || a.other != code->parameters[0] ||
                a.source != code->parameters[1]) return false;
            XrRbcFunctionCallableParameters formals = module->function_callable_parameters[function - module->functions];
            if (formals.count != 1 || !formals.rows || formals.rows[0].parameter != 1 ||
                formals.rows[0].contract.mode != XR_PARAM_READ || formals.rows[0].contract.escaping ||
                !rbc_value_class_release_valid(module, code, (XrRbcValueAccess){.operation=XR_RBC_VALUE_CLEANUP_CLASS_BOOL_CLEAR,
                    .source=a.other, .index=a.count, .other=a.window})) return false;
            type = rbc_immutable_class_field(image, type, a.first);
        } else if (a.first || a.count || a.window) return false;
        return image && image->types && type && type <= image->type_count &&
            image->types[type - 1].kind == XRT_VALUE_CLASS &&
            image->types[type - 1].class_storage == XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE &&
            !(signature->flags & ~XR_LIR_CALLABLE_NO_SUSPEND) && !signature->error_type &&
            signature->result.kind == XR_RBC_CALLABLE_SCALAR &&
            (signature->result.type == XR_POD_I64 || signature->result.type == XR_POD_BOOL) &&
            signature->parameter_count == 1 && signature->parameters && !signature->parameters[0].escaping &&
            signature->parameters[0].mode == XR_PARAM_REF && signature->parameters[0].value.kind == XR_RBC_CALLABLE_I64_REF &&
            signature->parameters[0].value.type == XR_POD_I64;
    }
    case XR_RBC_VALUE_PROTECTED_SLOT_NEW: case XR_RBC_VALUE_PROTECTED_SLOT_READ: {
        bool create = a.operation == XR_RBC_VALUE_PROTECTED_SLOT_NEW;
        uint32_t storage = create ? a.result : a.source;
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        const XrLirValueHome *slot = rbc_value_home(code, storage);
        uint32_t value = create ? a.source : a.result;
        return xr_rbc_module_code_owner(module) && !a.index && !a.other && !a.first && !a.count && !a.window &&
            rbc_protected_payload(module, code, function, value, create) &&
            rbc_value_inline(module, code, storage, create) && slot && image && image->types &&
            slot->type && slot->type <= image->type_count && image->types[slot->type - 1].kind == XRT_VALUE_CLASS &&
            image->types[slot->type - 1].class_storage == XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE;
    }
    case XR_RBC_VALUE_CLASS_ATOMIC_I64_RMW:
        return rbc_value_class_atomic_rmw_valid(module, code, function, a);
    case XR_RBC_VALUE_CLEANUP_CLASS_BOOL_CLEAR: case XR_RBC_VALUE_CLEANUP_CLASS_READ_RELEASE:
        return rbc_value_class_release_valid(module, code, a);
    case XR_RBC_VALUE_RECORD_NEW: case XR_RBC_VALUE_RECORD_FIELD: case XR_RBC_VALUE_CLASS_NEW: case XR_RBC_VALUE_CLASS_FIELD:
    case XR_RBC_VALUE_CLASS_REFERENCE_CLEAR:
    case XR_RBC_VALUE_CLASS_SCALAR_WRITE: case XR_RBC_VALUE_CLASS_STRING_WRITE:
    case XR_RBC_VALUE_CLASS_ARRAY_SHIFT_I64:
    case XR_RBC_VALUE_CLASS_ARRAY_WRITE: case XR_RBC_VALUE_CLASS_ARRAY_PUSH:
    case XR_RBC_VALUE_CLASS_ARRAY_REPEAT_BYTES: case XR_RBC_VALUE_CLASS_ARRAY_SET:
    case XR_RBC_VALUE_NULLABLE_NONE: case XR_RBC_VALUE_NULLABLE_SOME:
    case XR_RBC_VALUE_NULLABLE_IS_SOME: case XR_RBC_VALUE_NULLABLE_UNWRAP:
    case XR_RBC_VALUE_SUM_TAG: case XR_RBC_VALUE_SUM_GET: case XR_RBC_VALUE_SUM_TAKE:
    case XR_RBC_VALUE_SUM_WIDEN:
        return rbc_value_inline_access_valid(module,code,function,a);
    case XR_RBC_VALUE_SUM_NEW: {
        if (!rbc_value_inline_access_valid(module, code, function, a)) return false;
        uint32_t error = rbc_task_value_error(code, a.result);
        return !error || a.index != XR_XIR_TASK_RESULT_ERROR ||
            (a.count == 1 && rbc_task_value_error(code, code->arguments[a.first]) == error);
    }
    case XR_RBC_VALUE_RETURN: {
        if (a.result || a.other) return false;
        uint32_t result_type = rbc_result_value_type(code);
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        if (rbc_callable_home_type(image, result_type))
            return !a.index && rbc_value_exact_home(module, code, a.source, result_type, false);
        if (rbc_value_slice(module,code,a.source)) return rbc_value_slice_return_valid(module,code,a);
        if (rbc_value_function(module,code,a.source,false) || rbc_value_cell(module,code,a.source,false)) {
            const XrLirHomeEvent *event=rbc_value_event(code,a.index,XR_LIR_OWNERSHIP_RETURN_TRANSFER);
            return event && event->source==a.source && code->homes->result_type==rbc_value_home(code,a.source)->type &&
                (!rbc_value_cell(module,code,a.source,false) || rbc_value_cell_event(module,code,event,a.source)) &&
                (event->transfer_mode==XR_LIR_OWNERSHIP_TRANSFER_COPY || event->transfer_mode==XR_LIR_OWNERSHIP_TRANSFER_MOVE);
        }
        if (a.index) return false;
        if (function->aggregate_result_type)
            return rbc_value_pod(module,code,function,a.source,function->aggregate_result_type) &&
                result_type==rbc_value_home(code,a.source)->type;
        if (rbc_value_inline(module,code,a.source,false))
            return result_type == rbc_value_home(code,a.source)->type;
        if (result_type && image && image->types && result_type <= image->type_count &&
            image->types[result_type - 1].kind == XRT_VALUE_MAP_STRING_STRING)
            return rbc_value_map(module,code,a.source,false) && rbc_value_home(code,a.source)->type==result_type;
        if (result_type && image && image->types && result_type <= image->type_count &&
            image->types[result_type - 1].kind == XRT_VALUE_ARRAY_RUNE)
            return rbc_value_array(module,code,a.source,false) && rbc_value_home(code,a.source)->type==result_type;
        if (rbc_inline_tuple_result(image, result_type)) return false;
        return !a.source || rbc_value_owner(module,code,a.source,false) || rbc_value_scalar(code,function,a.source,XR_RBC_BITS);
    }
    case XR_RBC_VALUE_ARRAY: return rbc_value_array_access_valid(module,code,function,a);
    case XR_RBC_VALUE_MAP: return rbc_value_map_access_valid(module,code,function,a);
    case XR_RBC_VALUE_SET: return rbc_value_set_access_valid(module,code,function,a);
    case XR_RBC_VALUE_MAP_LITERAL: return rbc_value_map_literal_valid(module,code,function,a);
    case XR_RBC_VALUE_DISPLAY: return rbc_value_display_valid(module,code,function,a);
    case XR_RBC_VALUE_BINDING_NEW: case XR_RBC_VALUE_BINDING_READ:
    case XR_RBC_VALUE_BINDING_WRITE: case XR_RBC_VALUE_BINDING_DROP:
        return rbc_value_binding_access_valid(module,code,function,a) &&
            (!a.index || !code->homes->events[a.index-1].forwarding_mode ||
             rbc_value_binding_forwarding_words(module,function,code,(uint32_t)index,pc));
    case XR_RBC_VALUE_EDGE:
        return !a.result && !a.source && !a.other && !a.window && rbc_value_edge_valid(module,code,a);
    default: return false;
    }
}
static bool xr_rbc_value_return_word(const XrRbcModule *module, const XrRbcFunction *function, uint32_t word) {
    const XrRbcValueCode *code = rbc_value_code(module,function);
    if (((word&65535u)!=XR_RBC_VALUE_ACCESS && (word&65535u)!=XR_RBC_OWNER_RETURN) || !code || !code->accesses ||
        (word>>16)>=code->access_count) return false;
    XrRbcValueOperation op=code->accesses[word>>16].operation;
    return op==XR_RBC_VALUE_RETURN || op==XR_RBC_VALUE_RETURN_ERROR || op==XR_RBC_VALUE_PANIC_ERROR ||
        op==XR_RBC_VALUE_UNCAUGHT_ERROR || op==XR_RBC_VALUE_HOST_DIRECTORY_FAIL || op==XR_RBC_VALUE_MANAGED_FAILURE ||
        op==XR_RBC_VALUE_FAIL_RETURN;
}
