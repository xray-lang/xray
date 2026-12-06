/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_json_encoding_shape.inc.c - Closed record projection for JSON encoding
 */

XR_FUNC XrXirStatus xir_json_encoding_record(const XrXirCompileContext *context, const XrXirTypes *types,
    XrXirType type, XrXirTypeDescription *record, uint32_t *flags) {
    if (!record || !flags) return XR_XIR_BAD_STRUCTURE;
    if (!xir_json_nominal_record(types, type)) return XR_XIR_UNSUPPORTED;
    XrXirTypeDescription description;
    XrXirStatus status = xr_xir_compile_type_description(context, types, type, &description);
    if (status != XR_XIR_OK) return status;
    uint32_t native = description.definition ? description.definition->native.native_id : description.identity->native.native_id;
    uint32_t policy = description.definition ? description.definition->flags : description.identity->flags;
    if (native || description.node->parameter_span) return XR_XIR_UNSUPPORTED;
    if (description.nominal_kind == XR_XIR_NOMINAL_CLASS) {
        if (!(policy & XR_XIR_NOMINAL_DERIVE_JSON) ||
            (policy & ~(XR_XIR_NOMINAL_DERIVE_JSON | XR_XIR_NOMINAL_FINAL | XR_XIR_NOMINAL_SENDABLE)))
            return XR_XIR_UNSUPPORTED;
    } else if (policy & ~(XR_XIR_NOMINAL_DERIVE_JSON | XR_XIR_NOMINAL_ALIGN_MASK | XR_XIR_NOMINAL_MODULE_LITERAL))
        return XR_XIR_UNSUPPORTED;
    if (description.field_count > XIR_JSON_RECORD_FIELD_LIMIT) return XR_XIR_BUDGET;
    *record = description;
    *flags = policy;
    return XR_XIR_OK;
}

typedef struct JsonEncodingCheck {
    const XrXirCompileContext *context;
    const XrXirTypes *types;
    XrCompileRequestControl *control;
    uint32_t remaining, rows;
} JsonEncodingCheck;

static XrXirStatus json_encoding_closed_type(JsonEncodingCheck *check, XrXirType type, unsigned depth) {
    if (type == XR_XIR_JSON_VALUE || type == XR_XIR_RUNE ||
        xr_xir_json_inject_arm(check->types, type) != XR_XIR_JSON_ARM_COUNT ||
        xr_xir_json_scalar_array_element(check->types, type) != XR_XIR_UNIT ||
        xir_json_encodable_scalar_map_element(check->types, type) != XR_XIR_UNIT) return XR_XIR_OK;
    if (!depth || !check->remaining) return XR_XIR_BUDGET;
    XrXirType payload = xr_xir_nullable_element(check->types, type);
    if (payload == XR_XIR_UNIT) payload = xir_json_composite_array_element(check->types, type);
    if (payload == XR_XIR_UNIT) payload = xir_json_record_map_element(check->types, type);
    if (payload != XR_XIR_UNIT) {
        --check->remaining;
        XrXirStatus status = xir_receive_step(check->control, &check->rows);
        return status == XR_XIR_OK ? json_encoding_closed_type(check, payload, depth - 1) : status;
    }
    const XrXirTypeNode *tuple = xr_xir_tuple_signature(check->types, type);
    const XrXirTypeNode *members = tuple ? tuple : xir_json_encoding_union(check->types, type);
    if (members) {
        if (members->parameter_span || !members->parameters || !members->parameter_count) return XR_XIR_UNSUPPORTED;
        if (members->parameter_count >= check->remaining) return XR_XIR_BUDGET;
        check->remaining -= 1 + members->parameter_count;
        for (uint32_t i = 0; i < members->parameter_count; ++i) {
            XrXirStatus status = xir_receive_step(check->control, &check->rows);
            if (status != XR_XIR_OK) return status;
            status = json_encoding_closed_type(check, members->parameters[i].type, depth - 1);
            if (status != XR_XIR_OK) return status;
        }
        return XR_XIR_OK;
    }
    XrXirTypeDescription record;
    uint32_t flags;
    XrXirStatus status = xir_json_encoding_record(check->context, check->types, type, &record, &flags);
    if (status != XR_XIR_OK) return status;
    if (record.field_count >= check->remaining) return XR_XIR_BUDGET;
    check->remaining -= 1 + record.field_count;
    for (uint32_t i = 0; i < record.field_count; ++i) {
        status = xir_receive_step(check->control, &check->rows);
        if (status != XR_XIR_OK) return status;
        XrXirFieldDescription field;
        status = xr_xir_compile_description_field(check->context, &record, i, &field);
        if (status != XR_XIR_OK) return status;
        XirJsonFieldAccess access = xir_json_encoding_field(flags, field.flags);
        if (access == XIR_JSON_FIELD_OMIT) continue;
        if (access == XIR_JSON_FIELD_DENY || !field.resolved) return XR_XIR_UNSUPPORTED;
        status = json_encoding_closed_type(check, field.type, depth - 1);
        if (status != XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xir_json_encoding_closed(XrXirCompileContext *context, const XrXirTypes *types,
    XrXirType type, XrXirType result, XrCompileRequestControl *control) {
    if (!context) return XR_XIR_BAD_STRUCTURE;
    /* Object projection is a closed encoding proof. An Encodable binder
     * alone also admits scalars, Nullable, and other non-object roots. */
    if (result != XR_XIR_JSON_VALUE && (!xr_xir_json_object_type(types, result) ||
        (!xr_xir_json_object_type(types, type) && !xir_json_nominal_record(types, type))))
        return XR_XIR_BAD_TYPE;
    /* Nested rows are projected into instructions per use. Bound expanded fields
     * as well as schema depth, including repeated use of a shared record type. */
    uint32_t budget = context->limits.instructions;
    if (budget > 65536) budget = 65536;
    JsonEncodingCheck check = {context, types, control, budget, 0};
    XrXirStatus status = json_encoding_closed_type(&check, type, XIR_JSON_ENCODING_DEPTH);
    context->limits.instructions -= budget - check.remaining;
    return status;
}
