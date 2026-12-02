/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Canonical arm ordinals for the compiler-owned JSON value domain.
 */
#ifndef XR_JSON_ARMS_H
#define XR_JSON_ARMS_H
typedef enum XrXirJsonArm {
    XR_XIR_JSON_NULL_ARM, XR_XIR_JSON_BOOL_ARM, XR_XIR_JSON_I64_ARM,
    XR_XIR_JSON_F64_ARM, XR_XIR_JSON_STRING_ARM, XR_XIR_JSON_ARRAY_ARM,
    XR_XIR_JSON_OBJECT_ARM, XR_XIR_JSON_ARM_COUNT
} XrXirJsonArm;
#endif
