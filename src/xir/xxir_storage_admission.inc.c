/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_storage_admission.inc.c - Storage is read with the types it was made with
 */
static XrXirValueStatus storage_admit(const XrXirValue *value, const XrXirValueAdmission *admission) {
    if (!admission_domain_current(admission) || !xr_xir_value_valid(value)) return XR_XIR_VALUE_BAD_ARGUMENT;
    if (!owned_carrier_type((XrXirType)value->type)) return XR_XIR_VALUE_OK;
    const XirObject *owner = object_pointer(value);
    return !owner->arena || owner->arena == admission->arena ? XR_XIR_VALUE_OK : XR_XIR_VALUE_BAD_ARGUMENT;
}
static XrXirValueStatus storage_place_admit(const XrXirValuePlace *place, const XrXirValueAdmission *admission) {
    if (!place || !place->payload || !admission_domain_current(admission) ||
        !xr_xir_type_is_array(xr_xir_compile_type_arena_types(admission->arena), place->type))
        return XR_XIR_VALUE_BAD_ARGUMENT;
    int64_t payload;
    memcpy(&payload, place->payload, sizeof(payload));
    XrXirValue value = {0};
    return xr_xir_value_from_payload(admission->arena, place->type, payload, &value) ?
        storage_admit(&value, admission) : XR_XIR_VALUE_BAD_ARGUMENT;
}
