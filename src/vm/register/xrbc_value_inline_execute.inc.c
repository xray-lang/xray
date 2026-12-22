/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_inline_execute.inc.c - Natural values over common stable owner leaves
 */
static XrtManagedStatus rbc_value_inline_pack(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,uint32_t value,uint32_t type,uint8_t *bytes) {
    const XrtValueImageType *row=&activation->image->types[type-1];
    const XrLirValueHome *home=rbc_value_home(activation->code,value);
    if (home && home->type) {
        RbcValuePayload input;
        XrtManagedStatus status=rbc_value_payload(module,stack,rbc_value_origin(activation,value),&input);
        if (status!=XRT_MANAGED_OK) return status;
        if (input.size!=row->size) return XRT_MANAGED_ARGUMENT;
        if (input.lanes) xr_rbc_aggregate_pack(input.packed,input.address,bytes);
        else if (input.size) memcpy(bytes,input.address,input.size);
        return XRT_MANAGED_OK;
    }
    XrRbcRegister *input=rbc_value_register(stack,activation,value);
    return input && rbc_state_scalar_store(row->kind,input->bits,bytes) ? XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT;
}
static XrtManagedStatus rbc_value_inline_extract(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,uint32_t value,uint32_t type,const uint8_t *bytes) {
    const XrLirValueHome *home=rbc_value_home(activation->code,value);
    if (home && home->type) return rbc_value_inline_replace(module,stack,(RbcValueOrigin){activation,value},bytes);
    XrRbcRegister *output=rbc_value_register(stack,activation,value);
    return output && rbc_state_scalar_load(activation->image->types[type-1].kind,bytes,&output->bits) ? XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT;
}
static XrtManagedStatus rbc_class_string_replace(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, uint32_t value, const XrtValueImageType *type,
    const XrtClassFieldAccess *field) {
    if (type->kind==XRT_VALUE_STRING) {
        const XrtStringBacking *incoming=NULL;
        XrtManagedStatus status=rbc_value_string_borrow(activation,value,&incoming);
        return status==XRT_MANAGED_OK ?
            xrt_class_string_field_replace(field,(const XrtManagedHeader *)incoming,1,false) : status;
    }
    RbcValuePayload input;
    XrtManagedStatus status=rbc_value_payload(module,stack,rbc_value_origin(activation,value),&input);
    if (status!=XRT_MANAGED_OK) return status;
    XrtHostNullableOwner incoming;
    if (input.size!=sizeof(incoming) || input.lanes || !input.address) return XRT_MANAGED_ARGUMENT;
    memcpy(&incoming,input.address,sizeof(incoming));
    return xrt_class_string_field_replace(field,incoming.owner,incoming.present,true);
}
/* Whether the Header leaf at offset lies inside a Nullable payload of this
 * row, where an absent value leaves the leaf NULL. Records and tuples are
 * searched through the field holding the offset; any other row holds its
 * leaves unconditionally. */
static bool rbc_value_leaf_optional(const XrtValueImage *image,uint32_t type,size_t offset,uint32_t depth) {
    if (!type || type>image->type_count || depth>=64) return false;
    const XrtValueImageType *row=&image->types[type-1];
    if (row->kind==XRT_VALUE_NULLABLE) return offset>=row->nullable_payload;
    if (!xrt_value_kind_has_fields(row->kind) || !image->slots || row->first_field>image->slot_count ||
        row->field_count>image->slot_count-row->first_field) return false;
    for (uint32_t f=0;f<row->field_count;++f) {
        XrtValueImageSlot slot=image->slots[row->first_field+f];
        if (!slot.type || slot.type>image->type_count) return false;
        if (offset>=slot.offset && offset-slot.offset<image->types[slot.type-1].size)
            return rbc_value_leaf_optional(image,slot.type,offset-slot.offset,depth+1);
    }
    return false;
}
/* A sum whose owners its tag selects takes each owner operand's reference:
 * the operand's own home is emptied, then the payload is published into the
 * result's empty row. Owner-free fields stay plain copies. A leaf inside an
 * absent Optional is NULL and owns nothing to take; every other leaf must
 * hold the owner it moves. */
static XrtManagedStatus rbc_value_operand_take(RbcValueActivation *activation,uint32_t operand) {
    const XrLirValueHome *from=rbc_value_home(activation->code,operand);
    if (!from || from->parameter || !activation->payload) return XRT_MANAGED_ARGUMENT;
    if (from->value_home) {
        memset(activation->payload+from->offset,0,from->size);
        return XRT_MANAGED_OK;
    }
    const XrtValueImage *image=activation->image;
    const XrtValueImageType *row=from->type && from->type<=image->type_count ? &image->types[from->type-1] : NULL;
    for (size_t leaf=0;leaf<from->owner_count;++leaf) {
        if (row && leaf<row->owned_count && image->owned_offsets && from->offset!=SIZE_MAX &&
            row->first_owned<=image->owned_count && row->owned_count<=image->owned_count-row->first_owned) {
            size_t at=image->owned_offsets[row->first_owned+leaf];
            XrtManagedHeader *present=NULL;
            if (at<=row->size && sizeof(present)<=row->size-at &&
                rbc_value_leaf_optional(image,from->type,at,0)) {
                memcpy(&present,activation->payload+from->offset+at,sizeof(present));
                if (!present) continue;
            }
        }
        XrtManagedHeader *moved=NULL;
        XrtManagedStatus status=xrt_managed_slot_take(activation->frame,from->first_owner+leaf,&moved);
        if (status!=XRT_MANAGED_OK) return status;
    }
    return XRT_MANAGED_OK;
}
static XrtManagedStatus rbc_value_sum_store(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,uint32_t result,const XrtValueImageType *type,const uint8_t *snapshot) {
    RbcValuePayload output;
    XrtManagedStatus status=rbc_value_payload(module,stack,(RbcValueOrigin){activation,result},&output);
    if (status!=XRT_MANAGED_OK) return status;
    if (output.size!=type->size) return XRT_MANAGED_ARGUMENT;
    memcpy(output.address,snapshot,type->size);
    return XRT_MANAGED_OK;
}
static XrtManagedStatus rbc_value_sum_publish(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,XrRbcValueAccess access,const XrtValueImageType *type,
    XrtValueImageVariant variant,const uint8_t *snapshot) {
    for (uint32_t p=0;p<access.count;++p) {
        XrtValueImageSlot slot=activation->image->slots[type->first_field+variant.first_field+p];
        if (xrt_value_image_type_owner_free(&activation->image->types[slot.type-1])) continue;
        XrtManagedStatus status=rbc_value_operand_take(activation,activation->code->arguments[access.first+p]);
        if (status!=XRT_MANAGED_OK) return status;
    }
    return rbc_value_sum_store(module,stack,activation,access.result,type,snapshot);
}
/* An error union receives a member in the variant the map names: a member
 * operand packs into that variant's slot, a smaller union's carried member is
 * copied from its own slot. The operand's reference moves with the bytes. */
static XrtManagedStatus rbc_value_sum_widen(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,XrRbcValueAccess access,const XrtValueImageType *type) {
    const XrtValueImage *image=activation->image;
    if (type->size>activation->snapshot_capacity || !type->sum_tag_size || type->sum_tag>type->size ||
        type->sum_tag_size>type->size-type->sum_tag) return XRT_MANAGED_ARGUMENT;
    uint8_t *snapshot=activation->snapshots;
    memset(snapshot,0,type->size);
    uint32_t to=access.index;
    const XrtValueImageType *moved=NULL;
    XrtValueImageSlot slot;
    if (!access.other) {
        if (!rbc_value_member_slot(image,type,to,&slot)) return XRT_MANAGED_ARGUMENT;
        XrtManagedStatus status=rbc_value_inline_pack(module,stack,activation,access.source,slot.type,
            snapshot+slot.offset);
        if (status!=XRT_MANAGED_OK) return status;
        moved=&image->types[slot.type-1];
    } else {
        const XrtValueImageType *from=&image->types[rbc_value_home(activation->code,access.source)->type-1];
        RbcValuePayload input;
        XrtManagedStatus status=rbc_value_payload(module,stack,rbc_value_origin(activation,access.source),&input);
        if (status!=XRT_MANAGED_OK) return status;
        uint32_t tag=0;
        XrtValueImageSlot member;
        if (input.size!=from->size || input.lanes || !from->sum_tag_size || from->sum_tag>from->size ||
            from->sum_tag_size>from->size-from->sum_tag) return XRT_MANAGED_ARGUMENT;
        memcpy(&tag,input.address+from->sum_tag,from->sum_tag_size);
        if (tag>=access.count || !rbc_value_member_slot(image,from,tag,&member)) return XRT_MANAGED_ARGUMENT;
        to=activation->code->arguments[access.first+tag];
        if (!rbc_value_member_slot(image,type,to,&slot) || slot.type!=member.type) return XRT_MANAGED_ARGUMENT;
        memcpy(snapshot+slot.offset,input.address+member.offset,image->types[slot.type-1].size);
        moved=from;
    }
    memcpy(snapshot+type->sum_tag,&to,type->sum_tag_size);
    if (!type->dynamic_owners)
        return rbc_value_inline_replace(module,stack,(RbcValueOrigin){activation,access.result},snapshot);
    if (!xrt_value_image_type_owner_free(moved)) {
        XrtManagedStatus status=rbc_value_operand_take(activation,access.source);
        if (status!=XRT_MANAGED_OK) return status;
    }
    return rbc_value_sum_store(module,stack,activation,access.result,type,snapshot);
}
static XrtManagedStatus rbc_value_inline_step(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,XrRbcValueAccess access,uint32_t source) {
    bool class_new=access.operation==XR_RBC_VALUE_CLASS_NEW, class_field=access.operation==XR_RBC_VALUE_CLASS_FIELD;
    bool class_push=access.operation==XR_RBC_VALUE_CLASS_ARRAY_PUSH, class_write=access.operation==XR_RBC_VALUE_CLASS_ARRAY_WRITE;
    bool class_repeat=access.operation==XR_RBC_VALUE_CLASS_ARRAY_REPEAT_BYTES;
    bool class_set = access.operation == XR_RBC_VALUE_CLASS_ARRAY_SET;
    bool shift = access.operation == XR_RBC_VALUE_CLASS_ARRAY_SHIFT_I64;
    bool scalar_write=access.operation==XR_RBC_VALUE_CLASS_SCALAR_WRITE;
    bool clear = access.operation == XR_RBC_VALUE_CLASS_REFERENCE_CLEAR;
    bool string_write=access.operation==XR_RBC_VALUE_CLASS_STRING_WRITE;
    bool create=class_new || access.operation==XR_RBC_VALUE_RECORD_NEW ||
        access.operation==XR_RBC_VALUE_SUM_NEW || access.operation==XR_RBC_VALUE_SUM_WIDEN ||
        access.operation==XR_RBC_VALUE_NULLABLE_NONE || access.operation==XR_RBC_VALUE_NULLABLE_SOME;
    const XrLirValueHome *home=rbc_value_home(activation->code,create ? access.result : access.source);
    const XrtValueImageType *type=&activation->image->types[home->type-1];
    if (access.operation>=XR_RBC_VALUE_SUM_NEW && access.operation<=XR_RBC_VALUE_SUM_WIDEN) {
        if (type->kind!=XRT_VALUE_SUM || !activation->image->variants ||
            type->first_variant>activation->image->variant_count ||
            type->variant_count>activation->image->variant_count-type->first_variant)
            return XRT_MANAGED_ARGUMENT;
        if (access.operation==XR_RBC_VALUE_SUM_WIDEN) return rbc_value_sum_widen(module,stack,activation,access,type);
        if (access.operation==XR_RBC_VALUE_SUM_TAG) {
            RbcValuePayload input;
            XrtManagedStatus status=rbc_value_payload(module,stack,
                rbc_value_origin(activation,access.source),&input);
            if (status!=XRT_MANAGED_OK) return status;
            uint32_t tag=0;
            if (type->sum_tag_size) {
                if (type->sum_tag>type->size || type->sum_tag_size>type->size-type->sum_tag)
                    return XRT_MANAGED_ARGUMENT;
                memcpy(&tag,input.address+type->sum_tag,type->sum_tag_size);
            }
            if (tag>=type->variant_count) return XRT_MANAGED_ARGUMENT;
            XrRbcRegister *output=rbc_value_register(stack,activation,access.result);
            if (!output) return XRT_MANAGED_ARGUMENT;
            output->bits=tag;
            return XRT_MANAGED_OK;
        }
        if (access.operation==XR_RBC_VALUE_SUM_GET || access.operation==XR_RBC_VALUE_SUM_TAKE) {
            RbcValuePayload input;
            XrtManagedStatus status=rbc_value_payload(module,stack,
                rbc_value_origin(activation,access.source),&input);
            if (status!=XRT_MANAGED_OK) return status;
            if (access.index>=type->field_count ||
                type->first_field>activation->image->slot_count ||
                type->field_count>activation->image->slot_count-type->first_field)
                return XRT_MANAGED_ARGUMENT;
            XrtValueImageSlot slot=activation->image->slots[type->first_field+access.index];
            if (!slot.type || slot.type>activation->image->type_count) return XRT_MANAGED_ARGUMENT;
            const XrtValueImageType *field=&activation->image->types[slot.type-1];
            if (field->kind == XRT_VALUE_RUNE || field->kind == XRT_VALUE_ARRAY_STRING || field->kind == XRT_VALUE_FUNCTION) {
                const XrtValueImage *image = activation->image;
                if (!input.address || type->sum_tag > input.size || type->sum_tag_size > input.size - type->sum_tag ||
                    !image->variants || type->first_variant > image->variant_count ||
                    type->variant_count > image->variant_count - type->first_variant)
                    return XRT_MANAGED_ARGUMENT;
                uint32_t tag = rbc_value_sum_ordinal(input.address + type->sum_tag, type->sum_tag_size);
                if (tag >= type->variant_count) return XRT_MANAGED_ARGUMENT;
                XrtValueImageVariant variant = image->variants[type->first_variant + tag];
                if (access.index < variant.first_field ||
                    access.index - variant.first_field >= variant.field_count) return XRT_MANAGED_ARGUMENT;
            } else if (xrt_value_image_json_scalar(type)) {
                if (input.address[type->sum_tag] != access.index + XR_XIR_JSON_BOOL_ARM)
                    return XRT_MANAGED_ARGUMENT;
            } else if (xrt_value_image_scalar_union(activation->image, home->type - 1) ||
                xrt_value_image_collection_union(activation->image, home->type - 1) ||
                xrt_value_image_record_union(activation->image, home->type - 1)) {
                if (input.address[type->sum_tag] != access.index)
                    return XRT_MANAGED_ARGUMENT;
            }
            size_t field_size=field->size;
            if (slot.offset>type->size || field_size>type->size-slot.offset)
                return XRT_MANAGED_ARGUMENT;
            const XrLirValueHome *result=rbc_value_home(activation->code,access.result);
            if (access.operation == XR_RBC_VALUE_SUM_TAKE) {
                /* The verifier grants exclusive access to the sum through its
                 * final drop. Move the field without a transient retain. */
                XrtManagedHeader *taken = NULL;
                if (!result || result->borrow_source || result->owner_count != 1 ||
                    field->kind != XRT_VALUE_STRING || field_size != sizeof(taken) || !input.address ||
                    slot.offset > input.size || field_size > input.size - slot.offset) return XRT_MANAGED_ARGUMENT;
                XrtManagedHeader **target = xrt_managed_frame_local_owner(&activation->frame_locations, result->first_owner);
                if (!target) return XRT_MANAGED_ARGUMENT;
                memcpy(&taken, input.address + slot.offset, sizeof(taken));
                if (!taken) return XRT_MANAGED_ARGUMENT;
                memset(input.address + slot.offset, 0, sizeof(taken));
                xrt_managed_home_store(target, taken);
                return XRT_MANAGED_OK;
            }
            if (result && result->borrow_source) {
                /* A borrowed owner field: the address of its bytes, which the
                 * sum keeps owning and in place while the borrow lasts. */
                XrRbcRegister *output=rbc_value_register(stack,activation,access.result);
                if (!output || field_size!=result->size) return XRT_MANAGED_ARGUMENT;
                output->bits=(uint64_t)(uintptr_t)(input.address+slot.offset);
                return XRT_MANAGED_OK;
            }
            return rbc_value_inline_extract(module,stack,activation,access.result,slot.type,
                input.address+slot.offset);
        }
        if (access.index>=type->variant_count) return XRT_MANAGED_ARGUMENT;
        XrtValueImageVariant variant=activation->image->variants[type->first_variant+access.index];
        if (variant.field_count!=access.count || type->size>activation->snapshot_capacity)
            return XRT_MANAGED_ARGUMENT;
        uint8_t *snapshot=activation->snapshots;
        memset(snapshot,0,type->size);
        if (type->sum_tag_size) {
            uint32_t tag=access.index;
            if (type->sum_tag>type->size || type->sum_tag_size>type->size-type->sum_tag)
                return XRT_MANAGED_ARGUMENT;
            memcpy(snapshot+type->sum_tag,&tag,type->sum_tag_size);
        }
        for (uint32_t p=0;p<access.count;++p) {
            uint32_t at=type->first_field+variant.first_field+p;
            if (at>=activation->image->slot_count) return XRT_MANAGED_ARGUMENT;
            XrtValueImageSlot slot=activation->image->slots[at];
            if (!slot.type || slot.type > activation->image->type_count || slot.offset > type->size ||
                type->size - slot.offset < activation->image->types[slot.type - 1].size)
                return XRT_MANAGED_ARGUMENT;
            uint32_t value = activation->code->arguments[access.first + p];
            if (activation->image->types[slot.type - 1].kind == XRT_VALUE_RUNE) {
                XrRbcRegister *input = rbc_value_register(stack, activation, value);
                if (!input) return XRT_MANAGED_ARGUMENT;
                xrt_native_rune_validate(xrt_exec_current(), input->bits, source);
            }
            XrtManagedStatus status=rbc_value_inline_pack(module,stack,activation,
                value,slot.type,snapshot+slot.offset);
            if (status!=XRT_MANAGED_OK) return status;
        }
        if (access.count == 1) {
            XrtValueImageSlot slot=activation->image->slots[type->first_field+variant.first_field];
            if (activation->image->types[slot.type-1].kind == XRT_VALUE_FUNCTION) {
                XrtFunction value;
                if (slot.offset > type->size || sizeof(value) > type->size - slot.offset) return XRT_MANAGED_ARGUMENT;
                memcpy(&value,snapshot+slot.offset,sizeof(value));
                if (!value.owner) return XRT_MANAGED_ARGUMENT;
                return rbc_value_inline_replace(module,stack,(RbcValueOrigin){activation,access.result},snapshot);
            }
        }
        if (type->dynamic_owners) return rbc_value_sum_publish(module,stack,activation,access,type,variant,snapshot);
        return rbc_value_inline_replace(module,stack,
            (RbcValueOrigin){activation,access.result},snapshot);
    }
    XrtBoundClass binding={0};
    if (class_new || class_field || class_push || class_repeat || class_set || class_write || scalar_write || string_write || clear || shift) {
        /* A live Class authenticates against its already bound execution plans. */
        if (!class_new && !stack->layout && !rbc_value_plan_owner(stack)->plans) return XRT_MANAGED_ARGUMENT;
        XrtManagedStatus status=rbc_value_plan_set(module,stack);
        if (status==XRT_MANAGED_OK) status=stack->layout ? xrt_module_layout_class(stack->layout,home->type,&binding) :
            xrt_value_image_class(rbc_value_plan_owner(stack)->plans,home->type,&binding);
        if (status!=XRT_MANAGED_OK) return status;
        type=&activation->image->types[type->element-1];
        if (!class_new) {
            const XrtManagedHeader *instance=NULL;
            status=rbc_value_borrow_header(rbc_value_origin(activation,access.source),home,&instance);
            if (status!=XRT_MANAGED_OK) return status;
            const XrtClassFieldAccess field_access={(XrtManagedHeader *)instance,binding.plan,access.index};
            if (clear) return xrt_class_reference_field_clear(&field_access);
            if (shift) {
                const XrLirValueHome *result = rbc_value_home(activation->code, access.result);
                const XrtValueImageType *option = &activation->image->types[result->type - 1];
                RbcValuePayload output;
                status = rbc_value_payload(module, stack, (RbcValueOrigin){activation, access.result}, &output);
                if (status != XRT_MANAGED_OK) return status;
                if (!output.address || output.lanes || output.size != option->size ||
                    option->nullable_tag >= output.size || option->nullable_payload > output.size ||
                    sizeof(int64_t) > output.size - option->nullable_payload) return XRT_MANAGED_ARGUMENT;
                const XrtBackingTypes *types = NULL;
                status = xrt_native_values_backings(xrt_value_root_current(source), &types);
                if (status != XRT_MANAGED_OK) return status;
                XrtArrayI64Shift taken = {0};
                status = xrt_class_array_field_shift_i64(&field_access, types, &taken);
                if (status != XRT_MANAGED_OK) return status;
                memset(output.address, 0, output.size);
                output.address[option->nullable_tag] = taken.present;
                memcpy(output.address + option->nullable_payload, &taken.value, sizeof(taken.value));
                return XRT_MANAGED_OK;
            }
            if (class_push || class_repeat || class_set) {
                XrtValueImageSlot field=activation->image->slots[type->first_field+access.index];
                const XrtValueImageType *member = &activation->image->types[field.type - 1];
                const XrRbcRegister *index = class_set ? rbc_value_register(stack, activation,
                    activation->code->arguments[access.first]) : NULL;
                if (class_set && !index) return XRT_MANAGED_ARGUMENT;
                if ((class_push || class_set) && member->kind == XRT_VALUE_ARRAY_INLINE) {
                    const XrtValueImageType *element = &activation->image->types[member->element - 1];
                    if (element->size > activation->snapshot_capacity) return XRT_MANAGED_ARGUMENT;
                    status = rbc_value_inline_pack(module, stack, activation, access.other,
                        member->element, activation->snapshots);
                    if (status!=XRT_MANAGED_OK) return status;
                    XrtBoundInlineArray array={0};
                    status=stack->layout ? xrt_module_layout_inline_array(stack->layout,field.type,&array) :
                        xrt_value_image_inline_array(rbc_value_plan_owner(stack)->plans,field.type,&array);
                    if (status != XRT_MANAGED_OK) return status;
                    if (class_set) {
                        int64_t at = xr_rbc_signed(index->bits);
                        status = xrt_class_array_field_set_record(&field_access, array, at, activation->snapshots);
                        if (status == XRT_MANAGED_BOUNDS) xrt_fatal_class_index(&field_access, source, at);
                        return status;
                    }
                    return xrt_class_array_field_push_row(&field_access,
                        array,activation->snapshots);
                }
                const XrtBackingTypes *types=NULL;
                status=xrt_native_values_backings(xrt_value_root_current(source),&types);
                if (status!=XRT_MANAGED_OK) return status;
                if (class_repeat) {
                    XrRbcRegister *distance=rbc_value_register(stack,activation,access.other);
                    XrRbcRegister *count=rbc_value_register(stack,activation,activation->code->arguments[access.first]);
                    if (!distance || !count) return XRT_MANAGED_ARGUMENT;
                    int64_t distance_bits, count_bits;
                    memcpy(&distance_bits,&distance->bits,sizeof(distance_bits));
                    memcpy(&count_bits,&count->bits,sizeof(count_bits));
                    status = xrt_class_array_field_repeat_bytes(&field_access, types, distance_bits, count_bits);
                    xrt_fatal_byte_repeat(status, source);
                    return status;
                }
                const XrLirValueHome *input = rbc_value_home(activation->code, access.other);
                if (class_push && member->kind == XRT_VALUE_ARRAY_U8 && input && input->type) {
                    const XrtManagedHeader *bytes = NULL;
                    status = rbc_value_array_borrow(stack, activation, access.other, &bytes);
                    return status == XRT_MANAGED_OK ?
                        xrt_class_array_field_append_bytes(&field_access, types, bytes) : status;
                }
                if (member->kind==XRT_VALUE_ARRAY_STRING) {
                    const XrtStringBacking *item=NULL;
                    status=rbc_value_string_borrow(activation,access.other,&item);
                    if (status != XRT_MANAGED_OK) return status;
                    if (!class_set) return xrt_class_array_field_push_string(&field_access, types, item);
                    status = xrt_class_array_field_set_string(&field_access, types, xr_rbc_signed(index->bits), item);
                } else {
                    XrRbcRegister *item=rbc_value_register(stack,activation,access.other);
                    if (!item) return XRT_MANAGED_ARGUMENT;
                    if (member->kind == XRT_VALUE_ARRAY_F64) {
                        double value;
                        memcpy(&value, &item->bits, sizeof(value));
                        if (!class_set) return xrt_class_array_field_push_f64(&field_access, types, value);
                        status = xrt_class_array_field_set_f64(&field_access, types, xr_rbc_signed(index->bits), value);
                    } else {
                        int64_t value = xr_rbc_signed(item->bits);
                        if (!class_set) return xrt_class_array_field_push(&field_access, types, value);
                        status = xrt_class_array_field_set_i64(&field_access, types, xr_rbc_signed(index->bits), value);
                    }
                }
                if (status == XRT_MANAGED_BOUNDS)
                    xrt_fatal_class_index(&field_access, source, xr_rbc_signed(index->bits));
                return status;
            }
            if (class_write) {
                const XrLirValueHome *incoming_home=rbc_value_home(activation->code,access.other);
                const XrtManagedHeader *incoming=NULL;
                status=rbc_value_borrow_header(rbc_value_origin(activation,access.other),incoming_home,&incoming);
                return status==XRT_MANAGED_OK ? xrt_class_array_field_replace(&field_access,incoming) : status;
            }
            XrtValueImageSlot slot=activation->image->slots[type->first_field+access.index];
            const XrtValueImageType *field_type=&activation->image->types[slot.type-1];
            if (string_write)
                return rbc_class_string_replace(module,stack,activation,access.other,field_type,&field_access);
            if (scalar_write) {
                if (xrt_value_image_class_optional_enum(activation->image, field_type)) {
                    RbcValuePayload input;
                    status = rbc_value_payload(module, stack, rbc_value_origin(activation, access.other), &input);
                    if (status != XRT_MANAGED_OK) return status;
                    if (input.lanes || input.size != field_type->size) return XRT_MANAGED_ARGUMENT;
                    return xrt_class_scalar_field_write(field_access.instance, binding.plan, access.index,
                        input.address, input.size);
                }
                uint8_t bytes[2 * sizeof(uint64_t)];
                if (field_type->size>sizeof(bytes)) return XRT_MANAGED_ARGUMENT;
                status=rbc_value_inline_pack(module,stack,activation,access.other,slot.type,bytes);
                return status==XRT_MANAGED_OK ? xrt_class_scalar_field_write(field_access.instance,
                    binding.plan,access.index,bytes,field_type->size) : status;
            }
            if ((slot.flags & XRT_VALUE_FIELD_MUTABLE) && !rbc_writable_class_scalar(activation->image,field_type)) {
                const XrLirValueHome *destination=rbc_value_home(activation->code,access.result);
                XrtManagedHeader *made=NULL;
                if (rbc_optional_class_field(activation->image, slot.type)) {
                    status=xrt_class_optional_reference_copy(&field_access,&made);
                    return rbc_value_store_nullable(activation,destination,status,made);
                }
                if (rbc_writable_class_string(activation->image,field_type)) {
                    if (field_type->kind!=XRT_VALUE_NULLABLE) {
                        status=xrt_class_string_field_copy(&field_access,NULL,&made);
                        return rbc_value_store_owner(activation,destination->first_owner,status,made);
                    }
                    uint8_t present=0;
                    status=xrt_class_string_field_copy(&field_access,&present,&made);
                    RbcValuePayload result={0};
                    if (status==XRT_MANAGED_OK)
                        status=rbc_value_payload(module,stack,rbc_value_origin(activation,access.result),&result);
                    XrtManagedHeader **owner=status==XRT_MANAGED_OK ?
                        xrt_managed_frame_local_owner(&activation->frame_locations,destination->first_owner) : NULL;
                    if (status==XRT_MANAGED_OK && (!owner || (uint8_t *)owner!=result.address+field_type->nullable_payload))
                        status=XRT_MANAGED_ARGUMENT;
                    if (status!=XRT_MANAGED_OK) {
                        xrt_managed_drop(made);
                        return status;
                    }
                    result.address[field_type->nullable_tag]=present;
                    xrt_managed_home_replace(owner,made);
                    return XRT_MANAGED_OK;
                }
                if (field_type->kind == XRT_VALUE_CLASS) {
                    status = xrt_class_reference_field_copy(&field_access, &made);
                } else {
                    if (!rbc_writable_class_array(field_type->kind) &&
                        !rbc_class_inline_array(activation->image, field_type)) return XRT_MANAGED_ARGUMENT;
                    status = xrt_class_array_field_copy(&field_access, &made);
                }
                return rbc_value_store_owner(activation,destination->first_owner,status,made);
            }
            const XrtValuePlan *field_plan=NULL; const void *field=NULL;
            status=xrt_class_field_borrow(instance,binding.plan,access.index,&field_plan,&field);
            if (status!=XRT_MANAGED_OK) return status;
            return rbc_value_inline_extract(module,stack,activation,access.result,slot.type,field);
        }
    }
    if (access.operation==XR_RBC_VALUE_NULLABLE_NONE)
        return rbc_value_inline_replace(module,stack,(RbcValueOrigin){activation,access.result},NULL);
    if (create) {
        if (type->size>activation->snapshot_capacity) return XRT_MANAGED_ARGUMENT;
        uint8_t *snapshot=activation->snapshots; memset(snapshot,0,type->size);
        if (class_new || access.operation==XR_RBC_VALUE_RECORD_NEW) {
            for (uint32_t p=0;p<access.count;++p) {
                XrtValueImageSlot field=activation->image->slots[type->first_field+p];
                XrtManagedStatus status=rbc_value_inline_pack(module,stack,activation,
                    activation->code->arguments[access.first+p],field.type,snapshot+field.offset);
                if (status!=XRT_MANAGED_OK) return status;
            }
        } else {
            XrtManagedStatus status=rbc_value_inline_pack(module,stack,activation,access.source,
                type->nullable_element,snapshot+type->nullable_payload);
            if (status!=XRT_MANAGED_OK) return status;
            snapshot[type->nullable_tag]=1;
        }
        if (class_new) {
            XrtManagedHeader *instance=NULL;
            XrtManagedStatus status=xrt_class_create(binding.ops,snapshot,&instance);
            return rbc_value_store_owner(activation,home->first_owner,status,instance);
        }
        /* The snapshot only borrows bytes. The shared transaction acquires its
         * owners in the actual Root staging slots before publishing anything. */
        return rbc_value_inline_replace(module,stack,(RbcValueOrigin){activation,access.result},snapshot);
    }
    RbcValuePayload input;
    XrtManagedStatus status=rbc_value_payload(module,stack,rbc_value_origin(activation,access.source),&input);
    if (status!=XRT_MANAGED_OK) return status;
    if (access.operation==XR_RBC_VALUE_RECORD_FIELD) {
        XrtValueImageSlot field=activation->image->slots[type->first_field+access.index];
        return rbc_value_inline_extract(module,stack,activation,access.result,field.type,input.address+field.offset);
    }
    uint8_t tag=input.address[type->nullable_tag];
    if (tag>1) return XRT_MANAGED_ARGUMENT;
    if (access.operation==XR_RBC_VALUE_NULLABLE_IS_SOME) {
        XrRbcRegister *output=rbc_value_register(stack,activation,access.result);
        if (!output) return XRT_MANAGED_ARGUMENT;
        output->bits=tag; return XRT_MANAGED_OK;
    }
    if (access.operation == XR_RBC_VALUE_CHECKED_NULLABLE_I64_UNWRAP) {
        const XrRbcFrame *frame = &stack->frames[activation->depth - 1];
        stack->slots[frame->base + access.window].bits = !tag;
        if (!tag) return XRT_MANAGED_OK;
    } else if (!tag) {
        xrt_fatal_null_unwrap(xrt_exec_current(), source);
    }
    return rbc_value_inline_extract(module,stack,activation,access.result,type->nullable_element,input.address+type->nullable_payload);
}

/* A lookup returns a borrowed box. Its activation takes an independent owner before a later pop. */
static XrtManagedStatus rbc_value_task_binding(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access) {
    XrtScheduler *scheduler = xrt_execution_tasks();
    if (access.operation == XR_RBC_VALUE_TASK_LOCAL_POP) return xrt_sched_binding_pop(scheduler);
    const XrtManagedHeader *key = NULL, *box = NULL;
    XrtManagedStatus status = rbc_value_borrow_header(rbc_value_origin(activation, access.source),
        rbc_value_home(activation->code, access.source), &key);
    if (status != XRT_MANAGED_OK) return status;
    if (!key) return XRT_MANAGED_ARGUMENT;
    if (access.operation == XR_RBC_VALUE_CONTEXT_SPREAD) {
        int64_t chain = 0;
        return xrt_class_context_chain(key, &chain) ? xrt_sched_binding_spread(scheduler, chain) : XRT_MANAGED_ARGUMENT;
    }
    if (access.operation == XR_RBC_VALUE_TASK_LOCAL_LOOKUP) {
        box = xrt_sched_binding_lookup(scheduler, (XrtManagedHeader *)key);
        return rbc_value_inline_replace(module, stack, (RbcValueOrigin){activation, access.result}, &box);
    }
    status = rbc_value_borrow_header(rbc_value_origin(activation, access.other),
        rbc_value_home(activation->code, access.other), &box);
    if (status != XRT_MANAGED_OK) return status;
    return xrt_sched_binding_push(scheduler, (XrtManagedHeader *)key, (XrtManagedHeader *)box);
}
