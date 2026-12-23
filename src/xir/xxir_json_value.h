/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Common owned values for the canonical JSON domain.
 */
#ifndef XXIR_JSON_VALUE_H
#define XXIR_JSON_VALUE_H
#include "xxir_type_arena.h"
#include "../types/xty_json_domain.h"

/* A missing member constructs JSON Null. An explicit Unit is invalid. */
XR_FUNC XrXirValueStatus xr_xir_json_value_new(const XrXirValue *member,
    XrXirValueAdmission *admission, XrXirValue *output);
XR_FUNC XrXirValueStatus xr_xir_json_value_arm(const XrXirValue *value,
    const XrXirTypeArena *arena, XrXirJsonArm *arm);
/* Copy the exact scalar arm into an empty slot, retaining a string owner. */
XR_FUNC XrXirValueStatus xr_xir_json_value_scalar(const XrXirValue *value,
    const XrXirTypeArena *arena, XrXirType family, XrXirValue *output);
#endif // XXIR_JSON_VALUE_H
