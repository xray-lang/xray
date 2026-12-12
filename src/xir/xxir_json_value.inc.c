/* Copyright (c) 2026 Xinglei Xu. MIT License. */

static XrXirValueStatus json_value_construct(const XrXirValue *member,
    XrXirValueAdmission *admission, XrXirValue *output) {
    if (!admission || !admission->domain || !admission->arena || !admission_domain_current(admission) || !unit_value(output))
        return XR_XIR_VALUE_BAD_ARGUMENT;
    XrXirTypeArena *arena = (XrXirTypeArena *)admission->arena;
    XrXirJsonArm arm = XR_XIR_JSON_NULL_ARM;
    XrXirValueStatus status = XR_XIR_VALUE_OK;
    if (member) {
        XrXirType type = (XrXirType)member->type;
        arm = xr_xir_json_inject_arm(xr_xir_compile_type_arena_types(arena), type);
        if (arm == XR_XIR_JSON_ARM_COUNT ||
            ((arm == XR_XIR_JSON_ARRAY_ARM || arm == XR_XIR_JSON_OBJECT_ARM) &&
             xr_xir_value_arena(member) != arena))
            return XR_XIR_VALUE_BAD_ARGUMENT;
        status = xr_xir_value_admit(member, type, admission);
        if (status != XR_XIR_VALUE_OK) return status;
    }
    if (!admission_is_compile(admission)) {
        if (!admission->work || !xr_xir_domain_work(admission->domain, 1)) return XR_XIR_VALUE_LIMIT;
        --admission->work;
    }
    size_t bytes = sizeof(XirNominalValue) + (member ? sizeof(XrXirValue) : 0);
    XirNominalValue *box = (XirNominalValue *)value_allocate(admission->domain, arena, XR_XIR_JSON_VALUE,
        XIR_OBJECT_JSON_VALUE, bytes, &status);
    if (!box) return status;
    box->variant = (uint32_t)arm;
    box->count = member != NULL;
    box->fields = member ? (XrXirValue *)(box + 1) : NULL;
    if (member) {
        *box->fields = (XrXirValue){0};
        status = xr_xir_value_copy(member, box->fields);
        if (status != XR_XIR_VALUE_OK) {
            constructed_discard(&box->object, bytes);
            return status;
        }
    }
    xr_xir_value_object_publish(&box->object);
    XrXirValue result = {XR_XIR_JSON_VALUE, 0, 0};
    memcpy(&result.payload, &box, sizeof(box));
    *output = result;
    return XR_XIR_VALUE_OK;
}

XR_FUNC XrXirValueStatus xr_xir_json_value_new(const XrXirValue *member,
    XrXirValueAdmission *admission, XrXirValue *output) {
    xr_xir_value_graph_begin();
    XrXirValueStatus status = json_value_construct(member, admission, output);
    xr_xir_value_graph_end();
    return status;
}

XR_FUNC XrXirValueStatus xr_xir_json_value_arm(const XrXirValue *value,
    const XrXirTypeArena *arena, XrXirJsonArm *arm) {
    if (!arm) return XR_XIR_VALUE_BAD_ARGUMENT;
    xr_xir_value_graph_begin();
    bool valid = xr_xir_value_argument(value, arena, XR_XIR_JSON_VALUE);
    if (valid) *arm = (XrXirJsonArm)((const XirNominalValue *)object_pointer(value))->variant;
    xr_xir_value_graph_end();
    return valid ? XR_XIR_VALUE_OK : XR_XIR_VALUE_BAD_ARGUMENT;
}

XR_FUNC XrXirValueStatus xr_xir_json_value_number(const XrXirValue *value,
    const XrXirTypeArena *arena, XrXirType family, XrXirValue *output) {
    if ((family != XR_XIR_I64 && family != XR_XIR_F64) || !unit_value(output))
        return XR_XIR_VALUE_BAD_ARGUMENT;
    xr_xir_value_graph_begin();
    bool valid = xr_xir_value_argument(value, arena, XR_XIR_JSON_VALUE);
    if (valid) {
        const XirNominalValue *box = (const XirNominalValue *)object_pointer(value);
        valid = box->count == 1 && box->fields[0].type == (uint32_t)family;
        if (valid) *output = box->fields[0];
    }
    xr_xir_value_graph_end();
    return valid ? XR_XIR_VALUE_OK : XR_XIR_VALUE_BAD_ARGUMENT;
}
