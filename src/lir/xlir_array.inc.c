/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_array.inc.c - Copying closed Array signatures and producer queries
 */
static const XrLirType lir_array_elements[XR_LIR_ARRAY_FAMILY_COUNT] = {
    XR_LIR_I64, XR_LIR_STRING, XR_LIR_U8, XR_LIR_U64, XR_LIR_F64,
    XR_LIR_TASK_I64, XR_LIR_TASK_UNIT, XR_LIR_TASK_STRING, XR_LIR_I1, XR_LIR_RUNE, XR_LIR_U32
};
XR_FUNC uint32_t xr_lir_internal_module_array_slot(const XrLirModule *module, uint32_t function,
    const XrLirInstructionView *read) {
    if (!read || read->op != XR_LIR_STATE_READ || read->type != XR_LIR_ARRAY) return 0;
    uint32_t source = read->operands[0];
    XrLirStateReference shape;
    if (xr_lir_state_reference_view(module, (XrLirValue){module, function, source}, &shape) != XR_LIR_OK ||
        shape.mutable || !xr_lir_array_holdable(shape.array_element)) return 0;
    const XrLirInstructionView *reference = xr_lir_internal_value_definition(&module->functions[function - 1], source);
    return reference && reference->op == XR_LIR_STATE_REFERENCE && reference->bits < UINT32_MAX ?
        (uint32_t)reference->bits + 1 : 0;
}
XR_FUNC XrLirType xr_lir_internal_array_element_at(uint32_t family) {
    return family < XR_LIR_ARRAY_FAMILY_COUNT ? lir_array_elements[family] : XR_LIR_TYPE_INVALID;
}
XR_FUNC uint32_t xr_lir_internal_array_family(XrLirType type) {
    for (uint32_t family = 0; family < XR_LIR_ARRAY_FAMILY_COUNT; ++family)
        if (lir_array_elements[family] == type) return family;
    return UINT32_MAX;
}
XR_FUNC uint32_t xr_lir_inline_array_ordinal(const XrLirModule *m, XrLirType type) {
    return m && type >= XR_LIR_TYPE_COUNT && type - XR_LIR_TYPE_COUNT < m->type_count
        ? m->types[type - XR_LIR_TYPE_COUNT].inline_array_ordinal : 0;
}
XR_FUNC bool xr_lir_inline_array_aggregate_element(const XrLirModule *m, XrLirType element) {
    if (!xr_lir_inline_array_ordinal(m, element)) return false;
    const XrLirTypeData *data = &m->types[element - XR_LIR_TYPE_COUNT];
    return (data->shape.kind == XR_LIR_TYPE_RECORD && !data->class_payload_only) ||
        data->shape.kind == XR_LIR_TYPE_TUPLE;
}
static bool lir_inline_sum_element(const XrLirTypeData *data, const XrLirModule *array_module) {
    if (!data || data->shape.kind != XR_LIR_TYPE_SUM) return false;
    if (data->record.flags == LIR_SUM_PAYLOADLESS_ENUM || data->record.flags == LIR_SUM_RECURSIVE_ARRAY) return true;
    if (!data->fields || !data->variant_count) return false;
    XrLirSumVariant last = data->variants[data->variant_count - 1];
    for (uint32_t f = 0; f < last.field_begin + last.field_count; ++f) {
        XrLirRecordField field = data->fields[f];
        if (field.type == XR_LIR_ARRAY && xr_lir_internal_array_family(field.array_element) != UINT32_MAX &&
            !xr_lir_task_handle(field.array_element)) continue;
        if (array_module && xr_lir_class_payload(array_module, field.type, NULL) &&
            !xr_lir_class_storage(array_module, field.type)) continue;
        if (field.type != XR_LIR_STRING && lir_pod_scalar(field.type) >= XR_POD_SCALAR_COUNT) return false;
    }
    return true;
}

XR_FUNC bool xr_lir_class_enum_payload(const XrLirModule *m, XrLirType type) {
    const XrLirTypeData *row = xr_lir_internal_constructed_data(m, type);
    return row && !xr_lir_json_scalar_type(m, type) && lir_inline_sum_element(row, NULL);
}

XR_FUNC bool xr_lir_class_row_array_element(const XrLirModule *m, XrLirType type) {
    const XrLirTypeData *row = xr_lir_internal_constructed_data(m, type);
    if (xr_lir_function_array_element(m, type)) return true;
    if (!row || row->shape.kind != XR_LIR_TYPE_RECORD || row->class_payload_only ||
        !xr_lir_inline_array_ordinal(m, type)) return false;
    const XrLirRecordField *fields;
    uint32_t count;
    if (xr_lir_aggregate_fields(m, type, &fields, &count) != XR_LIR_OK) return false;
    for (uint32_t i = 0; i < count; ++i) {
        XrLirRecordField field = fields[i];
        if (field.type == XR_LIR_ARRAY && xr_lir_internal_array_family(field.array_element) < XR_LIR_ARRAY_VALUE_FAMILIES)
            continue;
        if (xr_lir_record_callback_enum(m, field.type) || xr_lir_function_owner_type(m, field.type)) continue;
        if (field.type != XR_LIR_STRING && lir_pod_scalar(field.type) >= XR_POD_SCALAR_COUNT) return false;
    }
    return true;
}

/* Synchronous typed returns can use the same finite active-arm owner
 * plans already admitted for ordinary inline Array rows. */
XR_FUNC bool xr_lir_invoke_owned_sum_type(const XrLirModule *m, XrLirType type) {
    const XrLirTypeData *row = xr_lir_internal_constructed_data(m, type);
    return row && row->layout.managed && !xr_lir_json_scalar_type(m, type) && lir_inline_sum_element(row, NULL);
}

static bool lir_inline_array_single_owner(const XrLirModule *m, XrLirType element) {
    return xr_lir_inline_array_ordinal(m, element) && (xr_lir_json_scalar_type(m, element) ||
        (xr_lir_class_payload(m, element, NULL) && !xr_lir_class_storage(m, element)));
}
XR_FUNC bool xr_lir_inline_array_row_append(const XrLirModule *m, XrLirType element) {
    const XrLirTypeData *row = xr_lir_internal_constructed_data(m, element);
    return xr_lir_inline_array_aggregate_element(m, element) || (xr_lir_inline_array_ordinal(m, element) &&
        (xr_lir_array_collection_element(m, element) || lir_inline_sum_element(row, m) || xr_lir_nullable_array_row(m, element) ||
            xr_lir_function_array_element(m, element)));
}
XR_FUNC bool xr_lir_inline_array_push_element(const XrLirModule *m, XrLirType element) {
    return lir_inline_array_single_owner(m, element) || xr_lir_inline_array_row_append(m, element);
}
XR_FUNC bool xr_lir_inline_array_row_set(const XrLirModule *m, XrLirType element) {
    if (!xr_lir_inline_array_ordinal(m, element)) return false;
    const XrLirTypeData *row = &m->types[element - XR_LIR_TYPE_COUNT];
    if (row->shape.kind == XR_LIR_TYPE_RECORD) return !row->class_payload_only;
    if (xr_lir_function_array_element(m, element)) return true;
    return (!row->record.flags || row->record.flags == LIR_SUM_PAYLOADLESS_ENUM) && lir_inline_sum_element(row, m);
}
XR_FUNC bool xr_lir_inline_array_mutation_element(const XrLirModule *m, XrLirType element,
    XrLirArrayOperation operation) {
    if (operation == XR_LIR_ARRAY_OP_PUSH) return xr_lir_inline_array_push_element(m, element);
    return operation == XR_LIR_ARRAY_OP_SET && xr_lir_inline_array_ordinal(m, element) &&
        (lir_inline_array_single_owner(m, element) ||
            xr_lir_array_collection_backing(m, element) ||
            xr_lir_inline_array_row_set(m, element));
}
/* An element whose owner can leave it, because a later store fills it again. */
XR_FUNC bool xr_lir_array_vacated_element(const XrLirModule *m, XrLirType element) {
    return element == XR_LIR_STRING || (xr_lir_block_owner_type(m, xr_lir_array_item_type(m, element)) &&
        xr_lir_inline_array_mutation_element(m, element, XR_LIR_ARRAY_OP_SET));
}
/* JSON.Path uses an ordinary string | i64 with exactly two payload arms. */
static bool lir_json_path_segment(const XrLirTypeData *data) {
    if (data->shape.kind != XR_LIR_TYPE_SUM || data->record.name || data->record.flags ||
        data->variant_count != 2 || data->variants[0].field_count != 1 ||
        data->variants[1].field_count != 1) return false;
    return data->fields[0].type == XR_LIR_I64 && data->fields[1].type == XR_LIR_STRING;
}
static bool lir_inline_array_element_supported(const XrLirModule *m, XrLirType type) {
    const XrLirTypeData *data = &m->types[type - XR_LIR_TYPE_COUNT];
    XrLirTypeKind kind = data->shape.kind;
    /* The sealed TaskResult<null,Never> has no success payload and no
     * constructible error. Its erased error slot is never active. */
    if (xr_lir_internal_task_result(m, type))
        return data->record.arguments[0].type == XR_LIR_UNIT && data->record.arguments[1].type == XR_LIR_UNIT;
    return (kind == XR_LIR_TYPE_RECORD && !data->class_payload_only) || kind == XR_LIR_TYPE_TUPLE ||
        (kind == XR_LIR_TYPE_CLASS && !xr_lir_class_storage(m, type)) ||
        kind == XR_LIR_TYPE_ARRAY_ELEMENT || xr_lir_json_scalar_type(m, type) || lir_json_path_segment(data) ||
        lir_inline_sum_element(data, m) || xr_lir_nullable_array_row(m, type) || xr_lir_function_owner_type(m, type);
}
XR_FUNC bool xr_lir_internal_array_element(const XrLirModule *m, XrLirType type) {
    return xr_lir_internal_array_family(type) != UINT32_MAX ||
        (xr_lir_inline_array_ordinal(m, type) && lir_inline_array_element_supported(m, type));
}
XR_FUNC uint32_t xr_lir_array_layout_family(const XrLirModule *m, XrLirType type) {
    uint32_t fixed = xr_lir_internal_array_family(type);
    uint32_t ordinal = xr_lir_inline_array_ordinal(m, type);
    return ordinal ? XR_LIR_ARRAY_FAMILY_COUNT + ordinal - 1 : fixed;
}
XR_FUNC XrLirStatus xr_lir_require_inline_array_element(XrLirModule *m, XrLirType type) {
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK) return status;
    if (type < XR_LIR_TYPE_COUNT || type - XR_LIR_TYPE_COUNT >= m->type_count)
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    XrLirTypeData *data = &m->types[type - XR_LIR_TYPE_COUNT];
    if (!lir_inline_array_element_supported(m, type))
        return lir_fail(m, XR_LIR_UNSUPPORTED);
    if (!data->inline_array_ordinal) {
        if (m->intrinsic_count) return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
        data->inline_array_ordinal = 1;
        ++m->inline_array_count;
    }
    return XR_LIR_OK;
}

static uint32_t lir_array_intrinsic_index(const XrLirModule *m, uint32_t id) {
    for (uint32_t i = 0; i < m->intrinsic_count; ++i)
        if (m->intrinsics[i].id == id) return i;
    return UINT32_MAX;
}

XR_FUNC XrLirStatus xr_lir_set_array_shape(XrLirModule *m, XrLirValue value,
    const XrLirArrayShape *shape) {
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK) return status;
    if (!shape || value.module != m ||
        !value.function || value.function > m->function_count)
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    XrLirFunctionData *f = &m->functions[value.function - 1];
    if (!value.id || value.id > f->value_count) return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    XrLirValueData *v = &f->values[value.id - 1];
    if (!v->parameter || !xr_lir_internal_array_type(v->type) || v->array_element ||
        !xr_lir_internal_array_carrier(m, v->type, shape->element))
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    v->array_element = shape->element;
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_set_array_result(XrLirModule *m, XrLirFunction function,
    const XrLirArrayShape *shape) {
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK) return status;
    XrLirFunctionData *f = lir_function(m, function);
    if (!f || !shape || !xr_lir_internal_array_element(m, shape->element) ||
        f->result != XR_LIR_ARRAY || f->array_result)
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    f->array_result = shape->element;
    return XR_LIR_OK;
}

XR_FUNC bool xr_lir_internal_array_intrinsic_valid(const XrLirModule *m, const XrLirIntrinsic *entry,
    const XrLirArrayIntrinsic *shape) {
    if (shape->parameter_count != entry->parameter_count ||
        (shape->parameter_count && !shape->parameter_elements) ||
        entry->result == XR_LIR_ARRAY_CELL || entry->result == XR_LIR_ARRAY_REF)
        return false;
    if (entry->result == XR_LIR_ARRAY ? !xr_lir_internal_array_element(m, shape->result_element) :
        shape->result_element != XR_LIR_TYPE_INVALID) return false;
    bool array = entry->result == XR_LIR_ARRAY;
    if (entry->result == XR_LIR_STATE || entry->result == XR_LIR_STATE_REF ||
        entry->result == XR_LIR_STRING_CELL || entry->result == XR_LIR_I64_CELL) return false;
    for (uint32_t p = 0; p < entry->parameter_count; ++p) {
        array |= xr_lir_internal_array_type(entry->parameters[p]);
        if (entry->parameters[p] == XR_LIR_STATE || entry->parameters[p] == XR_LIR_STATE_REF ||
            (entry->parameters[p] == XR_LIR_ARRAY_REF && (p ||
                !xr_lir_array_binding_update(shape->operation))) ||
            entry->parameters[p] == XR_LIR_STRING_CELL || entry->parameters[p] == XR_LIR_I64_CELL)
            return false;
        if (xr_lir_internal_array_type(entry->parameters[p]) ?
            !xr_lir_internal_array_element(m, shape->parameter_elements[p]) :
            shape->parameter_elements[p] != XR_LIR_TYPE_INVALID) return false;
    }
    if (!array) return false;
    if (!shape->parameter_count && (!shape->result_element || shape->operation == XR_LIR_ARRAY_OP_GET)) return false;
    XrLirType element = xr_lir_array_intrinsic_element(shape);
    XrLirType inner = xr_lir_array_inner_element(m, element);
    XrLirType item = xr_lir_array_item_type(m, element);
    if ((element == XR_LIR_I1 || element == XR_LIR_RUNE) &&
        !xr_lir_compact_array_operation(element, shape->operation))
        return false;
    if (xr_lir_task_handle(element) && shape->operation != XR_LIR_ARRAY_OP_NEW &&
        shape->operation != XR_LIR_ARRAY_OP_GET && shape->operation != XR_LIR_ARRAY_OP_TASK_FIRST &&
        shape->operation != XR_LIR_ARRAY_OP_TASK_ALL_I64 && shape->operation != XR_LIR_ARRAY_OP_LEN &&
        !(shape->operation == XR_LIR_ARRAY_OP_PUSH && entry->parameter_count == 2 &&
          entry->parameters[0] == XR_LIR_ARRAY_CELL))
        return false;
    bool inline_mutation = entry->parameter_count && entry->parameters[0] == XR_LIR_ARRAY_CELL &&
        xr_lir_inline_array_mutation_element(m, element, shape->operation);
    if (shape->operation == XR_LIR_ARRAY_OP_VACATE)
        return !shape->variadic && xr_lir_array_vacated_element(m, element) && entry->parameter_count == 2 &&
            entry->parameters[0] == XR_LIR_ARRAY_CELL && entry->parameters[1] == XR_LIR_I64 &&
            entry->result == XR_LIR_UNIT;
    if (xr_lir_inline_array_ordinal(m, element) && !inline_mutation && shape->operation != XR_LIR_ARRAY_OP_CAPACITY &&
        shape->operation != XR_LIR_ARRAY_OP_WITH_CAPACITY && (shape->operation < XR_LIR_ARRAY_OP_NEW || shape->operation > XR_LIR_ARRAY_OP_GET))
        return false;
    if (shape->operation == XR_LIR_ARRAY_OP_NEW)
        return shape->variadic && entry->result == XR_LIR_ARRAY && entry->parameter_count == 1 &&
            entry->parameters[0] == item && shape->parameter_elements[0] == inner;
    if (shape->operation == XR_LIR_ARRAY_OP_REPEAT)
        return !shape->variadic && entry->result == XR_LIR_ARRAY && entry->parameter_count == 2 &&
            entry->parameters[0] == XR_LIR_I64 && entry->parameters[1] == shape->result_element;
    if (shape->operation == XR_LIR_ARRAY_OP_WITH_CAPACITY)
        return !shape->variadic && entry->result == XR_LIR_ARRAY && entry->parameter_count == 1 &&
            entry->parameters[0] == XR_LIR_I64;
    if (shape->variadic || !entry->parameter_count) return false;
    switch (shape->operation) {
    case XR_LIR_ARRAY_OP_LEN: case XR_LIR_ARRAY_OP_CAPACITY:
        return entry->parameter_count == 1 && entry->parameters[0] == XR_LIR_ARRAY && entry->result == XR_LIR_I64;
    case XR_LIR_ARRAY_OP_RESERVE:
        return entry->parameter_count == 2 && entry->parameters[0] == XR_LIR_ARRAY &&
            entry->parameters[1] == XR_LIR_I64 && entry->result == XR_LIR_ARRAY &&
            shape->parameter_elements[0] == shape->result_element;
    case XR_LIR_ARRAY_OP_COPY_STRING_BYTES:
        return entry->parameter_count == 1 && entry->parameters[0] == XR_LIR_STRING &&
            entry->result == XR_LIR_ARRAY && shape->result_element == XR_LIR_U8;
    case XR_LIR_ARRAY_OP_DISPLAY:
        return entry->parameter_count == 1 && entry->parameters[0] == XR_LIR_ARRAY && entry->result == XR_LIR_STRING;
    case XR_LIR_ARRAY_OP_TASK_ALL_I64:
        return element == XR_LIR_TASK_I64 && entry->parameter_count == 1 &&
            entry->parameters[0] == XR_LIR_ARRAY && entry->result == XR_LIR_TASK_ARRAY_I64;
    case XR_LIR_ARRAY_OP_TASK_FIRST:
        return xr_lir_task_handle(element) && entry->parameter_count == 1 &&
            entry->parameters[0] == XR_LIR_ARRAY && entry->result == element;
    case XR_LIR_ARRAY_OP_GET:
        return entry->parameter_count == 2 && entry->parameters[0] == XR_LIR_ARRAY &&
            entry->parameters[1] == XR_LIR_I64 && entry->result == item && shape->result_element == inner;
    case XR_LIR_ARRAY_OP_SET:
        return entry->parameter_count == 3 &&
            (entry->parameters[0] == XR_LIR_ARRAY_CELL || entry->parameters[0] == XR_LIR_ARRAY_REF) &&
            entry->parameters[1] == XR_LIR_I64 && entry->parameters[2] == item &&
            shape->parameter_elements[2] == inner && entry->result == XR_LIR_UNIT;
    case XR_LIR_ARRAY_OP_PUSH:
        return entry->parameter_count == 2 &&
            (entry->parameters[0] == XR_LIR_ARRAY_CELL || entry->parameters[0] == XR_LIR_ARRAY_REF) &&
            entry->parameters[1] == item && shape->parameter_elements[1] == inner && entry->result == XR_LIR_UNIT;
    case XR_LIR_ARRAY_OP_APPEND_BYTES:
        return entry->parameter_count == 2 &&
            (entry->parameters[0] == XR_LIR_ARRAY_CELL || entry->parameters[0] == XR_LIR_ARRAY_REF) &&
            entry->parameters[1] == XR_LIR_ARRAY && entry->result == XR_LIR_UNIT &&
            element == XR_LIR_U8 && shape->parameter_elements[0] == XR_LIR_U8 &&
            shape->parameter_elements[1] == XR_LIR_U8;
    case XR_LIR_ARRAY_OP_REPEAT_BYTES:
        return entry->parameter_count == 3 &&
            (entry->parameters[0] == XR_LIR_ARRAY_CELL || entry->parameters[0] == XR_LIR_ARRAY_REF) &&
            entry->parameters[1] == XR_LIR_I64 && entry->parameters[2] == XR_LIR_I64 &&
            entry->result == XR_LIR_UNIT && element == XR_LIR_U8 && shape->parameter_elements[0] == XR_LIR_U8;
    default: return false;
    }
}

XR_FUNC XrLirStatus xr_lir_set_array_intrinsic(XrLirModule *m,
    const XrLirArrayIntrinsic *input) {
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK) return status;
    uint32_t index = input ? lir_array_intrinsic_index(m, input->id) : UINT32_MAX;
    if (index == UINT32_MAX || !xr_lir_internal_array_intrinsic_valid(m, &m->intrinsics[index], input) ||
        (m->array_intrinsics && m->array_intrinsics[index].id))
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    XrLirType element = xr_lir_array_intrinsic_element(input);
    uint32_t family = xr_lir_internal_array_family(element);
    uint32_t operation = (uint32_t)input->operation - 1;
    bool reference = m->intrinsics[index].parameter_count && m->intrinsics[index].parameters[0] == XR_LIR_ARRAY_REF;
    bool inline_array = family == UINT32_MAX;
    uint32_t *operation_id = input->operation == XR_LIR_ARRAY_OP_APPEND_BYTES ? &m->array_u8_append_bytes[reference] :
        input->operation == XR_LIR_ARRAY_OP_REPEAT_BYTES ? &m->array_u8_repeat_bytes[reference] :
        input->operation == XR_LIR_ARRAY_OP_VACATE && !inline_array ? &m->array_string_vacate :
        inline_array ? &m->types[element - XR_LIR_TYPE_COUNT].inline_array_operations[xr_lir_inline_array_slot(input->operation)] :
        reference ? &m->array_ref_operations[family][(uint32_t)input->operation - XR_LIR_ARRAY_OP_SET] :
        &m->array_operations[family][operation];
    if (*operation_id)
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    XrLirType *parameters = lir_copy(m, input->parameter_elements,
        input->parameter_count, sizeof(*parameters));
    if (input->parameter_count && !parameters) return m->failure;
    if (!m->array_intrinsics) {
        m->array_intrinsics = lir_allocate(m, m->intrinsic_count, sizeof(*m->array_intrinsics));
        if (!m->array_intrinsics) { xr_free(parameters); return m->failure; }
        memset(m->array_intrinsics, 0, (size_t)m->intrinsic_count * sizeof(*m->array_intrinsics));
    }
    m->array_intrinsics[index] = *input;
    m->array_intrinsics[index].parameter_elements = parameters;
    *operation_id = inline_array ? index + 1 : input->id;
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_array_operation(const XrLirModule *m, XrLirType element,
    XrLirArrayOperation operation, uint32_t *id) {
    if (id) *id = 0;
    if (!id || !m || m->failure != XR_LIR_OK || !xr_lir_internal_array_element(m, element) ||
        operation < XR_LIR_ARRAY_OP_NEW || (operation > XR_LIR_ARRAY_OP_WITH_CAPACITY &&
            operation != XR_LIR_ARRAY_OP_TASK_FIRST &&
            operation != XR_LIR_ARRAY_OP_TASK_ALL_I64 && operation != XR_LIR_ARRAY_OP_APPEND_BYTES &&
            operation != XR_LIR_ARRAY_OP_REPEAT_BYTES && operation != XR_LIR_ARRAY_OP_VACATE))
        return XR_LIR_INVALID_ARGUMENT;
    if (operation == XR_LIR_ARRAY_OP_APPEND_BYTES || operation == XR_LIR_ARRAY_OP_REPEAT_BYTES) {
        if (element != XR_LIR_U8) return XR_LIR_UNSUPPORTED;
        *id = operation == XR_LIR_ARRAY_OP_APPEND_BYTES ? m->array_u8_append_bytes[0] : m->array_u8_repeat_bytes[0];
        return *id ? XR_LIR_OK : XR_LIR_UNSUPPORTED;
    }
    uint32_t family = xr_lir_internal_array_family(element);
    if (operation == XR_LIR_ARRAY_OP_VACATE && family != UINT32_MAX) {
        if (element == XR_LIR_STRING) *id = m->array_string_vacate;
    } else if (family == UINT32_MAX) {
        if (operation > XR_LIR_ARRAY_OP_GET && operation != XR_LIR_ARRAY_OP_CAPACITY &&
            operation != XR_LIR_ARRAY_OP_WITH_CAPACITY && operation != XR_LIR_ARRAY_OP_VACATE &&
            !xr_lir_inline_array_mutation_element(m, element, operation))
            return XR_LIR_UNSUPPORTED;
        uint32_t index = m->types[element - XR_LIR_TYPE_COUNT].inline_array_operations[xr_lir_inline_array_slot(operation)];
        if (index) *id = m->intrinsics[index - 1].id;
    } else *id = m->array_operations[family][(uint32_t)operation - 1];
    return *id ? XR_LIR_OK : XR_LIR_UNSUPPORTED;
}

XR_FUNC XrLirStatus xr_lir_array_mutator(const XrLirModule *m, XrLirType element,
    XrLirType receiver, XrLirArrayOperation operation, uint32_t *id) {
    if (id) *id = 0;
    if (!id || !m || m->failure != XR_LIR_OK || !xr_lir_internal_array_element(m, element) ||
        (receiver != XR_LIR_ARRAY_CELL && receiver != XR_LIR_ARRAY_REF) ||
        !xr_lir_array_binding_update(operation)) return XR_LIR_INVALID_ARGUMENT;
    bool append = operation == XR_LIR_ARRAY_OP_APPEND_BYTES;
    if ((append || operation == XR_LIR_ARRAY_OP_REPEAT_BYTES) && receiver == XR_LIR_ARRAY_REF) {
        if (element != XR_LIR_U8) return XR_LIR_UNSUPPORTED;
        *id = append ? m->array_u8_append_bytes[1] : m->array_u8_repeat_bytes[1];
        return *id ? XR_LIR_OK : XR_LIR_UNSUPPORTED;
    }
    /* A cut names no row. It fits every binding and every element but a task. */
    if (operation == XR_LIR_ARRAY_OP_CUT) return xr_lir_task_handle(element) ? XR_LIR_UNSUPPORTED : XR_LIR_OK;
    if (receiver == XR_LIR_ARRAY_CELL || xr_lir_array_shared_row(m, element, operation))
        return xr_lir_array_operation(m, element, operation, id);
    *id = m->array_ref_operations[xr_lir_internal_array_family(element)][(uint32_t)operation - XR_LIR_ARRAY_OP_SET];
    return *id ? XR_LIR_OK : XR_LIR_UNSUPPORTED;
}

typedef struct LirArrayCatalogRow {
    XrLirType parameters[3], shapes[3];
    XrLirArrayIntrinsic description;
} LirArrayCatalogRow;

static uint32_t lir_inline_array_operation_count(const XrLirModule *m, XrLirType element) {
    if (!xr_lir_inline_array_ordinal(m, element)) return 0;
    return XR_LIR_ARRAY_OP_GET + (uint32_t)lir_inline_array_single_owner(m, element) +
        (uint32_t)xr_lir_inline_array_mutation_element(m, element, XR_LIR_ARRAY_OP_SET);
}

static void lir_array_catalog_signature(const XrLirModule *m, LirArrayCatalogRow *row,
    XrLirIntrinsic *entry, uint32_t id, XrLirType element, XrLirArrayOperation operation, bool reference) {
    *row = (LirArrayCatalogRow){0};
    XrLirType *parameters = row->parameters, *shapes = row->shapes;
    uint32_t arity = 1;
    XrLirType result = XR_LIR_UNIT;
    XrLirType inner = xr_lir_array_inner_element(m, element);
    XrLirType item = xr_lir_array_item_type(m, element);
    parameters[0] = XR_LIR_ARRAY;
    shapes[0] = element;
    switch (operation) {
    case XR_LIR_ARRAY_OP_NEW:
        parameters[0] = item; shapes[0] = inner;
        result = XR_LIR_ARRAY; break;
    case XR_LIR_ARRAY_OP_LEN: case XR_LIR_ARRAY_OP_CAPACITY: result = XR_LIR_I64; break;
    case XR_LIR_ARRAY_OP_DISPLAY: result = XR_LIR_STRING; break;
    case XR_LIR_ARRAY_OP_RESERVE:
        arity = 2; parameters[1] = XR_LIR_I64; result = XR_LIR_ARRAY; break;
    case XR_LIR_ARRAY_OP_COPY_STRING_BYTES:
        parameters[0] = XR_LIR_STRING; shapes[0] = XR_LIR_TYPE_INVALID;
        result = XR_LIR_ARRAY; break;
    case XR_LIR_ARRAY_OP_TASK_ALL_I64: result = XR_LIR_TASK_ARRAY_I64; break;
    case XR_LIR_ARRAY_OP_TASK_FIRST: result = element; break;
    case XR_LIR_ARRAY_OP_GET:
        arity = 2; parameters[1] = XR_LIR_I64; result = item; break;
    case XR_LIR_ARRAY_OP_SET:
        arity = 3; parameters[0] = reference ? XR_LIR_ARRAY_REF : XR_LIR_ARRAY_CELL;
        parameters[1] = XR_LIR_I64; parameters[2] = item; shapes[2] = inner; break;
    case XR_LIR_ARRAY_OP_PUSH:
        arity = 2; parameters[0] = reference ? XR_LIR_ARRAY_REF : XR_LIR_ARRAY_CELL;
        parameters[1] = item; shapes[1] = inner; break;
    case XR_LIR_ARRAY_OP_VACATE:
        arity = 2; parameters[0] = XR_LIR_ARRAY_CELL; parameters[1] = XR_LIR_I64; break;
    case XR_LIR_ARRAY_OP_APPEND_BYTES:
        arity = 2; parameters[0] = reference ? XR_LIR_ARRAY_REF : XR_LIR_ARRAY_CELL;
        parameters[1] = XR_LIR_ARRAY; shapes[1] = element; break;
    case XR_LIR_ARRAY_OP_REPEAT_BYTES:
        arity = 3; parameters[0] = reference ? XR_LIR_ARRAY_REF : XR_LIR_ARRAY_CELL;
        parameters[1] = XR_LIR_I64; parameters[2] = XR_LIR_I64; break;
    case XR_LIR_ARRAY_OP_REPEAT:
        arity = 2; parameters[0] = XR_LIR_I64; parameters[1] = element;
        shapes[0] = XR_LIR_TYPE_INVALID; result = XR_LIR_ARRAY; break;
    case XR_LIR_ARRAY_OP_WITH_CAPACITY:
        parameters[0] = XR_LIR_I64; shapes[0] = XR_LIR_TYPE_INVALID;
        result = XR_LIR_ARRAY; break;
    default: XR_CHECK(false, "Array catalog admits only declared operations"); break;
    }
    *entry = (XrLirIntrinsic){id, parameters, arity, result, true, 0};
    row->description = (XrLirArrayIntrinsic){id, shapes, arity,
        operation == XR_LIR_ARRAY_OP_GET ? inner : result == XR_LIR_ARRAY ? element : XR_LIR_TYPE_INVALID,
        operation == XR_LIR_ARRAY_OP_NEW, operation};
}

static XrLirStatus lir_array_catalog(XrLirModule *m, const XrLirRegistry *extra) {
    enum { operations = XR_LIR_ARRAY_OP_REPEAT, base_catalog = XR_LIR_ARRAY_VALUE_FAMILIES * operations,
        reference_end = base_catalog + XR_LIR_ARRAY_VALUE_FAMILIES * 2,
        display_end = reference_end + XR_LIR_ARRAY_VALUE_FAMILIES,
        capacity_end = display_end + XR_LIR_ARRAY_VALUE_FAMILIES * 2 };
    uint32_t catalog = XR_LIR_ARRAY_CATALOG_COUNT;
    uint32_t count = extra ? extra->count : 0;
    if (!m || m->intrinsic_count || m->function_count || (count && !extra->entries) || count > UINT32_MAX - catalog - 1)
        return XR_LIR_INVALID_ARGUMENT;
    const XrLirArrayOperation owned_operations[] = {
        XR_LIR_ARRAY_OP_NEW, XR_LIR_ARRAY_OP_LEN, XR_LIR_ARRAY_OP_GET, XR_LIR_ARRAY_OP_PUSH, XR_LIR_ARRAY_OP_TASK_FIRST
    };
    const XrLirArrayOperation local_operations[] = {
        /* Inline arrays use a shape-dependent prefix through SET. */
        XR_LIR_ARRAY_OP_NEW, XR_LIR_ARRAY_OP_LEN, XR_LIR_ARRAY_OP_GET, XR_LIR_ARRAY_OP_PUSH, XR_LIR_ARRAY_OP_SET,
        XR_LIR_ARRAY_OP_REPEAT, XR_LIR_ARRAY_OP_CAPACITY, XR_LIR_ARRAY_OP_RESERVE, XR_LIR_ARRAY_OP_WITH_CAPACITY
    };
    const XrLirArrayOperation display_operations[] = {
        XR_LIR_ARRAY_OP_NEW, XR_LIR_ARRAY_OP_LEN, XR_LIR_ARRAY_OP_GET, XR_LIR_ARRAY_OP_SET,
        XR_LIR_ARRAY_OP_PUSH, XR_LIR_ARRAY_OP_REPEAT, XR_LIR_ARRAY_OP_DISPLAY, XR_LIR_ARRAY_OP_CAPACITY,
        XR_LIR_ARRAY_OP_RESERVE, XR_LIR_ARRAY_OP_WITH_CAPACITY
    };
    /* Each requested family has two additional exact reference mutators. */
    enum { ref_rows = 2 };
    const uint32_t compact_rows = sizeof(local_operations) / sizeof(local_operations[0]);
    const uint32_t display_rows = sizeof(display_operations) / sizeof(*display_operations);
    const struct {
        XrLirType element;
        const XrLirArrayOperation *operations;
        uint32_t count;
    } scalar[] = {
        {XR_LIR_I1, display_operations, m->needs_bool_array ? display_rows : 0},
        {XR_LIR_RUNE, local_operations, m->needs_rune_array ? compact_rows : 0},
        {XR_LIR_U32, display_operations, m->needs_u32_array ? display_rows : 0}
    };
    const uint32_t owned_count = sizeof(owned_operations) / sizeof(owned_operations[0]);
    uint32_t task_rows = 0;
    for (uint32_t f = 0; f < XR_LIR_ARRAY_TASK_FAMILIES; ++f)
        if (m->task_array_families[f]) task_rows += owned_count +
            (lir_array_elements[XR_LIR_ARRAY_VALUE_FAMILIES + f] == XR_LIR_TASK_I64);
    uint64_t inline_rows = (uint64_t)task_rows + m->needs_string_vacate;
    for (uint32_t family = 0; family < sizeof(scalar) / sizeof(*scalar); ++family)
        if (scalar[family].count) inline_rows += scalar[family].count + ref_rows;
    for (uint32_t t = 0; t < m->type_count; ++t) {
        XrLirType element = XR_LIR_TYPE_COUNT + t;
        inline_rows += lir_inline_array_operation_count(m, element) + xr_lir_inline_array_row_append(m, element) +
            (m->types[t].inline_array_ordinal && m->types[t].needs_inline_capacity) +
            m->types[t].needs_inline_with_capacity + m->types[t].needs_inline_vacate;
    }
    if (inline_rows > UINT32_MAX - catalog - 1 - count) return XR_LIR_INVALID_ARGUMENT;
    uint32_t rows = catalog + (uint32_t)inline_rows;
    uint32_t total = count + rows;
    size_t entry_bytes = (size_t)total * sizeof(XrLirIntrinsic);
    size_t row_bytes = (size_t)rows * sizeof(LirArrayCatalogRow);
    if (entry_bytes / sizeof(XrLirIntrinsic) != total || row_bytes / sizeof(LirArrayCatalogRow) != rows)
        return XR_LIR_INVALID_ARGUMENT;
    XrLirIntrinsic *entries = xr_malloc(entry_bytes);
    uint8_t *used = xr_malloc((size_t)total + 1);
    LirArrayCatalogRow fixed[XR_LIR_ARRAY_CATALOG_COUNT + 1];
    LirArrayCatalogRow *parts = rows == catalog ? fixed : xr_malloc(row_bytes);
    if (!entries || !used || !parts) {
        xr_free(entries); xr_free(used);
        if (parts != fixed) xr_free(parts);
        return XR_LIR_OUT_OF_MEMORY;
    }
    if (count) memcpy(entries, extra->entries, (size_t)count * sizeof(*entries));
    memset(used, 0, (size_t)total + 1);
    for (uint32_t i = 0; i < count; ++i)
        if (entries[i].id <= total) used[entries[i].id] = 1;
    uint32_t next = 1;
    for (uint32_t i = 0; i < catalog; ++i) {
        while (used[next]) ++next;
        used[next] = 1;
        if (i >= XR_LIR_ARRAY_CATALOG_COUNT - XR_LIR_ARRAY_BYTE_ROWS) {
            static const XrLirArrayOperation bytes[] = {XR_LIR_ARRAY_OP_COPY_STRING_BYTES,
                XR_LIR_ARRAY_OP_APPEND_BYTES, XR_LIR_ARRAY_OP_APPEND_BYTES,
                XR_LIR_ARRAY_OP_REPEAT_BYTES, XR_LIR_ARRAY_OP_REPEAT_BYTES};
            uint32_t byte_row = i - (XR_LIR_ARRAY_CATALOG_COUNT - XR_LIR_ARRAY_BYTE_ROWS);
            XrLirArrayOperation operation = bytes[byte_row];
            /* The second row of an operation takes a borrowed reference. */
            bool borrowed = byte_row && bytes[byte_row - 1] == operation;
            lir_array_catalog_signature(m, &parts[i], &entries[count + i], next, XR_LIR_U8, operation, borrowed);
            continue;
        }
        bool reference = i >= base_catalog && i < reference_end;
        uint32_t family;
        XrLirArrayOperation operation;
        if (i < base_catalog) {
            family = i / operations;
            operation = (XrLirArrayOperation)(i % operations + 1);
        } else if (reference) {
            family = (i - base_catalog) / 2;
            operation = (XrLirArrayOperation)(XR_LIR_ARRAY_OP_SET + (i - base_catalog) % 2);
        } else if (i < display_end) {
            family = i - reference_end;
            operation = XR_LIR_ARRAY_OP_DISPLAY;
        } else if (i < capacity_end) {
            family = (i - display_end) / 2;
            operation = (XrLirArrayOperation)(XR_LIR_ARRAY_OP_CAPACITY + (i - display_end) % 2);
        } else {
            family = i - capacity_end;
            operation = XR_LIR_ARRAY_OP_WITH_CAPACITY;
        }
        lir_array_catalog_signature(m, &parts[i], &entries[count + i], next, lir_array_elements[family], operation, reference);
    }
    uint32_t row = catalog, ordinal = 0;
    for (uint32_t t = 0; row < rows && t < m->type_count; ++t) {
        if (!m->types[t].inline_array_ordinal) continue;
        m->types[t].inline_array_ordinal = ++ordinal;
        XrLirType element = XR_LIR_TYPE_COUNT + t;
        uint32_t operation_count = lir_inline_array_operation_count(m, element);
        for (uint32_t op = 0; op < operation_count; ++op, ++row) {
            while (used[next]) ++next;
            used[next] = 1;
            XrLirArrayOperation operation = local_operations[op];
            if (operation == XR_LIR_ARRAY_OP_PUSH && !lir_inline_array_single_owner(m, element))
                operation = XR_LIR_ARRAY_OP_SET;
            lir_array_catalog_signature(m, &parts[row], &entries[count + row], next, element, operation, false);
        }
        if (!m->types[t].needs_inline_capacity) continue;
        while (used[next]) ++next;
        used[next] = 1;
        lir_array_catalog_signature(m, &parts[row], &entries[count + row], next, element, XR_LIR_ARRAY_OP_CAPACITY, false);
        ++row;
    }
    for (uint32_t family = 0; family < XR_LIR_ARRAY_TASK_FAMILIES; ++family) {
        if (!m->task_array_families[family]) continue;
        XrLirType element = lir_array_elements[XR_LIR_ARRAY_VALUE_FAMILIES + family];
        uint32_t operations_for_family = owned_count + (element == XR_LIR_TASK_I64);
        for (uint32_t op = 0; op < operations_for_family; ++op, ++row) {
            while (used[next]) ++next;
            used[next] = 1;
            lir_array_catalog_signature(m, &parts[row], &entries[count + row], next, element,
                op == owned_count ? XR_LIR_ARRAY_OP_TASK_ALL_I64 : owned_operations[op], false);
        }
    }
    for (uint32_t family = 0; family < sizeof(scalar) / sizeof(*scalar); ++family) {
        uint32_t values = scalar[family].count;
        if (!values) continue;
        for (uint32_t op = 0; op < values + ref_rows; ++op, ++row) {
            while (used[next]) ++next;
            used[next] = 1;
            bool reference = op >= values;
            XrLirArrayOperation operation = reference ?
                (XrLirArrayOperation)(XR_LIR_ARRAY_OP_SET + op - values) : scalar[family].operations[op];
            lir_array_catalog_signature(m, &parts[row], &entries[count + row], next, scalar[family].element, operation, reference);
        }
    }
    for (uint32_t t = 0; t < m->type_count; ++t) {
        XrLirType element = XR_LIR_TYPE_COUNT + t;
        const XrLirArrayOperation last[] = {XR_LIR_ARRAY_OP_PUSH, XR_LIR_ARRAY_OP_WITH_CAPACITY, XR_LIR_ARRAY_OP_VACATE};
        const bool wanted[] = {xr_lir_inline_array_row_append(m, element), m->types[t].needs_inline_with_capacity,
            m->types[t].needs_inline_vacate};
        for (uint32_t op = 0; op < sizeof(wanted) / sizeof(*wanted); ++op) {
            if (!wanted[op]) continue;
            while (used[next]) ++next;
            used[next] = 1;
            lir_array_catalog_signature(m, &parts[row], &entries[count + row], next, element, last[op], false);
            ++row;
        }
    }
    if (m->needs_string_vacate) {
        while (used[next]) ++next;
        used[next] = 1;
        lir_array_catalog_signature(m, &parts[row], &entries[count + row], next, XR_LIR_STRING, XR_LIR_ARRAY_OP_VACATE, false);
        ++row;
    }
    XR_CHECK(row == rows, "every required Array element has one catalog row per admitted operation");
    XrLirRegistry registry = {entries, total};
    XrLirStatus status = xr_lir_set_registry(m, &registry);
    for (uint32_t i = 0; status == XR_LIR_OK && i < rows; ++i)
        status = xr_lir_set_array_intrinsic(m, &parts[i].description);
    xr_free(entries); xr_free(used);
    if (parts != fixed) xr_free(parts);
    return status;
}

XR_FUNC XrLirStatus xr_lir_array_catalog_install(XrLirModule *m) {
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK) return status;
    status = lir_array_catalog(m, NULL);
    return status == XR_LIR_OK ? status : lir_fail(m, status);
}

XR_FUNC XrLirStatus xr_lir_array_module_create(const XrLirRegistry *extra, XrLirModule **output) {
    if (!output || *output) return XR_LIR_INVALID_ARGUMENT;
    XrLirModule *m = NULL;
    XrLirStatus status = xr_lir_module_create(NULL, &m);
    if (status == XR_LIR_OK) status = lir_array_catalog(m, extra);
    if (status != XR_LIR_OK) { xr_lir_module_destroy(m); return status; }
    *output = m;
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_array_shape_view(const XrLirModule *m, XrLirValue value,
    XrLirArrayShape *output) {
    if (output) *output = (XrLirArrayShape){0};
    if (!output || !xr_lir_module_is_readable(m) || value.module != m || !value.function ||
        value.function > m->function_count) return XR_LIR_INVALID_ARGUMENT;
    const XrLirFunctionData *f = &m->functions[value.function - 1];
    if (!value.id || value.id > f->value_count || !xr_lir_internal_array_type(f->values[value.id - 1].type))
        return XR_LIR_INVALID_ARGUMENT;
    output->element = f->values[value.id - 1].array_element;
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_set_held(XrLirModule *m, XrLirValue value) {
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK) return status;
    if (value.module != m || !value.function || value.function > m->function_count)
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    XrLirFunctionData *f = &m->functions[value.function - 1];
    if (!value.id || value.id > f->value_count) return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    XrLirValueData *v = &f->values[value.id - 1];
    if (!v->parameter || !v->block || (v->type != XR_LIR_STRING &&
        (v->type != XR_LIR_ARRAY || !xr_lir_array_holdable(v->array_element))))
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    v->held = true;
    return XR_LIR_OK;
}

XR_FUNC bool xr_lir_value_held(const XrLirModule *m, XrLirValue value) {
    if (!xr_lir_module_is_readable(m) || value.module != m || !value.function || value.function > m->function_count)
        return false;
    const XrLirFunctionData *f = &m->functions[value.function - 1];
    return value.id && value.id <= f->value_count && f->values[value.id - 1].held;
}

XR_FUNC XrLirStatus xr_lir_array_result_view(const XrLirModule *m, XrLirFunction function,
    XrLirArrayShape *output) {
    if (output) *output = (XrLirArrayShape){0};
    if (!output || !xr_lir_module_is_readable(m) || function.module != m || !function.id ||
        function.id > m->function_count) return XR_LIR_INVALID_ARGUMENT;
    output->element = m->functions[function.id - 1].array_result;
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_array_intrinsic_view(const XrLirModule *m, uint32_t id,
    XrLirArrayIntrinsic *output) {
    if (output) *output = (XrLirArrayIntrinsic){0};
    if (!output || !xr_lir_module_is_readable(m)) return XR_LIR_INVALID_ARGUMENT;
    uint32_t index = lir_array_intrinsic_index(m, id);
    if (index == UINT32_MAX) return XR_LIR_INVALID_ARGUMENT;
    if (m->array_intrinsics) *output = m->array_intrinsics[index];
    return XR_LIR_OK;
}

XR_FUNC XrLirType xr_lir_internal_array_result(const XrLirModule *m,
    const XrLirFunctionData *f, const XrLirInstructionView *v) {
    if (!xr_lir_internal_array_type(v->type)) return XR_LIR_TYPE_INVALID;
    if (v->op == XR_LIR_PROTECTED_SLOT_READ) return XR_LIR_I64;
    if (v->op == XR_LIR_CALL_NATIVE) return xr_lir_internal_native_result_element(v);
    if (v->op == XR_LIR_PARALLEL_MAP || v->op == XR_LIR_PARALLEL_PLAN_MAP) {
        uint32_t callback = v->op == XR_LIR_PARALLEL_PLAN_MAP ? 4u : 3u;
        XrLirCallableType mapper;
        if (v->operand_count != callback + 1 || !v->operands[callback] || v->operands[callback] > f->value_count ||
            xr_lir_callable_type_view(m, f->values[v->operands[callback] - 1].type, &mapper) != XR_LIR_OK)
            return XR_LIR_TYPE_INVALID;
        return mapper.result;
    }
    const XrLirValueData *input = v->operand_count && v->operands[0] && v->operands[0] <= f->value_count ?
        &f->values[v->operands[0] - 1] : NULL;
    if (input && v->op == XR_LIR_NULLABLE_UNWRAP && v->type == XR_LIR_ARRAY)
        return xr_lir_nullable_array_element(m, input->type);
    if (input && (v->op == XR_LIR_STATE_READ ||
        (v->op == XR_LIR_ARRAY_BORROW && input->type == XR_LIR_STATE_REF)))
        return input->state_reference.array_element;
    if (input && (v->op == XR_LIR_RECORD_FIELD || v->op == XR_LIR_CLASS_FIELD || v->op == XR_LIR_CLASS_TAKE)) {
        XrLirType row = input->type;
        const XrLirRecordField *fields = NULL;
        uint32_t count = 0;
        if (v->op != XR_LIR_RECORD_FIELD) row = xr_lir_field_host(m, row);
        if (!row || xr_lir_aggregate_fields(m, row, &fields, &count) != XR_LIR_OK || v->bits >= count)
            return XR_LIR_TYPE_INVALID;
        return fields[v->bits].array_element;
    }
    if (input && v->op == XR_LIR_SUM_GET) {
        const XrLirRecordField *fields = NULL; uint32_t field_count = 0;
        const XrLirSumVariant *variants = NULL; uint32_t variant_count = 0;
        if (!xr_lir_sum_variants(m, input->type, &fields, &field_count, &variants, &variant_count) ||
            v->bits >= field_count) return XR_LIR_TYPE_INVALID;
        if (fields[v->bits].type == XR_LIR_JSON_CONTAINER && xr_lir_json_scalar_type(m, input->type))
            return input->type;
        return fields[v->bits].array_element;
    }
    if ((v->op == XR_LIR_CALL || v->op == XR_LIR_INVOKE) && v->callee && v->callee <= m->function_count)
        return m->functions[v->callee - 1].array_result;
    if (v->op == XR_LIR_CALL_INDIRECT && input) {
        XrLirCallableType signature;
        if (xr_lir_callable_type_view(m, input->type, &signature) == XR_LIR_OK)
            return signature.result_element;
    }
    if (v->op == XR_LIR_CALL_INTRINSIC) {
        XrLirSliceIntrinsic slice;
        if (xr_lir_slice_intrinsic_view(m, v->intrinsic, &slice) == XR_LIR_OK &&
            slice.operation == XR_LIR_SLICE_OP_COPY) return slice.element;
        uint32_t index = lir_array_intrinsic_index(m, v->intrinsic);
        if (index == UINT32_MAX) return XR_LIR_TYPE_INVALID;
        const XrLirIntrinsic *entry = &m->intrinsics[index];
        if (xr_lir_map_is_snapshot(entry->operation) && xr_lir_map_intrinsic_valid(m, entry))
            return entry->operation == XR_LIR_MAP_OP_KEYS ? XR_LIR_STRING :
                xr_lir_map_value_type(m,entry->parameters[0]);
        return m->array_intrinsics ? m->array_intrinsics[index].result_element : XR_LIR_TYPE_INVALID;
    }
    if (v->op == XR_LIR_OWNER_EMPTY) return (XrLirType)v->bits;
    /* A joined Thread's Array has the element its handle family names. */
    if (input && v->op == XR_LIR_THREAD_JOIN && input->type == XR_LIR_TASK_ARRAY_I64) return XR_LIR_I64;
    if (input && (v->op == XR_LIR_CELL_NEW || xr_lir_cell_load(v->op) || v->op == XR_LIR_ARRAY_RETAIN ||
        v->op == XR_LIR_ARRAY_BORROW || v->op == XR_LIR_ARRAY_REF_READ || v->op == XR_LIR_ARRAY_HOLD ||
        v->op == XR_LIR_ARRAY_UNHOLD || v->op == XR_LIR_PARAMETER_ADOPT))
        return input->array_element;
    return XR_LIR_TYPE_INVALID;
}

XR_FUNC const XrLirArrayIntrinsic *xr_lir_internal_array_intrinsic(const XrLirModule *m,
    uint32_t id) {
    uint32_t index = lir_array_intrinsic_index(m, id);
    return index != UINT32_MAX && m->array_intrinsics && m->array_intrinsics[index].id ?
        &m->array_intrinsics[index] : NULL;
}
