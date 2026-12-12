/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_state.inc.c - Copying state layouts and immutable capability queries
 *
 * KEY CONCEPT:
 *   Layout storage is committed only after all input arrays are copied.
 *   Reference shapes belong to SSA values inside the same module owner.
 */
/* Reading a State slot must copy the selected arm into a new value home.
 * Each populated field here owns exactly one ordinary class reference. */
XR_FUNC bool xr_lir_state_owned_sum(const XrLirModule *m, XrLirType type) {
    if (xr_lir_recursive_array_sum_type(m, type)) return true;
    const XrLirTypeData *row = xr_lir_internal_constructed_data(m, type);
    if (!row || row->shape.kind != XR_LIR_TYPE_SUM || row->record.flags || row->record.name ||
        !row->layout.managed || !row->variant_count || !row->fields) return false;
    XrLirSumVariant last = row->variants[row->variant_count - 1];
    for (uint32_t i = 0; i < last.field_begin + last.field_count; ++i) {
        XrLirType field = row->fields[i].type;
        if (!xr_lir_class_payload(m, field, NULL) || xr_lir_class_storage(m, field)) return false;
    }
    return true;
}

XR_FUNC bool xr_lir_internal_state_byte_sender_array(const XrLirModule *m, XrLirType element, bool mutable) {
    XrLirRecordIdentity identity;
    const XrLirRecordField *fields = NULL;
    uint32_t count = 0;
    if (!mutable || xr_lir_record_identity(m, element, &identity) != XR_LIR_OK || !identity.name_length ||
        xr_lir_aggregate_fields(m, element, &fields, &count) != XR_LIR_OK) return false;
    bool sender = false;
    for (uint32_t i = 0; i < count; ++i) {
        switch (fields[i].type) {
        case XR_LIR_SENDER_ARRAY_U8:
            if (sender) return false;
            sender = true;
            break;
        case XR_LIR_I64: case XR_LIR_STRING: break;
        default: return false;
        }
    }
    return sender;
}

XR_FUNC bool xr_lir_internal_state_payload(const XrLirModule *m, XrLirType type, uint32_t *size, uint32_t *alignment) {
    if (xr_lir_internal_local_channel_type(m, type)) return false;
    switch (type) {
    case XR_LIR_UNIT: *size = 0; *alignment = 1; return true;
    case XR_LIR_I1: case XR_LIR_I8: case XR_LIR_U8: *size = 1; *alignment = 1; return true;
    case XR_LIR_I16: case XR_LIR_U16: *size = 2; *alignment = 2; return true;
    case XR_LIR_I32: case XR_LIR_U32: case XR_LIR_F32: *size = 4; *alignment = 4; return true;
    case XR_LIR_I64: case XR_LIR_U64: case XR_LIR_F64: case XR_LIR_RUNE:
        *size = 8; *alignment = 8; return true;
    case XR_LIR_ATOMIC_F64: case XR_LIR_ATOMIC_BOOL: case XR_LIR_ATOMIC_I64: case XR_LIR_SENDER_STRING: case XR_LIR_RECEIVER_STRING: case XR_LIR_SENDER_I64: case XR_LIR_RECEIVER_I64:
    case XR_LIR_STRING: case XR_LIR_ARRAY: case XR_LIR_MAP_STRING_I64:
    case XR_LIR_MAP_STRING_STRING: case XR_LIR_SET_I64:
        *size = sizeof(void *); *alignment = _Alignof(void *); return true;
    default: {
        XrLirType payload = type;
        XrLirTypeView optional = {0};
        while (xr_lir_type_view(m, payload, &optional) == XR_LIR_OK &&
            optional.kind == XR_LIR_TYPE_NULLABLE && optional.element < payload) {
            payload = optional.element;
            if (xr_lir_record_map_element(m, payload)) return false;
        }
        if (xr_lir_inline_aggregate_type(m, type) || xr_lir_class_payload(m, type, NULL) || xr_lir_json_map_element(m,type)) {
            *size = sizeof(void *); *alignment = _Alignof(void *); return true;
        }
        XrLirTypeView view;
        XrLirTypeLayout layout;
        XrLirCallableType callable;
        if (xr_lir_callable_type_view(m, type, &callable) == XR_LIR_OK) {
            if (callable.throws) return false;
            *size = sizeof(void *); *alignment = _Alignof(void *); return true;
        }
        if (xr_lir_type_view(m, type, &view) != XR_LIR_OK) return false;
        bool owned_sum = xr_lir_state_owned_sum(m, type);
        if (view.kind == XR_LIR_TYPE_SUM) {
            const XrLirTypeData *row = xr_lir_internal_constructed_data(m, type);
            /* Scalar arms use the same inline tag and fields as enum
             * elements. No owner may be copied by the plain slot read. */
            bool scalar_sum = !row->record.flags && !row->layout.managed &&
                xr_lir_class_enum_payload(m, type);
            if (!owned_sum && !scalar_sum && row->record.flags != LIR_SUM_PAYLOADLESS_ENUM &&
                row->record.flags != LIR_SUM_JSON_SCALAR)
                return false;
        } else if (view.kind != XR_LIR_TYPE_FIXED_ARRAY && view.kind != XR_LIR_TYPE_NULLABLE) return false;
        if (xr_lir_type_layout(m, type, &layout) != XR_LIR_OK ||
            (layout.managed && !owned_sum && !xr_lir_json_scalar_type(m, type)) ||
            layout.size > UINT32_MAX) return false;
        *size = (uint32_t)layout.size;
        *alignment = layout.alignment;
        return true;
    }
    }
}

static void lir_state_layout_free(XrLirStateLayout *layout) {
    xr_free((void *)layout->modules);
    xr_free((void *)layout->dependencies);
    xr_free((void *)layout->slots);
    *layout = (XrLirStateLayout){0};
}

static bool lir_state_layout_shape(const XrLirModule *m, const XrLirStateLayout *layout) {
    if (!layout || !layout->module_count || !layout->modules ||
        (layout->dependency_count != 0) != (layout->dependencies != NULL) ||
        (layout->slot_count != 0) != (layout->slots != NULL) ||
        !layout->payload_alignment || (layout->payload_alignment & (layout->payload_alignment - 1)) ||
        layout->payload_size > SIZE_MAX || layout->payload_size % layout->payload_alignment)
        return false;
    uint32_t dependency = 0;
    for (uint32_t module_index = 0; module_index < layout->module_count; ++module_index) {
        XrLirStateModule module = layout->modules[module_index];
        if (module.first_dependency != dependency ||
            module.dependency_count > layout->dependency_count - dependency) return false;
        for (uint32_t d = 0; d < module.dependency_count; ++d) {
            uint32_t target = layout->dependencies[dependency + d];
            if (target >= layout->module_count || target == module_index) return false;
        }
        dependency += module.dependency_count;
    }
    if (dependency != layout->dependency_count) return false;
    uint64_t end = 0;
    for (uint32_t s = 0; s < layout->slot_count; ++s) {
        const XrLirStateSlot *slot = &layout->slots[s];
        uint32_t size, alignment;
        if (slot->module >= layout->module_count ||
            (slot->payload == XR_LIR_ARRAY ? (slot->array_element == XR_LIR_I1 ||
                slot->array_element == XR_LIR_RUNE ||
                !xr_lir_internal_array_element(m, slot->array_element)) :
                slot->array_element != XR_LIR_TYPE_INVALID) ||
            (xr_lir_internal_local_channel_type(m, slot->array_element) &&
                !xr_lir_internal_state_byte_sender_array(m, slot->array_element, slot->mutable)) ||
            !xr_lir_internal_state_payload(m, slot->payload, &size, &alignment) ||
            slot->size != size || slot->alignment != alignment ||
            alignment > layout->payload_alignment || slot->offset % alignment ||
            slot->offset < end || slot->offset > layout->payload_size ||
            size > layout->payload_size - slot->offset) return false;
        end = slot->offset + size;
    }
    return true;
}

XR_FUNC bool xr_lir_internal_state_layout_valid(const XrLirModule *m, const XrLirStateLayout *layout) {
    return lir_state_layout_shape(m, layout);
}

XR_FUNC XrLirStatus xr_lir_set_state_layout(XrLirModule *m, const XrLirStateLayout *input) {
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK) return status;
    if (m->state_layout_set || !lir_state_layout_shape(m, input))
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    XrLirStateLayout copy = *input;
    copy.modules = lir_copy(m, input->modules, input->module_count, sizeof(*copy.modules));
    copy.dependencies = lir_copy(m, input->dependencies, input->dependency_count, sizeof(*copy.dependencies));
    copy.slots = lir_copy(m, input->slots, input->slot_count, sizeof(*copy.slots));
    if (!copy.modules || (copy.dependency_count && !copy.dependencies) ||
        (copy.slot_count && !copy.slots)) {
        lir_state_layout_free(&copy);
        return m->failure;
    }
    m->state_layout = copy;
    m->state_layout_set = true;
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_set_state_entry(XrLirModule *m, XrLirFunction function) {
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK) return status;
    XrLirFunctionData *f = lir_function(m, function);
    if (!m->state_layout_set || m->state_entry || !f ||
        f->kind != XR_LIR_FUNCTION_DEFINITION || !f->parameter_count ||
        f->parameter_types[f->parameter_count - 1] != XR_LIR_STATE)
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    for (uint32_t p = 0; p < f->parameter_count; ++p)
        if (f->parameter_types[p] == XR_LIR_ARRAY_REF || f->parameter_types[p] == XR_LIR_I64_REF)
            return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    m->state_entry = function.id;
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_set_state_reference(XrLirModule *m, XrLirValue value,
    const XrLirStateReference *shape) {
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK) return status;
    XrLirFunctionData *f = lir_function(m, (XrLirFunction){value.module, value.function});
    uint32_t size, alignment;
    if (!f || !value.id || value.id > f->value_count || !shape ||
        (shape->payload == XR_LIR_ARRAY ? (shape->array_element == XR_LIR_I1 ||
            shape->array_element == XR_LIR_RUNE ||
            !xr_lir_internal_array_element(m, shape->array_element)) :
            shape->array_element != XR_LIR_TYPE_INVALID) ||
        (xr_lir_internal_local_channel_type(m, shape->array_element) &&
            !xr_lir_internal_state_byte_sender_array(m, shape->array_element, shape->mutable)) ||
        !xr_lir_internal_state_payload(m, shape->payload, &size, &alignment))
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    XrLirValueData *v = &f->values[value.id - 1];
    if (!m->state_layout_set || v->type != XR_LIR_STATE_REF || !v->parameter || !v->block ||
        v->state_reference.payload != XR_LIR_TYPE_INVALID)
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    v->state_reference = *shape;
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_state_layout_view(const XrLirModule *m, XrLirStateLayout *out) {
    if (out) *out = (XrLirStateLayout){0};
    if (!out || !xr_lir_module_is_readable(m)) return XR_LIR_INVALID_ARGUMENT;
    *out = m->state_layout;
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_state_entry(const XrLirModule *m, XrLirFunction *out) {
    if (out) *out = (XrLirFunction){0};
    if (!out || !xr_lir_module_is_readable(m)) return XR_LIR_INVALID_ARGUMENT;
    if (m->state_entry) *out = (XrLirFunction){m, m->state_entry};
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_state_reference_view(const XrLirModule *m, XrLirValue value,
    XrLirStateReference *out) {
    if (out) *out = (XrLirStateReference){0};
    if (!out || !xr_lir_module_is_readable(m) || value.module != m || !value.function ||
        value.function > m->function_count) return XR_LIR_INVALID_ARGUMENT;
    const XrLirFunctionData *f = &m->functions[value.function - 1];
    if (!value.id || value.id > f->value_count || f->values[value.id - 1].type != XR_LIR_STATE_REF)
        return XR_LIR_INVALID_ARGUMENT;
    *out = f->values[value.id - 1].state_reference;
    return XR_LIR_OK;
}
