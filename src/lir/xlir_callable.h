/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_callable.h - Exact owned signatures for ordinary function values
 *
 * KEY CONCEPT:
 *   A callable type owns its ordered physical signature. It grants no code
 *   address, environment lifetime, or authority to invoke a foreign owner.
 */
#ifndef XLIR_CALLABLE_H
#define XLIR_CALLABLE_H
#include "xlir_types.h"
#include "../shared/xr_param_mode.h"

enum {
    XR_LIR_CALLABLE_C_ABI = 2u,
    XR_LIR_CALLABLE_SENDABLE = 256u
};

typedef enum XrLirClosureStorage {
    XR_LIR_CLOSURE_FRAME, XR_LIR_CLOSURE_OWNED
} XrLirClosureStorage;

typedef struct XrLirCallableParameter {
    XrLirType type, array_element;
    XrParamMode mode;
    bool escaping;
} XrLirCallableParameter;

typedef struct XrLirFunctionCallableParameter {
    uint32_t parameter;
    XrLirCallableParameter contract;
} XrLirFunctionCallableParameter;

typedef struct XrLirCallableType {
    const XrLirCallableParameter *parameters;
    uint32_t parameter_count;
    XrLirType result, result_element;
    uint32_t result_lender; /* The one-based parameter that a Slice result borrows from, or zero. */
    uint32_t flags;
    bool throws;
    XrLirType error_type; /* Exact admitted nominal Error for a throwing contract. */
} XrLirCallableType;

typedef struct XrLirClosureTarget {
    XrLirType callable;
    uint32_t capture_count;
    bool state_capture;
    /* Its final ref borrows an actual local slot through same-task suspension. */
} XrLirClosureTarget;

/* A function value is an owner like any other managed value. A formal is the
 * exception, because the caller keeps what it names, and so is a FUNCTION_REF
 * into the frame of its own function. That one is used in place, unless it
 * captures nothing but State: then it only names code. FUNCTION_WEAKEN gives
 * what an owner names one more owner with a wider type. */

/* Construction copies the complete signature and preserves output on failure.
 * Constructed dependencies must already belong to this receiving module.
 * Throwing contracts can be interned and imported as metadata. A closed
 * subset can describe LIR values in an indirect Invoke; both backends must
 * independently admit a physical error ABI before execution.
 * Query slices borrow their module and never outlive it. */
XR_FUNC XrLirStatus xr_lir_callable_type(XrLirModule *, const XrLirCallableType *, XrLirType *);
XR_FUNC XrLirStatus xr_lir_callable_type_view(const XrLirModule *, XrLirType, XrLirCallableType *);
/* The function type of a value that is a function, or a function or null. Zero for any other type. */
XR_FUNC XrLirType xr_lir_held_callable(const XrLirModule *, XrLirType);
/* A value can forget that it is Sendable. All other signature components,
 * including parameter modes, escape contracts and the C ABI bit, remain exact. */
XR_FUNC bool xr_lir_callable_accepts(const XrLirModule *, XrLirType expected, XrLirType actual);
/* This closed entry role has no captures or language-level hidden parameters. */
XR_FUNC bool xr_lir_assertion_entry_signature(const XrLirType *, uint32_t count, XrLirType result);
/* Physical callable thunks in this compatible signature family receive an
 * invocation source. Ordinary user thunks ignore it; their direct ABI is unchanged. */
XR_FUNC bool xr_lir_callable_invocation_source(const XrLirCallableType *);
/* Captures are the declaration's ordered prefix. A hidden State parameter,
 * when present, remains its final parameter and is bound by the environment.
 * Setting this metadata never turns an ordinary function ID into a value. */
XR_FUNC XrLirStatus xr_lir_set_closure_target(XrLirModule *, XrLirFunction, XrLirClosureTarget);
XR_FUNC XrLirStatus xr_lir_closure_target_view(const XrLirModule *, XrLirFunction, XrLirClosureTarget *);

#endif // XLIR_CALLABLE_H
