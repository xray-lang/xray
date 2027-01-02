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
    const uint8_t *address=rbc_value_bytes(activation,value);
    if (XR_LIKELY(address && activation->places[value].size==row->size)) {
        if (row->size) memcpy(bytes,address,row->size);
        return XRT_MANAGED_OK;
    }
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
    if (activation->places[value].kind!=XR_RBC_PLACE_SCALAR)
        return rbc_value_inline_replace(module,stack,(RbcValueOrigin){activation,value},bytes);
    XrRbcRegister *output=rbc_value_register(stack,activation,value);
    return rbc_state_scalar_load(activation->image->types[type-1].kind,bytes,&output->bits) ?
        XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT;
}
/* Moves a mutable field into the result's home and leaves the field empty. */
static XrtManagedStatus rbc_class_field_take(const XrRbcModule *module, XrRbcStack *stack, RbcValueActivation *activation,
    XrRbcValueAccess access, uint32_t type, XrtManagedHeader *instance, const XrtValuePlan *class_plan) {
    XrtManagedHeader **home = rbc_value_owner_home(activation, access.result), *taken = NULL;
    if (home) {
        xrt_class_field_take(instance, class_plan, access.index, &taken);
        xrt_managed_home_store(home, taken);
        return XRT_MANAGED_OK;
    }
    const XrtValuePlan *plan = NULL;
    RbcValuePayload payload;
    const RbcValueOrigin result = {activation, access.result};
    if (activation->image->types[type - 1].size > activation->snapshot_capacity) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = rbc_value_image_plan(module, stack, type, &plan);
    if (status == XRT_MANAGED_OK) status = rbc_value_payload(module, stack, result, &payload);
    if (status != XRT_MANAGED_OK) return status;
    xrt_class_field_take(instance, class_plan, access.index, activation->snapshots);
    if (rbc_value_home(activation->code, access.result)->value_home)
        return rbc_value_dynamic_replace(module, stack, result, payload.address, activation->snapshots, false);
    status = rbc_value_inline_replace(module, stack, result, activation->snapshots);
    xrt_value_drop(plan, activation->snapshots);
    return status;
}
static XrtManagedStatus rbc_class_field_write(const XrRbcModule *module, XrRbcStack *stack, RbcValueActivation *activation,
    XrRbcValueAccess access, uint32_t type, XrtManagedHeader *instance, const XrtValuePlan *class_plan) {
    const XrtValueImageType *row = &activation->image->types[type - 1];
    XrtManagedStatus status;
    if (access.window) {
        XrtManagedHeader **home = rbc_value_owner_home(activation, access.other);
        if (!home) return XRT_MANAGED_ARGUMENT;
        return xrt_class_field_give(instance, class_plan, access.index, home);
    }
    if (row->kind == XRT_VALUE_STRING) {
        const XrtStringBacking *string = NULL;
        status = rbc_value_string_borrow(activation, access.other, &string);
        return status == XRT_MANAGED_OK ? xrt_class_field_write(instance, class_plan, access.index, &string) : status;
    }
    /* A scalar in a register has no home, so the activation may keep no snapshot room for it. */
    _Alignas(XrMaxAlignment) uint8_t small[2 * sizeof(uint64_t)];
    uint8_t *bytes = row->size <= sizeof(small) && row->alignment <= _Alignof(XrMaxAlignment) ? small : activation->snapshots;
    if (bytes != small && row->size > activation->snapshot_capacity) return XRT_MANAGED_ARGUMENT;
    status = rbc_value_inline_pack(module, stack, activation, access.other, type, bytes);
    return status == XRT_MANAGED_OK ? xrt_class_field_write(instance, class_plan, access.index, bytes) : status;
}
/* Whether the Header leaf at offset may be NULL: it lies inside a Nullable
 * payload of this row, which can be absent, or belongs to a function value,
 * which owns nothing when it captures nothing. Records and tuples are
 * searched through the field holding the offset; any other row holds its
 * leaves unconditionally. */
static bool rbc_value_leaf_optional(const XrtValueImage *image,uint32_t type,size_t offset,uint32_t depth) {
    if (!type || type>image->type_count || depth>=64) return false;
    const XrtValueImageType *row=&image->types[type-1];
    if (row->kind==XRT_VALUE_NULLABLE) return offset>=row->nullable_payload;
    if (row->kind==XRT_VALUE_FUNCTION) return true;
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
 * result's empty row. Owner-free fields stay plain copies. A leaf that may be
 * NULL has nothing to take then; every other leaf must hold the owner it
 * moves. */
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
/* A match reads the tag before it compares it with each arm, so this step asks
 * only where the sum lies. Admission fixed the type and the register. */
static XrtManagedStatus rbc_value_sum_tag(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,const XrRbcValueAccess *access) {
    const XrtValueImageType *type=&activation->image->types[rbc_value_home(activation->code,access->source)->type-1];
    const uint8_t *bytes=rbc_value_bytes(activation,access->source);
    if (XR_UNLIKELY(!bytes)) {
        RbcValuePayload input;
        XrtManagedStatus status=rbc_value_payload(module,stack,rbc_value_origin(activation,access->source),&input);
        if (status!=XRT_MANAGED_OK) return status;
        bytes=input.address;
    }
    if (type->kind!=XRT_VALUE_SUM || type->sum_tag>type->size || type->sum_tag_size>type->size-type->sum_tag)
        return XRT_MANAGED_ARGUMENT;
    const uint32_t tag=type->sum_tag_size ? rbc_value_sum_ordinal(bytes+type->sum_tag,type->sum_tag_size) : 0;
    XrRbcRegister *output=rbc_value_register(stack,activation,access->result);
    if (tag>=type->variant_count || !output) return XRT_MANAGED_ARGUMENT;
    output->bits=tag;
    return XRT_MANAGED_OK;
}
/* Where a field of the sum in VALUE lies. The tag is looked at where the
 * type of the sum does not prove which variant it holds. */
static XrtManagedStatus rbc_value_sum_field(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,uint32_t value,uint32_t index,const void **address) {
    const XrtValueImage *image=activation->image;
    const uint32_t id=rbc_value_home(activation->code,value)->type;
    const XrtValueImageType *type=&image->types[id-1];
    RbcValuePayload input;
    XrtManagedStatus status=rbc_value_payload(module,stack,rbc_value_origin(activation,value),&input);
    if (status!=XRT_MANAGED_OK) return status;
    if (index>=type->field_count || type->first_field>image->slot_count ||
        type->field_count>image->slot_count-type->first_field) return XRT_MANAGED_ARGUMENT;
    const XrtValueImageSlot slot=image->slots[type->first_field+index];
    if (!slot.type || slot.type>image->type_count) return XRT_MANAGED_ARGUMENT;
    const XrtValueImageType *field=&image->types[slot.type-1];
    if (field->kind == XRT_VALUE_RUNE || field->kind == XRT_VALUE_ARRAY_STRING || field->kind == XRT_VALUE_FUNCTION) {
        if (type->sum_tag > input.size || type->sum_tag_size > input.size - type->sum_tag || !image->variants ||
            type->first_variant > image->variant_count ||
            type->variant_count > image->variant_count - type->first_variant) return XRT_MANAGED_ARGUMENT;
        uint32_t tag = rbc_value_sum_ordinal(input.address + type->sum_tag, type->sum_tag_size);
        if (tag >= type->variant_count) return XRT_MANAGED_ARGUMENT;
        XrtValueImageVariant variant = image->variants[type->first_variant + tag];
        if (index < variant.first_field || index - variant.first_field >= variant.field_count) return XRT_MANAGED_ARGUMENT;
    } else if (xrt_value_image_json_scalar(type)) {
        if (input.address[type->sum_tag] != index + XR_XIR_JSON_BOOL_ARM) return XRT_MANAGED_ARGUMENT;
    } else if ((xrt_value_image_scalar_union(image, id - 1) || xrt_value_image_collection_union(image, id - 1) ||
        xrt_value_image_record_union(image, id - 1)) && input.address[type->sum_tag] != index) return XRT_MANAGED_ARGUMENT;
    if (slot.offset>type->size || field->size>type->size-slot.offset) return XRT_MANAGED_ARGUMENT;
    *address=input.address+slot.offset;
    return XRT_MANAGED_OK;
}
/* A live Class authenticates against its already bound execution plans. */
static XrtManagedStatus rbc_value_class_plan(const XrRbcModule *module,XrRbcStack *stack,uint32_t type,
    bool create,XrtBoundClass *binding) {
    if (!create && !stack->layout && !rbc_value_plan_owner(stack)->plans) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status=rbc_value_plan_set(module,stack);
    if (status!=XRT_MANAGED_OK) return status;
    return stack->layout ? xrt_module_layout_class(stack->layout,type,binding) :
        xrt_value_image_class(rbc_value_plan_owner(stack)->plans,type,binding);
}
static XrtManagedStatus rbc_value_class_field(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,uint32_t value,uint32_t index,const void **address) {
    XrtBoundClass binding={0};
    const XrtManagedHeader *instance=NULL;
    XrtManagedStatus status=rbc_value_class_plan(module,stack,rbc_value_home(activation->code,value)->type,false,&binding);
    if (status==XRT_MANAGED_OK) status=rbc_value_header(activation,value,&instance);
    if (status==XRT_MANAGED_OK) *address=xrt_class_field_borrow(instance,binding.plan,index);
    return status;
}
static XrtManagedStatus rbc_value_inline_step(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,XrRbcValueAccess access,uint32_t source) {
    bool class_new=access.operation==XR_RBC_VALUE_CLASS_NEW, class_field=access.operation==XR_RBC_VALUE_CLASS_FIELD;
    bool class_take = access.operation == XR_RBC_VALUE_CLASS_TAKE, class_write = access.operation == XR_RBC_VALUE_CLASS_WRITE;
    bool create=class_new || access.operation==XR_RBC_VALUE_RECORD_NEW ||
        access.operation==XR_RBC_VALUE_SUM_NEW || access.operation==XR_RBC_VALUE_SUM_WIDEN ||
        access.operation==XR_RBC_VALUE_NULLABLE_NONE || access.operation==XR_RBC_VALUE_NULLABLE_SOME;
    if ((class_field || class_take || class_write) && rbc_value_binding(activation->code, access.source))
        return rbc_value_lent_field(module, stack, activation, access);
    const XrLirValueHome *home=rbc_value_home(activation->code,create ? access.result : access.source);
    const XrtValueImageType *type=&activation->image->types[home->type-1];
    if (access.operation>=XR_RBC_VALUE_SUM_NEW && access.operation<=XR_RBC_VALUE_SUM_WIDEN) {
        if (type->kind!=XRT_VALUE_SUM || !activation->image->variants ||
            type->first_variant>activation->image->variant_count ||
            type->variant_count>activation->image->variant_count-type->first_variant)
            return XRT_MANAGED_ARGUMENT;
        if (access.operation==XR_RBC_VALUE_SUM_WIDEN) return rbc_value_sum_widen(module,stack,activation,access,type);
        if (access.operation==XR_RBC_VALUE_SUM_GET || access.operation==XR_RBC_VALUE_SUM_TAKE) {
            const void *stored=NULL;
            XrtManagedStatus status=rbc_value_sum_field(module,stack,activation,access.source,access.index,&stored);
            if (status!=XRT_MANAGED_OK) return status;
            const uint32_t held=activation->image->slots[type->first_field+access.index].type;
            const XrtValueImageType *field=&activation->image->types[held-1];
            const XrLirValueHome *result=rbc_value_home(activation->code,access.result);
            if (access.operation == XR_RBC_VALUE_SUM_TAKE) {
                /* The verifier grants exclusive access to the sum through its
                 * final drop. Move the field without a transient retain. */
                XrtManagedHeader *taken = NULL;
                if (!result || result->borrow_source || result->owner_count != 1 ||
                    field->kind != XRT_VALUE_STRING || field->size != sizeof(taken)) return XRT_MANAGED_ARGUMENT;
                XrtManagedHeader **target = xrt_managed_frame_local_owner(&activation->frame_locations, result->first_owner);
                if (!target) return XRT_MANAGED_ARGUMENT;
                memcpy(&taken, stored, sizeof(taken));
                if (!taken) return XRT_MANAGED_ARGUMENT;
                memset((void *)(uintptr_t)stored, 0, sizeof(taken));
                xrt_managed_home_store(target, taken);
                return XRT_MANAGED_OK;
            }
            if (result && result->borrow_source) {
                /* A borrowed owner field: the address of its bytes, which the
                 * sum keeps owning and in place while the borrow lasts. */
                XrRbcRegister *output=rbc_value_register(stack,activation,access.result);
                if (!output || field->size!=result->size) return XRT_MANAGED_ARGUMENT;
                output->bits=(uint64_t)(uintptr_t)stored;
                return XRT_MANAGED_OK;
            }
            return rbc_value_inline_extract(module,stack,activation,access.result,held,stored);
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
        if (type->dynamic_owners) return rbc_value_sum_publish(module,stack,activation,access,type,variant,snapshot);
        return rbc_value_inline_replace(module,stack,
            (RbcValueOrigin){activation,access.result},snapshot);
    }
    XrtBoundClass binding={0};
    if (class_new || class_field || class_take || class_write) {
        XrtManagedStatus status=rbc_value_class_plan(module,stack,home->type,class_new,&binding);
        if (status!=XRT_MANAGED_OK) return status;
        type=&activation->image->types[type->element-1];
        if (!class_new) {
            const XrtManagedHeader *instance=NULL;
            status=rbc_value_header(activation, access.source, &instance);
            if (status!=XRT_MANAGED_OK) return status;
            const uint32_t field = activation->image->slots[type->first_field + access.index].type;
            if (class_take) return rbc_class_field_take(module, stack, activation, access, field,
                (XrtManagedHeader *)instance, binding.plan);
            if (class_write) return rbc_class_field_write(module, stack, activation, access, field,
                (XrtManagedHeader *)instance, binding.plan);
            const void *stored = xrt_class_field_borrow(instance, binding.plan, access.index);
            XrtManagedHeader **owner = rbc_value_owner_home(activation, access.result);
            if (!owner) return rbc_value_inline_extract(module, stack, activation, access.result, field, stored);
            XrtManagedHeader *value;
            memcpy(&value, stored, sizeof(value));
            if (!xrt_managed_retain(value)) return XRT_MANAGED_REFCOUNT;
            xrt_managed_home_store(owner, value);
            return XRT_MANAGED_OK;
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
    if (!tag) xrt_fatal_null_unwrap(xrt_exec_current(), source);
    return rbc_value_inline_extract(module,stack,activation,access.result,type->nullable_element,input.address+type->nullable_payload);
}

/* A lookup returns a borrowed box. Its activation takes an independent owner before a later pop. */
static XrtManagedStatus rbc_value_task_binding(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access) {
    XrtScheduler *scheduler = xrt_execution_tasks();
    if (access.operation == XR_RBC_VALUE_TASK_LOCAL_POP) return xrt_sched_binding_pop(scheduler);
    const XrtManagedHeader *key = NULL, *box = NULL;
    XrtManagedStatus status = rbc_value_header(activation, access.source, &key);
    if (status != XRT_MANAGED_OK) return status;
    if (access.operation == XR_RBC_VALUE_CONTEXT_SPREAD) {
        int64_t chain = 0;
        return xrt_class_context_chain(key, &chain) ? xrt_sched_binding_spread(scheduler, chain) : XRT_MANAGED_ARGUMENT;
    }
    if (access.operation == XR_RBC_VALUE_TASK_LOCAL_LOOKUP) {
        box = xrt_sched_binding_lookup(scheduler, (XrtManagedHeader *)key);
        return rbc_value_inline_replace(module, stack, (RbcValueOrigin){activation, access.result}, &box);
    }
    status = rbc_value_header(activation, access.other, &box);
    if (status != XRT_MANAGED_OK) return status;
    return xrt_sched_binding_push(scheduler, (XrtManagedHeader *)key, (XrtManagedHeader *)box);
}
