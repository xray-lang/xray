/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_value.h - Owned values and independently lived string allocation domains
 *
 * KEY CONCEPT:
 *   Explicit copy and drop preserve value semantics across execution boundaries.
 */
#ifndef XXIR_VALUE_H
#define XXIR_VALUE_H
#include "../types/xty_id.h"
#include "../shared/xr_value_status.h"

#define XR_XIR_VALUE_ABI_VERSION 31u
typedef struct XrXirValue {
    uint32_t type, reserved;
    int64_t payload;
} XrXirValue;
typedef struct XrXirDomain XrXirDomain;
typedef struct XrXirTypeArena XrXirTypeArena;

XR_FUNC void xr_xir_domain_drop(XrXirDomain *domain);
/* Self-validation does not grant permission to execute an escaped function. */
XR_FUNC bool xr_xir_value_valid(const XrXirValue *value);
XR_FUNC bool xr_xir_value_argument(const XrXirValue *value, const XrXirTypeArena *arena, XrXirType type);
/* Recover the actual carrier type from trusted compact storage, then apply
 * ordinary expected-type admission. Canonical Error storage keeps its erased
 * view over the unchanged concrete enum. Failure preserves output. */
XR_FUNC bool xr_xir_value_from_payload(const XrXirTypeArena *arena,XrXirType expected,
    int64_t payload,XrXirValue *output);
XR_FUNC const XrXirTypeArena *xr_xir_value_arena(const XrXirValue *value);
/* Copy/new outputs must be canonical unit handles. Native pointers are trusted. */
XR_FUNC XrXirValueStatus xr_xir_value_copy(const XrXirValue *source, XrXirValue *output);
XR_FUNC void xr_xir_value_drop(XrXirValue *value);
XR_FUNC XrXirValueStatus xr_xir_string_new(XrXirDomain *domain, const char *bytes,
                                         size_t length, XrXirValue *output);
XR_FUNC XrXirValueStatus xr_xir_string_append(XrXirValue *destination, const XrXirValue *suffix);
XR_FUNC bool xr_xir_string_view(const XrXirValue *value, const char **bytes, size_t *length);
XR_FUNC bool xr_xir_string_runes(const XrXirValue *value, size_t *count);
XR_FUNC XrXirValueStatus xr_xir_string_length(const XrXirValue *value, int64_t *length);
XR_FUNC bool xr_xir_string_equal(const XrXirValue *left, const XrXirValue *right, bool *equal);
/* Complete UTF-8 byte order; failure preserves output and owns no storage. */
XR_FUNC bool xr_xir_string_compare(const XrXirValue *left, const XrXirValue *right, int *output);
XR_FUNC bool xr_xir_string_contains(const XrXirValue *value, const XrXirValue *pattern, bool *result);
XR_FUNC bool xr_xir_string_starts_with(const XrXirValue *value, const XrXirValue *pattern, bool *result);
XR_FUNC bool xr_xir_string_ends_with(const XrXirValue *value, const XrXirValue *pattern, bool *result);
XR_FUNC XrXirValueStatus xr_xir_string_index_of(const XrXirValue *value,
    const XrXirValue *pattern, int64_t start, int64_t *result);
XR_FUNC XrXirValueStatus xr_xir_string_last_index_of(const XrXirValue *value,
    const XrXirValue *pattern, int64_t *result);
XR_FUNC void xr_xir_owned_slot_clear(void *frame, uint32_t offset);
XR_FUNC XrXirValueStatus xr_xir_owned_slot_copy(void *frame, uint32_t offset, const XrXirTypeArena *arena,
                                                XrXirType type, int64_t payload);
XR_FUNC void xr_xir_owned_slot_move(void *frame, uint32_t offset, XrXirValue *owned);
typedef struct XrXirFunctionBinding {
    void *owner;
    void (*release)(void *owner);
    uint32_t entry;
    const XrXirValue *captures;
    uint32_t capture_count;
} XrXirFunctionBinding;
/* The caller validates a live execution gate; pointer equality is not authority.
 * During this callback the admission arena names the actual function owner.
 * The callback must authenticate the current compiler execution and reject
 * foreign binding owners. Context and Domain are unchanged; the receiving arena is restored before callback return escapes. */
typedef XrXirValueStatus (*XrXirFunctionAdmission)(void *context,
    const XrXirFunctionBinding *binding, XrXirType type);
typedef struct XrXirValueAdmission {
    const XrXirTypeArena *arena;
    XrXirDomain *domain;
    XrXirFunctionAdmission function;
    void *context;
    uint64_t scratch_bytes;
} XrXirValueAdmission;
/* Strict scalar range. A proper substring owns receiving-domain storage;
 * invalid ranges preserve the required Unit output and return BOUNDS. */
XR_FUNC XrXirValueStatus xr_xir_string_slice(const XrXirValue *receiver,
    int64_t start, int64_t end, XrXirValueAdmission *admission, XrXirValue *output);

/* Owned immutable String operations publish only complete receiving values. */
XR_FUNC XrXirValueStatus xr_xir_string_copy_bytes(const XrXirValue *receiver,
    XrXirType array_type, XrXirValueAdmission *admission, XrXirValue *output);
XR_FUNC XrXirValueStatus xr_xir_string_replace(const XrXirValue *receiver,
    const XrXirValue *search, const XrXirValue *replacement, bool all,
    XrXirValueAdmission *admission, XrXirValue *output);

/* A derived String belongs to the receiving admission Domain. */
XR_FUNC XrXirValueStatus xr_xir_string_slot_concat(void *frame, uint32_t offset,
    XrXirValueAdmission *admission, int64_t left, int64_t right);
/* Admission validates every value. */
XR_FUNC XrXirValueStatus xr_xir_value_admit(const XrXirValue *value, XrXirType type,
                                           XrXirValueAdmission *admission);
/* Successful construction takes the binding lease; failures leave it with the caller. */
XR_FUNC XrXirValueStatus xr_xir_function_new(XrXirDomain *domain, XrXirTypeArena *arena,
    XrXirType type, const XrXirFunctionBinding *binding, XrXirValueAdmission *admission,
    XrXirValue *output);
XR_FUNC const XrXirFunctionBinding *xr_xir_function_binding(const XrXirValue *value);
XR_FUNC XrXirValueStatus xr_xir_cell_new(XrXirDomain *domain, XrXirTypeArena *arena,
    XrXirType type, const XrXirValue *initial, XrXirValueAdmission *admission,
    XrXirValue *output);
XR_FUNC bool xr_xir_cell_in_domain(const XrXirValue *cell, XrXirDomain *domain);
#endif // XXIR_VALUE_H
