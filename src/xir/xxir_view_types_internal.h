/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_view_types_internal.h - Borrowed descriptor and signature restrictions
 *
 * KEY CONCEPT:
 *   Type shape restricts storage but never proves a live borrow or its origin.
 */
#ifndef XXIR_VIEW_TYPES_INTERNAL_H
#define XXIR_VIEW_TYPES_INTERNAL_H
#include "xxir.h"
#include "../types/xty_pool.h"
#include "../types/xty_view.h"
#include "../types/xty_view_internal.h"
#include "xxir_effect_input_internal.h"
#include "xxir_operand_roles.h"

/* What the declaration of FUNCTION says about the source of the view that it
 * returns. CAPTURES is what a closure has in front of its parameters. */
static inline XrXirViewSignature xir_function_view_signature(const XrXirModule *module,uint32_t function,uint32_t captures) {
    const XrXirFunction *body=&module->functions[function];
    const XrXirFunctionIdentity *identity=module->declarations?&module->declarations->functions[function]:NULL;
    const bool method=identity && identity->method_kind==XR_XIR_READ_METHOD;
    return (XrXirViewSignature){body->parameters,method?identity->capture_count:captures,body->parameter_count,method,
        view_pointer_result(module->types,body->result)};
}
/* The parameter that the Slice which FUNCTION returns borrows from, counted
 * with what a closure captures, or UINT32_MAX for any other result. */
static inline uint32_t xir_function_view_lender(const XrXirModule *module,const uint8_t *flags,uint32_t function) {
    const XrXirFunction *body=&module->functions[function];
    const XrXirFunctionIdentity *identity=&module->declarations->functions[function];
    const XrXirTypeNode *result=xr_xir_type_node(module->types,body->result);
    if (!result || result->kind!=XR_XIR_TYPE_SLICE || identity->native_callable) return UINT32_MAX;
    uint32_t sources;
    const uint32_t source=xir_view_result_source(module->types,flags,
        xir_function_view_signature(module,function,identity->capture_count),&sources);
    return sources==1 ? source : UINT32_MAX;
}
/* Whether a value of TYPE can lend a part of itself and has no identity: then
 * what counts is the place that it was read from. A type parameter can stand
 * for a struct. */
static inline bool xir_view_part_of_place(const XrXirTypes *types,XrXirType type) {
    return xr_xir_type_is_struct(types,type) || xr_xir_type_is_parameter(type);
}
/* The value that lends the view of a call which goes by a function type or by
 * an interface method: an argument, or the object that the method is called on.
 * XR_XIR_VIEW_UNBOUND and XR_XIR_VIEW_NO_SOURCE stand for themselves. */
static inline XrXirStatus xir_view_lending_value(const XrXirModule *module,const uint8_t *flags,const XrXirFunction *body,
    const XrXirInstruction *call,uint32_t *value) {
    const bool requirement=xr_xir_op_is_requirement(call->op);
    const uint32_t reference=(uint32_t)call->immediate;
    const XrXirType type=requirement ? module->types->interfaces->
            declarations[xr_xir_required_interface(call)].methods[xr_xir_required_member(call)].signature :
        xr_xir_operand_type(body,reference);
    const XrXirTypeNode *signature=xr_xir_callable_signature(module->types,type);
    uint32_t source=XR_XIR_VIEW_NO_SOURCE;
    const XrXirStatus status=signature ? xir_view_return_candidate(module->types,flags,signature,&source) : XR_XIR_BAD_TYPE;
    *value=source;
    if (status!=XR_XIR_OK || source==XR_XIR_VIEW_NO_SOURCE || source==XR_XIR_VIEW_UNBOUND) return status;
    if (requirement) source=source==XR_XIR_VIEW_OF_RECEIVER ? 0 : source+1u;
    else if (source==XR_XIR_VIEW_OF_RECEIVER) {
        if (reference<body->parameter_count) return XR_XIR_BAD_TYPE;
        const XrXirInstruction *method=&body->instructions[reference-body->parameter_count];
        if (method->op!=XR_XIR_CLASS_METHOD_REF) return XR_XIR_BAD_TYPE;
        *value=method->args[0];return XR_XIR_OK;
    }
    if (source>=call->args[1]) return XR_XIR_BAD_STRUCTURE;
    *value=body->operands[call->args[0]+source];return XR_XIR_OK;
}
/* Requires complete ordinary function structure, type and SSA checks. Replays
 * actual signatures, capture bindings and every returned borrowed leaf.
 * This proves input provenance only, never moves, liveness or access authority. */
XR_FUNC XrXirStatus xir_compile_view_return_origins_verified(const XrXirCompileContext *context,XirEffectInput input, XrXirDiagnostic *diagnostic);
/* Requires ordinary type, structure and SSA admission. Independently checks
 * Shared/Mut owner availability after END, logical affine transfers and PHIs.
 * Shared copies retain independent owners; calls temporarily borrow inputs.
 * This grants neither root/NLL permissions nor executable move semantics. */
XR_FUNC XrXirStatus xir_compile_view_affine_verified(const XrXirCompileContext *context,
    const XrXirModule *module, XrXirDiagnostic *diagnostic);
struct XrXirEffects;
/* Solves availability with point-specific callable loans after private semantic
 * collection. Ordinary type, SSA and origin admission precedes this consumer. */
XR_FUNC XrXirStatus xir_compile_view_affine_loans_verified(const XrXirCompileContext *,
    const XrXirModule *, const struct XrXirEffects *, XrCompileRequestControl *, XrXirDiagnostic *);
/* Requires ordinary structure and type admission. Return origins and boundary
 * types precede private numeric collection. Availability, live intervals and
 * access obligations consume that owner before any checked publication. */
XR_FUNC XrXirStatus xir_compile_view_module_boundary_input(const XrXirCompileContext *context, XirEffectInput input, XrXirDiagnostic *diagnostic);
/* Complete ordinary Module and Construction checks precede the exact replay
 * of every callback reference and use; a signature alone grants no scope. */
XR_FUNC XrXirStatus xir_compile_buffer_scoped_callback(const XrXirCompileContext *context,
    XirEffectInput input,uint32_t function,bool *accepted);
/* Called after declaration and Construction verification. Replays the exact
 * native begin, actual callback reference and nonescaping view use; the normal
 * full function/CFG/root checks remain mandatory before publication. */
XR_FUNC XrXirStatus xir_compile_buffer_scoped_site(const XrXirCompileContext *context,
    XirEffectInput input,uint32_t function,uint32_t instruction,bool *accepted);
#endif // XXIR_VIEW_TYPES_INTERNAL_H
