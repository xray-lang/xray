/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_inline_admission.inc.c - Sealed field and Nullable descriptions
 */
static bool rbc_value_inline_operand(const XrRbcModule *module,const XrRbcValueCode *code,
    const XrRbcFunction *function,uint32_t value,uint32_t type,bool destination) {
    const XrtValueImage *image=xr_rbc_module_value_image(module);
    if (!type || !image || !image->types || type>image->type_count) return false;
    const XrtValueImageType *row=&image->types[type-1];
    if (row->kind==XRT_VALUE_JSON_CONTAINER) return false;
    const XrLirValueHome *home=rbc_value_home(code,value);
    if (home && home->type) {
        if (home->type!=type) return false;
        if (rbc_value_owner(module,code,value,destination)) return true;
        return !home->owner_count && rbc_value_location_valid(function,code->locations[value]) &&
            code->locations[value].kind==XR_RBC_VALUE_AGGREGATE;
    }
    return xrt_value_image_type_owner_free(row) && row->size<=8 && row->kind<XRT_VALUE_STRING &&
        rbc_value_scalar(code,function,value,XR_RBC_BITS);
}
static bool rbc_writable_class_scalar(const XrtValueImage *image, const XrtValueImageType *type) {
    return xrt_class_scalar_field_supported(type->kind) || type->kind == XRT_VALUE_MAP_STRING_STRING ||
        (type->kind == XRT_VALUE_MAP_STRING_JSON_SCALAR &&
            xrt_value_image_json_scalar_map_shape(image, (uint32_t)(type - image->types))) ||
        (type->kind == XRT_VALUE_SUM && xrt_value_image_json_scalar_shape(image, (uint32_t)(type - image->types))) ||
        (type->kind == XRT_VALUE_SUM && xrt_value_image_type_owner_free(type) && !type->field_count &&
            !type->sum_tag && type->sum_payload == type->sum_tag_size &&
            xrt_payloadless_sum_layout(type->variant_count, type->sum_tag_size, type->size, type->alignment)) ||
        xrt_value_image_class_optional_enum(image, type) ||
        (type->kind==XRT_VALUE_NULLABLE && xrt_value_image_type_owner_free(type) && type->nullable_element &&
            type->nullable_element<=image->type_count &&
            image->types[type->nullable_element-1].kind==XRT_VALUE_I64);
}
static bool rbc_record_callback_enum(const XrtValueImage *image, uint32_t type) {
    const XrtValueImageType *row = &image->types[type - 1];
    if (row->kind != XRT_VALUE_SUM || !row->dynamic_owners || row->owned_count ||
        !image->variants || row->first_variant > image->variant_count ||
        row->variant_count > image->variant_count - row->first_variant ||
        !image->slots || row->first_field > image->slot_count ||
        row->field_count > image->slot_count - row->first_field) return false;
    bool callback = false;
    uint32_t next = 0;
    for (uint32_t i = 0; i < row->variant_count; ++i) {
        const XrtValueImageVariant *arm = &image->variants[row->first_variant + i];
        if (arm->first_field != next || arm->field_count > row->field_count - next) return false;
        for (uint32_t n = 0; n < arm->field_count; ++n) {
            uint32_t child = image->slots[row->first_field + next++].type;
            if (!child || child >= type) return false;
            const XrtValueImageType *field = &image->types[child - 1];
            if (field->kind != XRT_VALUE_FUNCTION) continue;
            if (arm->field_count != 1 || (field->flags & (XRT_VALUE_SENDABLE | XRT_VALUE_C_ABI)) !=
                XRT_VALUE_SENDABLE) return false;
            callback = true;
        }
    }
    return callback && next == row->field_count;
}
static bool rbc_class_record_array(const XrtValueImage *image, const XrtValueImageType *member) {
    if (member->kind != XRT_VALUE_ARRAY_INLINE || !member->element || member->element > image->type_count) return false;
    const XrtValueImageType *row = &image->types[member->element - 1];
    if (row->kind != XRT_VALUE_RECORD || row->first_field > image->slot_count ||
        row->field_count > image->slot_count - row->first_field || (row->field_count && !image->slots)) return false;
    for (uint32_t i = 0; i < row->field_count; ++i) {
        uint32_t type = image->slots[row->first_field + i].type;
        if (!type || type >= member->element ||
            (!xrt_value_array_sum_field(image->types[type - 1].kind) && !rbc_record_callback_enum(image, type))) return false;
    }
    return true;
}
static bool rbc_class_inline_array(const XrtValueImage *image, const XrtValueImageType *member) {
    if (member->kind != XRT_VALUE_ARRAY_INLINE || !member->element || member->element > image->type_count)
        return false;
    const XrtValueImageType *element = &image->types[member->element - 1];
    return (element->kind == XRT_VALUE_CLASS && !element->class_storage) || rbc_class_record_array(image, member) ||
        (xrt_value_image_recursive_array_pair(image, (uint32_t)(member - image->types)) &&
            xrt_value_image_array_sum_shape(image, member->element - 1)) ||
        (element->kind == XRT_VALUE_ARRAY_STRING && xrt_value_image_nested_array_element(image, member->element - 1));
}

static bool rbc_writable_class_array(XrtValueKind kind) {
    return kind==XRT_VALUE_ARRAY_I64 || kind==XRT_VALUE_ARRAY_U8 ||
        kind==XRT_VALUE_ARRAY_F64 || kind==XRT_VALUE_ARRAY_STRING;
}
static bool rbc_writable_class_string(const XrtValueImage *image, const XrtValueImageType *type) {
    if (!image->owned_offsets) return false;
    if (type->kind==XRT_VALUE_NULLABLE) {
        const size_t payload=offsetof(XrtHostNullableOwner, owner);
        if (!type->nullable_element || type->nullable_element>image->type_count ||
            type->size!=sizeof(XrtHostNullableOwner) || type->alignment!=_Alignof(XrtHostNullableOwner) ||
            type->nullable_tag!=offsetof(XrtHostNullableOwner, present) || type->nullable_payload!=payload ||
            type->owned_count!=1 || type->first_owned>=image->owned_count ||
            image->owned_offsets[type->first_owned]!=payload) return false;
        type=&image->types[type->nullable_element-1];
    }
    return type->kind==XRT_VALUE_STRING && type->size==sizeof(XrtManagedHeader *) &&
        type->alignment==_Alignof(XrtManagedHeader *) && type->owned_count==1 &&
        type->first_owned<image->owned_count && !image->owned_offsets[type->first_owned];
}
static bool rbc_optional_class_field(const XrtValueImage *image, uint32_t id) {
    const XrtValueImageType *member = &image->types[id - 1];
    uint32_t child = member->nullable_element;
    return member->kind == XRT_VALUE_NULLABLE && child && child < id &&
        xrt_value_image_ordinary_class(image, child) && !(image->types[child - 1].flags & XRT_VALUE_TASK_LOCAL_KEY);
}
static bool rbc_class_string_operand(const XrRbcModule *module, const XrRbcValueCode *code,
    uint32_t value, uint32_t type, XrtValueKind kind, bool destination) {
    const XrLirValueHome *home=rbc_value_home(code,value);
    if (!home || home->type!=type) return false;
    if (kind==XRT_VALUE_STRING)
        return destination ? rbc_value_string_destination(module,code,value) :
            rbc_value_string_borrow_operand(module,code,value);
    return destination ? rbc_value_host_nullable_backing(module,code,value,XRT_VALUE_STRING) :
        rbc_value_inline(module,code,value,false);
}
/* SUM_NEW of a value whose owners its tag selects moves each owner operand
 * into its payload, so the operand owns its value in this frame: in its own
 * row, or in owner slots it can give up. */
static bool rbc_value_moved_owner(const XrRbcValueCode *code,uint32_t value) {
    const XrLirValueHome *home=rbc_value_home(code,value);
    const XrtManagedFrameSpec *frame=&code->homes->frame;
    if (!home || home->parameter || home->borrow_source || home->literal_borrow) return false;
    if (home->value_home) return !home->owner_count;
    return home->owner_count && home->first_owner<frame->slot_count &&
        home->owner_count<=frame->slot_count-home->first_owner;
}
/* SUM_GET borrows a field the homes made a borrow: the result holds the
 * field's address in a bits register, names the sum it borrows from and owns
 * nothing. A single-Header field is read through its pointer's address; a
 * value with fields, a Nullable or a sum is read in place at that address. */
static bool rbc_value_field_borrow(const XrRbcModule *module,const XrRbcValueCode *code,const XrRbcFunction *function,
    uint32_t value,uint32_t source,uint32_t type) {
    const XrLirValueHome *home=rbc_value_home(code,value);
    const XrtValueImage *image=xr_rbc_module_value_image(module);
    if (!rbc_value_id(code,value) || !home || !type || type>image->type_count) return false;
    const XrtValueImageType *row=&image->types[type-1];
    if (row->kind==XRT_VALUE_JSON_CONTAINER) return false;
    XrRbcValueLocation location=code->locations[value];
    bool pointer=row->size==sizeof(XrtManagedHeader *) && row->owned_count==1 && !row->dynamic_owners &&
        image->owned_offsets && row->first_owned<image->owned_count && !image->owned_offsets[row->first_owned];
    bool in_place=xrt_value_kind_has_fields(row->kind) || row->kind==XRT_VALUE_NULLABLE || row->kind==XRT_VALUE_SUM;
    return home->type==type && !home->owner_count && !home->value_home && !home->temporary_value_home &&
        home->borrow_source==source && home->size==row->size && (pointer || in_place) &&
        rbc_value_location_valid(function,location) && location.kind==XR_RBC_VALUE_REGISTER &&
        rbc_register_kind(function,location.index)==XR_RBC_BITS;
}
/* The one field slot of a variant that carries exactly one: an error union's
 * member, held at its slot offset within the union's bytes. */
static bool rbc_value_member_slot(const XrtValueImage *image,const XrtValueImageType *type,uint32_t variant,
    XrtValueImageSlot *output) {
    if (type->kind!=XRT_VALUE_SUM || !image->variants || !image->slots || variant>=type->variant_count ||
        type->first_variant>image->variant_count || type->variant_count>image->variant_count-type->first_variant)
        return false;
    XrtValueImageVariant row=image->variants[type->first_variant+variant];
    if (row.field_count!=1 || type->first_field>image->slot_count ||
        row.first_field>=image->slot_count-type->first_field) return false;
    XrtValueImageSlot slot=image->slots[type->first_field+row.first_field];
    if (!slot.type || slot.type>image->type_count || slot.offset>type->size ||
        image->types[slot.type-1].size>type->size-slot.offset) return false;
    *output=slot;
    return true;
}
/* SUM_WIDEN moves a member, or a smaller union's carried member, into the
 * variant its compile-time map names. A result whose owners its tag selects
 * takes the operand's reference, so the operand owns it in this frame. */
static bool rbc_value_widen_valid(const XrRbcModule *module,const XrRbcValueCode *code,
    const XrRbcFunction *function,XrRbcValueAccess a,const XrtValueImageType *type) {
    const XrtValueImage *image=xr_rbc_module_value_image(module);
    XrtValueImageSlot slot;
    if (a.window || xrt_value_image_json_scalar(type) ||
        !type->sum_tag_size || type->sum_tag>type->size || type->sum_tag_size>type->size-type->sum_tag ||
        (!type->dynamic_owners && !xrt_value_image_type_owner_free(type))) return false;
    if (!a.other) {
        if (a.first || a.count || !rbc_value_member_slot(image,type,a.index,&slot) ||
            !rbc_value_inline_operand(module,code,function,a.source,slot.type,false)) return false;
        return !type->dynamic_owners || xrt_value_image_type_owner_free(&image->types[slot.type-1]) ||
            rbc_value_moved_owner(code,a.source);
    }
    if (a.other!=1 || a.index || !rbc_value_inline(module,code,a.source,false)) return false;
    const XrtValueImageType *from=&image->types[rbc_value_home(code,a.source)->type-1];
    if (from->kind!=XRT_VALUE_SUM || xrt_value_image_json_scalar(from) ||
        !from->sum_tag_size || from->sum_tag>from->size ||
        from->sum_tag_size>from->size-from->sum_tag || !a.count || a.count!=from->variant_count ||
        !code->arguments || a.first>code->argument_count || a.count>code->argument_count-a.first) return false;
    for (uint32_t s=0;s<a.count;++s) {
        XrtValueImageSlot member;
        if (!rbc_value_member_slot(image,from,s,&member) ||
            !rbc_value_member_slot(image,type,code->arguments[a.first+s],&slot) || member.type!=slot.type) return false;
    }
    return !type->dynamic_owners || xrt_value_image_type_owner_free(from) || rbc_value_moved_owner(code,a.source);
}
static uint32_t rbc_immutable_class_field(const XrtValueImage *image, uint32_t type, uint32_t index) {
    if (!image || !type || type > image->type_count) return 0;
    const XrtValueImageType *shape = &image->types[type - 1];
    if (shape->kind != XRT_VALUE_CLASS || shape->class_storage || !shape->element || shape->element >= type)
        return 0;
    const XrtValueImageType *row = &image->types[shape->element - 1];
    if (row->kind != XRT_VALUE_RECORD || index >= row->field_count || !image->slots ||
        row->first_field > image->slot_count || row->field_count > image->slot_count - row->first_field) return 0;
    const XrtValueImageSlot *field = &image->slots[row->first_field + index];
    return field->flags & XRT_VALUE_FIELD_MUTABLE ? 0 : field->type;
}

static bool rbc_field_ref_leaf(const XrRbcFunction *body, const XrRbcValueCode *code) {
    if (!body->code || !body->code_count) return false;
    for (size_t pc = 0; pc < body->code_count; ++pc) {
        uint32_t word = body->code[pc];
        XrRbcOp op = xr_rbc_word_op(word);
        if ((op >= XR_RBC_MOV && op <= XR_RBC_JMP) || op == XR_RBC_RET ||
            op == XR_RBC_SPILL || op == XR_RBC_RELOAD || (op >= XR_RBC_FNEG && op <= XR_RBC_LEU) ||
            (op >= XR_RBC_F32_TO_F64 && op <= XR_RBC_F64_TO_F32) || op == XR_RBC_ARITHMETIC_PANIC) continue;
        if ((op != XR_RBC_VALUE_ACCESS && op != XR_RBC_OWNER_RETURN && op != XR_RBC_OWNER_EDGE) || (word >> 16) >= code->access_count || !code->accesses) return false;
        XrRbcValueOperation access = code->accesses[word >> 16].operation;
        if (access == XR_RBC_VALUE_BINDING_READ || access == XR_RBC_VALUE_BINDING_WRITE) {
            if (!code->parameter_count || !code->parameters || code->accesses[word >> 16].source != code->parameters[0])
                return false;
        } else if (access != XR_RBC_VALUE_RETURN && access != XR_RBC_VALUE_EDGE) return false;
    }
    return true;
}

/* A called leaf is checked once, even when many instructions borrow fields
 * into the same function. Receiver/target signatures are still checked per call. */
static XrRbcStatus rbc_field_ref_targets_valid(const XrRbcModule *module) {
    if (!xr_rbc_module_code_owner(module)) return XR_RBC_OK;
    uint8_t *seen = NULL;
    XrRbcStatus status = XR_RBC_OK;
    for (size_t f = 0; f < module->function_count && status == XR_RBC_OK; ++f) {
        const XrRbcValueCode *code = xr_rbc_module_value_code(module, (uint32_t)f);
        if (!code) continue;
        if (code->access_count && !code->accesses) { status = XR_RBC_INVALID; break; }
        for (size_t n = 0; n < code->access_count; ++n) {
            const XrRbcValueAccess *access = &code->accesses[n];
            if (access->operation != XR_RBC_VALUE_CLASS_I64_REF_CALL) continue;
            if (access->index >= module->function_count) { status = XR_RBC_INVALID; break; }
            if (!seen && !(seen = xr_calloc(module->function_count, 1))) { status = XR_RBC_OUT_OF_MEMORY; break; }
            if (seen[access->index]) continue;
            seen[access->index] = 1;
            const XrRbcValueCode *target = xr_rbc_module_value_code(module, access->index);
            if (!target || !rbc_field_ref_leaf(&module->functions[access->index], target)) {
                status = XR_RBC_INVALID;
                break;
            }
        }
    }
    xr_free(seen);
    return status;
}

static bool rbc_class_i64_ref_call_valid(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, XrRbcValueAccess access) {
    if (!xr_rbc_module_code_owner(module) || access.index >= module->function_count ||
        access.other || access.count || access.window || !rbc_value_inline(module, code, access.source, false)) return false;
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    const XrLirValueHome *home = rbc_value_home(code, access.source);
    const XrtValueImageType *class_type = &image->types[home->type - 1];
    if (class_type->kind != XRT_VALUE_CLASS || class_type->class_storage || !class_type->element ||
        class_type->element >= home->type) return false;
    const XrtValueImageType *row = &image->types[class_type->element - 1];
    if (row->kind != XRT_VALUE_RECORD || access.first >= row->field_count || !image->slots ||
        row->first_field > image->slot_count || row->field_count > image->slot_count - row->first_field) return false;
    const XrtValueImageSlot *field = &image->slots[row->first_field + access.first];
    if (!(field->flags & XRT_VALUE_FIELD_MUTABLE) || !field->type || field->type > image->type_count ||
        image->types[field->type - 1].kind != XRT_VALUE_I64) return false;
    const XrRbcFunction *target = &module->functions[access.index];
    const XrRbcValueCode *callee = xr_rbc_module_value_code(module, access.index);
    if (!callee || !callee->homes) return false;
    uint32_t result = callee->homes->result_type;
    if (target->unit_result) {
        if (access.result || !result || result > image->type_count || image->types[result - 1].kind != XRT_VALUE_UNIT)
            return false;
    } else if (result != field->type || !rbc_value_scalar(code, function, access.result, XR_RBC_BITS)) return false;
    return target->result_kind == XR_RBC_BITS && !target->bool_result &&
        !target->aggregate_result_type && !target->generator_element && !target->cleanup_only &&
        !target->capture_count && !target->state_capture && !callee->error_type &&
        callee->parameter_count == 1 && target->parameter_count == 1 &&
        callee->parameters && rbc_value_i64_ref(module, callee, callee->parameters[0]);
}

static const XrLirValueHome *rbc_class_read_receiver(const XrRbcModule *module,
    const XrRbcValueCode *code, uint32_t value) {
    if (!xr_rbc_module_code_owner(module) || !code->parameter_count || !code->parameters ||
        code->parameters[0] != value || !rbc_value_inline(module, code, value, false)) return NULL;
    const XrLirValueHome *home = rbc_value_home(code, value);
    return home->parameter == 1 && home->first_owner == SIZE_MAX ? home : NULL;
}

static bool rbc_value_class_atomic_rmw_valid(const XrRbcModule *module, const XrRbcValueCode *code,
    const XrRbcFunction *function, XrRbcValueAccess access) {
    if (!xr_atomic_i64_lock_free() || access.first > XR_ORDER_SEQ_CST || access.count > 1 || access.window ||
        !rbc_value_scalar(code, function, access.other, XR_RBC_BITS) ||
        !rbc_value_scalar(code, function, access.result, XR_RBC_BITS)) return false;
    const XrLirValueHome *receiver = rbc_class_read_receiver(module, code, access.source);
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    uint32_t field = receiver ? rbc_immutable_class_field(image, receiver->type, access.index) : 0;
    return field && field <= image->type_count && image->types[field - 1].kind == XRT_VALUE_ATOMIC_I64;
}

static bool rbc_value_class_release_valid(const XrRbcModule *module, const XrRbcValueCode *code,
    XrRbcValueAccess access) {
    if (access.result) return false;
    const XrLirValueHome *receiver = rbc_class_read_receiver(module, code, access.source);
    if (!receiver) return false;
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    uint32_t type = access.other ? rbc_immutable_class_field(image, receiver->type, access.other - 1) : receiver->type;
    uint32_t field = rbc_immutable_class_field(image, type, access.index);
    bool counted = access.operation == XR_RBC_VALUE_CLEANUP_CLASS_READ_RELEASE;
    return (!counted || xr_atomic_i64_lock_free()) && field && field <= image->type_count &&
        image->types[field - 1].kind == (counted ? XRT_VALUE_ATOMIC_I64 : XRT_VALUE_ATOMIC_BOOL);
}

/* Weakening a function changes its signature but keeps the same environment.
 * Follow only sealed callable aliases to the formal that grants escape. */
static bool rbc_sum_function_input(const XrRbcModule *module,const XrRbcValueCode *code,
    const XrRbcFunction *function,uint32_t value,uint32_t field) {
    if (!xr_rbc_module_code_owner(module)) return false;
    const XrLirValueHome *home=rbc_value_home(code,value);
    if (!home || home->type!=field) return false;
    for (uint32_t remaining=code->value_count;remaining;--remaining) {
        if (!home || !rbc_value_function(module,code,value,false)) return false;
        if (home->transport==XR_LIR_CALLABLE_TRANSPORT_OWNED) return true;
        if (home->transport!=XR_LIR_CALLABLE_TRANSPORT_BORROW) return false;
        if (home->parameter)
            return home->parameter<=code->parameter_count && code->parameters &&
                code->parameters[home->parameter-1]==value &&
                rbc_callable_parameter_owned(module,function,home->parameter-1);
        value=home->borrow_source;
        home=rbc_value_home(code,value);
    }
    return false;
}

static bool rbc_value_inline_access_valid(const XrRbcModule *module,const XrRbcValueCode *code,
    const XrRbcFunction *function,XrRbcValueAccess a) {
    bool class_new=a.operation==XR_RBC_VALUE_CLASS_NEW, class_field=a.operation==XR_RBC_VALUE_CLASS_FIELD;
    bool class_push=a.operation==XR_RBC_VALUE_CLASS_ARRAY_PUSH, class_write=a.operation==XR_RBC_VALUE_CLASS_ARRAY_WRITE;
    bool class_repeat=a.operation==XR_RBC_VALUE_CLASS_ARRAY_REPEAT_BYTES;
    bool class_set = a.operation == XR_RBC_VALUE_CLASS_ARRAY_SET;
    bool shift = a.operation == XR_RBC_VALUE_CHECKED_CLASS_ARRAY_SHIFT_I64;
    bool clear = a.operation == XR_RBC_VALUE_CLASS_REFERENCE_CLEAR;
    bool scalar_write=a.operation==XR_RBC_VALUE_CLASS_SCALAR_WRITE, string_write=a.operation==XR_RBC_VALUE_CLASS_STRING_WRITE;
    bool sum_new=a.operation==XR_RBC_VALUE_SUM_NEW, sum_tag=a.operation==XR_RBC_VALUE_SUM_TAG;
    bool sum_take=a.operation==XR_RBC_VALUE_SUM_TAKE;
    bool sum_get=a.operation==XR_RBC_VALUE_SUM_GET || sum_take, sum_widen=a.operation==XR_RBC_VALUE_SUM_WIDEN;
    bool create=class_new || a.operation==XR_RBC_VALUE_RECORD_NEW || sum_new || sum_widen ||
        a.operation==XR_RBC_VALUE_NULLABLE_NONE || a.operation==XR_RBC_VALUE_NULLABLE_SOME;
    uint32_t value=create ? a.result : a.source;
    if (!rbc_value_inline(module,code,value,create)) return false;
    const XrLirValueHome *home=rbc_value_home(code,value);
    const XrtValueImage *image=xr_rbc_module_value_image(module);
    const XrtValueImageType *type=&image->types[home->type-1];
    if (sum_new || sum_tag || sum_get || sum_widen) {
        if (type->kind!=XRT_VALUE_SUM || !image->variants ||
            type->first_variant>image->variant_count ||
            type->variant_count>image->variant_count-type->first_variant) return false;
        if (sum_widen) return rbc_value_widen_valid(module,code,function,a,type);
        if (sum_new) {
            if (a.index>=type->variant_count || a.other || a.window) return false;
            const XrtValueImageVariant *variant=&image->variants[type->first_variant+a.index];
            if (variant->field_count!=a.count || a.first>code->argument_count ||
                a.count>code->argument_count-a.first || (a.count && !code->arguments)) return false;
            for (uint32_t p=0;p<a.count;++p) {
                uint32_t at=type->first_field+variant->first_field+p;
                if (at>=image->slot_count) return false;
                uint32_t field = image->slots[at].type;
                uint32_t operand = code->arguments[a.first+p];
                if (!field || field > image->type_count) return false;
                if (image->types[field-1].kind == XRT_VALUE_FUNCTION) {
                    return a.count == 1 && type->dynamic_owners &&
                        (image->types[field-1].flags & (XRT_VALUE_SENDABLE | XRT_VALUE_C_ABI)) == XRT_VALUE_SENDABLE &&
                        rbc_sum_function_input(module,code,function,operand,field);
                }
                if (image->types[field-1].kind == XRT_VALUE_JSON_CONTAINER) {
                    const XrLirValueHome *input = rbc_value_home(code, operand);
                    if (!xrt_value_image_json_scalar_shape(image, home->type-1) ||
                        !input || !input->type || input->type > image->type_count) return false;
                    const XrtValueImageType *container = &image->types[input->type-1];
                    if (container->element != home->type ||
                        (a.index == XR_XIR_JSON_ARRAY_ARM ? container->kind != XRT_VALUE_ARRAY_INLINE :
                        a.index != XR_XIR_JSON_OBJECT_ARM || container->kind != XRT_VALUE_MAP_STRING_JSON_SCALAR))
                        return false;
                    field = input->type;
                }
                if (!rbc_value_inline_operand(module,code,function,operand,field,false)) return false;
                if (type->dynamic_owners && !xrt_value_image_type_owner_free(&image->types[image->slots[at].type-1]) &&
                    !rbc_value_moved_owner(code,code->arguments[a.first+p])) return false;
            }
            return true;
        }
        if (sum_tag) return !a.other && !a.index && rbc_value_scalar(code,function,a.result,XR_RBC_BITS);
        if (a.other || a.index>=type->field_count || type->first_field>image->slot_count ||
            type->field_count>image->slot_count-type->first_field) return false;
        uint32_t field=image->slots[type->first_field+a.index].type;
        const XrLirValueHome *got=rbc_value_home(code,a.result);
        if (field && field <= image->type_count && image->types[field-1].kind == XRT_VALUE_FUNCTION)
            return !sum_take && xr_rbc_module_code_owner(module) && got && got->type == field &&
                got->transport == XR_LIR_CALLABLE_TRANSPORT_OWNED && rbc_value_function(module, code, a.result, true);
        if (field && field <= image->type_count && image->types[field-1].kind == XRT_VALUE_JSON_CONTAINER) {
            if (sum_take || !xrt_value_image_json_scalar_shape(image, home->type-1) ||
                !got || !got->type || got->type > image->type_count) return false;
            const XrtValueImageType *container = &image->types[got->type-1];
            if (container->element != home->type ||
                (a.index == XR_XIR_JSON_ARRAY_ARM - 1 ? container->kind != XRT_VALUE_ARRAY_INLINE :
                a.index != XR_XIR_JSON_OBJECT_ARM - 1 || container->kind != XRT_VALUE_MAP_STRING_JSON_SCALAR))
                return false;
            return rbc_value_field_borrow(module,code,function,a.result,a.source,got->type);
        }
        /* A take empties one String field of a sum in its own value home and
         * hands its reference to the result's owner slot. */
        if (sum_take)
            return home->value_home && type->dynamic_owners && field && field<=image->type_count &&
                image->types[field-1].kind==XRT_VALUE_STRING && got && !got->borrow_source &&
                !got->value_home && got->owner_count==1 &&
                rbc_value_inline_operand(module,code,function,a.result,field,true);
        /* A result the homes made a borrow is read through its address, whether
         * or not the sum's owners depend on its tag. */
        if (got && got->borrow_source)
            return field && field<=image->type_count && rbc_value_field_borrow(module,code,function,a.result,a.source,field);
        if (type->dynamic_owners && field && field<=image->type_count &&
            !xrt_value_image_type_owner_free(&image->types[field-1]))
            return rbc_value_field_borrow(module,code,function,a.result,a.source,field);
        return rbc_value_inline_operand(module,code,function,a.result,field,true);
    }
    if (class_new || class_field || class_push || class_repeat || class_set || class_write || scalar_write || string_write || clear || shift) {
        if (!xr_rbc_module_code_owner(module) || type->kind!=XRT_VALUE_CLASS ||
            (type->class_storage && !(class_field && type->class_storage == XR_NATIVE_DECLARATION_FILE_STAT)) ||
            !type->element || type->element>=home->type) return false;
        type=&image->types[type->element-1];
        if (type->kind!=XRT_VALUE_RECORD) return false;
    }
    if (class_push || class_repeat || class_set || class_write || scalar_write || string_write || clear || shift) {
        if ((!shift && a.result) || (!class_repeat && !class_set && (a.first || a.count)) || a.index>=type->field_count || !image->slots ||
            type->first_field>image->slot_count || type->field_count>image->slot_count-type->first_field) return false;
        const XrtValueImageSlot *field=&image->slots[type->first_field+a.index];
        if (field->flags!=XRT_VALUE_FIELD_MUTABLE || !field->type || field->type>image->type_count) return false;
        const XrtValueImageType *member=&image->types[field->type-1];
        if (clear) return !a.other && !a.window && rbc_optional_class_field(image, field->type) &&
            !(image->types[home->type - 1].flags & XRT_VALUE_TASK_LOCAL_KEY);
        if (scalar_write) return !a.window && rbc_writable_class_scalar(image,member) &&
            rbc_value_inline_operand(module,code,function,a.other,field->type,false);
        if (string_write) return !a.window && rbc_writable_class_string(image,member) &&
            rbc_class_string_operand(module,code,a.other,field->type,member->kind,false);
        bool inline_array = (class_push && rbc_class_inline_array(image, member)) ||
            (class_set && member->element < field->type && rbc_class_record_array(image, member));
        bool replace_class_array = class_write && member->kind == XRT_VALUE_ARRAY_INLINE &&
            member->element && member->element < field->type &&
            (xrt_value_image_ordinary_class(image, member->element) || rbc_class_record_array(image, member));
        if (!inline_array && !replace_class_array && !rbc_writable_class_array(member->kind)) return false;
        if (class_write) return !a.window && rbc_value_inline_operand(module,code,function,a.other,field->type,false);
        if (!a.window || a.window>code->homes->workspace_count || !code->homes->workspaces) return false;
        if (class_repeat) {
            if (member->kind!=XRT_VALUE_ARRAY_U8 || a.count!=1 || a.first>=code->argument_count || !code->arguments)
                return false;
            uint32_t count=code->arguments[a.first];
            if (!rbc_value_scalar(code,function,a.other,XR_RBC_BITS) ||
                !rbc_value_scalar(code,function,count,XR_RBC_BITS)) return false;
        } else if (class_set) {
            if ((!inline_array && member->kind != XRT_VALUE_ARRAY_I64 && member->kind != XRT_VALUE_ARRAY_F64 &&
                member->kind != XRT_VALUE_ARRAY_STRING) ||
                a.count != 1 || !code->arguments ||
                a.first >= code->argument_count ||
                !rbc_value_scalar(code, function, code->arguments[a.first], XR_RBC_BITS)) return false;
            if (inline_array) {
                if (!rbc_value_inline_operand(module, code, function, a.other, member->element, false)) return false;
            } else if (member->kind == XRT_VALUE_ARRAY_STRING) {
                if (!rbc_value_string_borrow_operand(module, code, a.other)) return false;
            } else if (!rbc_value_scalar(code, function, a.other, XR_RBC_BITS)) return false;
        } else if (shift) {
            if (member->kind != XRT_VALUE_ARRAY_I64 || a.other ||
                !rbc_value_optional_scalar(module, code, function, a.result, XRT_VALUE_I64, XR_POD_I64)) return false;
        } else if (inline_array) {
            if (!rbc_value_inline_operand(module, code, function, a.other, member->element, false)) return false;
        } else if (member->kind==XRT_VALUE_ARRAY_STRING) {
            if (!rbc_value_string_borrow_operand(module,code,a.other)) return false;
        } else if (!rbc_value_scalar(code,function,a.other,XR_RBC_BITS)) return false;
        const XrLirHomeWorkspace *workspace=&code->homes->workspaces[a.window-1];
        const XrtManagedFrameSpec *frame=&code->homes->frame;
        return workspace->kind==XR_LIR_HOME_WORKSPACE_CLASS_ARRAY_EDIT && workspace->type==field->type &&
            workspace->value==a.source && workspace->block && workspace->instruction &&
            frame->owned_offsets && workspace->first_owner<frame->slot_count &&
            frame->owned_offsets[workspace->first_owner]==workspace->offset;
    }
    if (class_new || a.operation==XR_RBC_VALUE_RECORD_NEW) {
        if (a.source || a.other || a.window || !xrt_value_kind_has_fields(type->kind) || a.count!=type->field_count ||
            a.first>code->argument_count || a.count>code->argument_count-a.first ||
            (a.count && (!code->arguments || !image->slots)) || type->first_field>image->slot_count ||
            type->field_count>image->slot_count-type->first_field) return false;
        for (uint32_t p=0;p<a.count;++p)
            if (!rbc_value_inline_operand(module,code,function,code->arguments[a.first+p],image->slots[type->first_field+p].type,false)) return false;
        return true;
    }
    if (class_field || a.operation==XR_RBC_VALUE_RECORD_FIELD) {
        if (a.other || !xrt_value_kind_has_fields(type->kind) || a.index>=type->field_count || !image->slots ||
            type->first_field>image->slot_count || type->field_count>image->slot_count-type->first_field) return false;
        const XrtValueImageSlot *field=&image->slots[type->first_field+a.index];
        if (class_field && (field->flags & XRT_VALUE_FIELD_MUTABLE)) {
            if (field->flags!=XRT_VALUE_FIELD_MUTABLE || !field->type || field->type>image->type_count) return false;
            const XrtValueImageType *member=&image->types[field->type-1];
            if (rbc_optional_class_field(image, field->type)) {
                const XrLirValueHome *dst = rbc_value_home(code, a.result);
                return dst && dst->type == field->type && rbc_value_host_nullable_backing(module, code, a.result, XRT_VALUE_CLASS);
            }
            if (rbc_writable_class_string(image,member))
                return rbc_class_string_operand(module,code,a.result,field->type,member->kind,true);
            bool reference = member->kind == XRT_VALUE_CLASS && !member->class_storage &&
                !(member->flags & XRT_VALUE_TASK_LOCAL_KEY);
            if (!reference && !rbc_writable_class_array(member->kind) && !rbc_class_inline_array(image, member) &&
                !rbc_writable_class_scalar(image,member)) return false;
        }
        return rbc_value_inline_operand(module,code,function,a.result,field->type,true);
    }
    if (type->kind!=XRT_VALUE_NULLABLE || !type->nullable_element || type->nullable_element>=home->type ||
        type->nullable_tag>=type->size || type->nullable_payload>type->size) return false;
    if (a.operation==XR_RBC_VALUE_NULLABLE_NONE) return !a.source && !a.other;
    if (a.operation==XR_RBC_VALUE_NULLABLE_SOME)
        return !a.other && rbc_value_inline_operand(module,code,function,a.source,type->nullable_element,false);
    if (a.operation==XR_RBC_VALUE_NULLABLE_IS_SOME)
        return !a.other && rbc_value_scalar(code,function,a.result,XR_RBC_BITS);
    return !a.other && rbc_value_inline_operand(module,code,function,a.result,type->nullable_element,true);
}
