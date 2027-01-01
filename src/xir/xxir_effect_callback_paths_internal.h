/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_callback_paths_internal.h - Fields that stay lent while a callback runs
 */
#ifndef XXIR_EFFECT_CALLBACK_PATHS_INTERNAL_H
#define XXIR_EFFECT_CALLBACK_PATHS_INTERNAL_H
#include "xxir_effects.h"
#include "xxir_effect_input_internal.h"

/* FUNCTION lends a class FIELD, see xir_class_field_identity, when it runs its callback
 * PARAMETER at INSTRUCTION. The function that a caller passes there must not get
 * to that field. */
typedef struct XirCallbackPath {
    uint32_t function, parameter, field, instruction;
} XirCallbackPath;

/* What goes against a path. */
typedef enum XirCallbackPathUse {
    XIR_CALLBACK_PATH_KEPT,
    XIR_CALLBACK_PATH_CALL,          /* a call passes a function that may change the field */
    XIR_CALLBACK_PATH_VALUE,         /* the function becomes a value, and no call of that can check */
    XIR_CALLBACK_PATH_OVERRIDE,      /* callers of the method that it overrides do not know */
    XIR_CALLBACK_PATH_IMPLEMENTATION /* neither do callers of the interface method */
} XirCallbackPathUse;
typedef struct XirCallbackPathFailure {
    XirCallbackPathUse use;
    XirCallbackPath path;
} XirCallbackPathFailure;

/* Checks every use of a function that lends a field to a callback. It follows the checks that
 * find such functions. */
XR_FUNC XrXirStatus xir_effects_callback_paths_verify_input(const XrXirCompileContext *, XirEffectInput,
    const XrXirEffects *, XrXirDiagnostic *);
/* What the last failed check found. */
XR_FUNC XrXirStatus xir_effects_callback_path_failure(const XrXirEffects *, XirCallbackPathFailure *output);
#endif // XXIR_EFFECT_CALLBACK_PATHS_INTERNAL_H
