/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_implementation_verify.h - Authenticated interface witness lookup
 *
 * KEY CONCEPT:
 *   Witness targets belong to the declaring module while substituted arguments
 *   borrow the independently verified receiver pool.
 */
#ifndef XXIR_IMPLEMENTATION_VERIFY_H
#define XXIR_IMPLEMENTATION_VERIFY_H
#include "xxir.h"
#include "xxir_constraint_proof.h"
#include "xxir_implementation.h"
typedef struct XrXirWitnessRequest {
    const XrXirModule *declaration_module;
    XrXirType receiver;
    XrXirInterfaceApplication application;
    uint32_t member;
} XrXirWitnessRequest;
typedef struct XrXirWitness {
    uint32_t function;
    const XrXirType *arguments;
    uint32_t argument_count;
} XrXirWitness;
/* Where a failed implementations pass stopped, so a front end can point at
 * the class and method. nominal is the implementing declaration; record is
 * the implementation, or UINT32_MAX when two implementations of one nominal
 * clash; function is the bound method at fault, or UINT32_MAX. part says
 * which part of that method's signature disagrees with the requirement
 * (WHOLE for its kind, access, generics or effects), and member is the
 * parameter for PARAMETER. The first failure is kept. */
typedef struct XrXirImplementationSite {
    uint32_t nominal;
    uint32_t record;
    uint32_t function;
    XrXirConstraintSitePart part;
    uint32_t member;
} XrXirImplementationSite;
/* Requires descriptor/declaration shape admission. Reads signatures and
 * declaration facts only; function body/effect validation remains mandatory.
 * site may be NULL. */
XR_FUNC XrXirStatus xr_xir_compile_implementations_verify(const XrXirCompileContext *compile_context, const XrXirModule *module, XrXirImplementationSite *site);
/* Output arguments borrow the receiver pool. A nominal target is the public
 * READ of that exact implementor in the declaration module. No scratch type
 * IDs escape this operation. */
XR_FUNC XrXirStatus xr_xir_compile_witness_resolve(const XrXirCompileContext *compile_context, const XrXirProofContext *context, const XrXirWitnessRequest *request, XrXirWitness *output);
/* Synchronously borrowed control never enters the returned witness. */
XR_FUNC XrXirStatus xir_compile_witness_resolve_controlled(const XrXirCompileContext *context,
    const XrXirProofContext *proof,const XrXirWitnessRequest *request,XrXirWitness *output,
    XrCompileRequestControl *control);
/* Requires a fully admitted Closed module. Prove that a requirement or a choice
 * by type leads to exactly this body, before lowering a call outside the
 * imports of the template. */
XR_FUNC XrXirStatus xir_chosen_call_authorized(const XrXirCompileContext *context,
    const XrXirModule *module, uint32_t caller, uint32_t instruction, uint32_t callee, bool *authorized);
/* A private specialization can use the permission of its checked source
 * declaration only at the corresponding direct call. */
XR_FUNC XrXirStatus xir_instance_call_visibility(const XrXirModule *module,
    uint32_t caller, uint32_t instruction, uint32_t target, bool *authorized);
#endif // XXIR_IMPLEMENTATION_VERIFY_H
