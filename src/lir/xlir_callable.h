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
    XR_LIR_CALLABLE_NO_SUSPEND = 1u,
    XR_LIR_CALLABLE_C_ABI = 2u,
    /* Calling the value never fails, so the call needs no failure edge. A
     * value may forget this bit where a failing one is expected, never gain it. */
    XR_LIR_CALLABLE_NO_FAIL = 4u,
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
    uint32_t flags;
    bool throws;
    XrLirType error_type; /* Exact admitted nominal Error for a throwing contract. */
} XrLirCallableType;

typedef struct XrLirClosureTarget {
    XrLirType callable;
    uint32_t capture_count;
    bool state_capture;
    /* Its final ref borrows an actual local slot through same-task suspension. */
    bool scoped_class_ref;
} XrLirClosureTarget;

/* FUNCTION_SCOPE_ENTER borrows an optional parent scope operand and produces
 * a local scope handle. No parent means the current function activation.
 * FUNCTION_SCOPE_LEAVE consumes that scope and optionally keeps one Fn value
 * into its parent before retirement, producing that same exact Fn type.
 * FUNCTION_BIND receives an independent owner in its first scope operand;
 * its second operand and result have the same Fn type. bits names the local
 * binding identity, ordered by declaration within that scope. Scope handles
 * cannot be parameters, results or edge data. One BIND producer declares one
 * key in that scope. Updating a captured Cell keeps that Cell's own identity. */

/* Construction copies the complete signature and preserves output on failure.
 * Constructed dependencies must already belong to this receiving module.
 * Throwing contracts can be interned and imported as metadata. A closed
 * subset can describe LIR values in an indirect Invoke; both backends must
 * independently admit a physical error ABI before execution.
 * Query slices borrow their module and never outlive it. */
XR_FUNC XrLirStatus xr_lir_callable_type(XrLirModule *, const XrLirCallableType *, XrLirType *);
XR_FUNC XrLirStatus xr_lir_callable_type_view(const XrLirModule *, XrLirType, XrLirCallableType *);
/* Call operands can forget NoSuspend. All other signature components, including
 * parameter modes, escape contracts and the C ABI bit, remain exact. */
XR_FUNC bool xr_lir_callable_accepts(const XrLirModule *, XrLirType expected, XrLirType actual);
XR_FUNC bool xr_lir_class_callback_signature(const XrLirModule *, const XrLirCallableType *);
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
