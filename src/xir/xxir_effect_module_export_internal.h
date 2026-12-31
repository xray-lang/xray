/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_module_export_internal.h - Owned numeric module effect projection
 */
#ifndef XXIR_EFFECT_MODULE_EXPORT_INTERNAL_H
#define XXIR_EFFECT_MODULE_EXPORT_INTERNAL_H
#include "xxir_effects.h"
#include "xxir_effect_input_internal.h"

typedef enum XirModuleEffectTermKind {
    XIR_MODULE_EFFECT_SLOT, XIR_MODULE_EFFECT_CALLBACK, XIR_MODULE_EFFECT_CAPTURE,
    XIR_MODULE_EFFECT_UNKNOWN, XIR_MODULE_EFFECT_FIELD, XIR_MODULE_EFFECT_PARAMETER
} XirModuleEffectTermKind;
typedef struct XirModuleEffectSpan { size_t first, count; } XirModuleEffectSpan;

/* Calling CALLBACK(callback_parameter) while an entry loan from PARAMETER or
 * CAPTURE(loan_parameter) is live requires its actual environment's writes to
 * be apart from that loan. Both ordinals include the physical capture prefix.
 * This symbolic relation is a caller obligation, never an empty WRITE fact or
 * a grant to invoke an unknown callable. Only readonly Slice loans and
 * nonescaping callable parameters participate in the initial protocol. */
typedef struct XirModuleCallbackLoan {
    uint32_t callback_parameter;
    XirModuleEffectTermKind loan_kind;
    uint32_t loan_parameter;
} XirModuleCallbackLoan;
typedef struct XirModuleEffectTerm {
    XirModuleEffectTermKind kind;
    uint32_t identity;
} XirModuleEffectTerm;
typedef struct XirModuleEffectFunction {
    uint32_t module, parameter_count, capture_count;
    /* Physical READ formal, or UINT32_MAX without a proved Slice lender. */
    uint32_t result_parameter;
    XirModuleEffectSpan write, callback_loans;
} XirModuleEffectFunction;
typedef struct XirModuleEffectExportView {
    const XirModuleEffectFunction *functions;
    const XirModuleEffectTerm *terms;
    const XirModuleCallbackLoan *callback_loans;
    uint32_t function_count, slot_count;
    size_t term_count, callback_loan_count;
    /* False means this input did not request module equations. Empty spans in
     * that case are unavailable facts, never proof of an empty WRITE set. */
    bool module_access_complete;
    bool callback_loans_complete;
} XirModuleEffectExportView;
typedef struct XirModuleEffectExport XirModuleEffectExport;

/* Copy only completed equations from this exact immutable input. Terms stay
 * symbolic, including unknowns; absence is never a substitute for an unknown
 * write. This projection grants no call, origin, loan or mutation permission.
 * Access sets and all origin chains stay with the producer. The detached
 * terms cover writes only. A Slice return carries its checked formal ordinal.
 * Lower reads dependencies and slot owners from the verified declarations.
 * Function rows use the actual Artifact directory, including specialized
 * instances relocated from their retained Source derivation. Parameter and
 * State identities keep that producer's physical ordinals. Diagnostic witnesses
 * stay with their Checked equations. Lower relocates modules, slots and
 * functions before publishing the receiving facts.
 * No Effects, descriptor-pool, construction or AST pointer survives the call.
 * Failure preserves an empty output; the independent owner survives all
 * producer retirement, with its charged allocations retaining their ledger. */
XR_FUNC XrXirStatus xir_effects_module_export_copy(const XrXirArtifact *, XirModuleEffectExport **empty);
XR_FUNC XrXirStatus xir_effects_module_export_view(const XirModuleEffectExport *, XirModuleEffectExportView *);
XR_FUNC void xir_effects_module_export_free(XirModuleEffectExport *);

/* Projection for one selected executable. A generator yield parks only
 * the producer. The caller supplies cancellation points other than pulls,
 * including selected dispatch targets and test deadlines. An empty plan
 * grants no synchronous proof. Query only the same Checked artifact and
 * selected program, with zero-based specialized function and instruction
 * indices. Release waits with xr_compile_resources_free. */
typedef struct XirIteratorPlan {
    uint8_t *waits;
    size_t type_count;
    bool complete, cleanups;
} XirIteratorPlan;
typedef bool (*XirLocalWait)(const void *context, uint32_t function, uint32_t instruction);
XR_FUNC XrXirStatus xir_effects_iterator_plan(const XrXirArtifact *, const uint32_t *selected,
    uint32_t count, XirLocalWait local, const void *context, XirIteratorPlan *empty);
XR_FUNC bool xir_effects_iterator_waits(const XrXirArtifact *, const XirIteratorPlan *,
    uint32_t function, uint32_t instruction);

/* Source verifies the live Checked template before and after projecting
 * its declarations. These queries return only numeric facts. The expected
 * Slice lender is a zero-based parameter index, or UINT32_MAX for no loan.
 * Pass an empty list to receive the synchronous callback obligations,
 * released with xr_compile_resources_free. With no list, require none.
 * Failure leaves both destinations unchanged. */
typedef enum XirInterfaceSuspension {
    XIR_INTERFACE_SYNC, XIR_INTERFACE_MAY_SUSPEND, XIR_INTERFACE_BY_CALLBACK
} XirInterfaceSuspension;
/* What a call asks of a callback that it does not keep. */
typedef enum XirInterfaceCallback {
    XIR_INTERFACE_CALLBACK_FREE,     /* it is never called */
    XIR_INTERFACE_CALLBACK_FOLLOWED, /* the call waits if the callback does */
    XIR_INTERFACE_CALLBACK_SYNC      /* it must never wait */
} XirInterfaceCallback;
typedef struct XirInterfaceLoans {
    XirModuleCallbackLoan *items;
    uint32_t count;
} XirInterfaceLoans;
XR_FUNC XrXirStatus xir_effects_interface_contract(const XrXirArtifact *, uint32_t function,
    uint32_t slice_lender, XirInterfaceLoans *loans, XirInterfaceSuspension *output);
XR_FUNC XrXirStatus xir_effects_interface_callback(const XrXirArtifact *, uint32_t function,
    uint32_t parameter, XirInterfaceCallback *output);
/* Invocation of the value selected by a nonescaping default, separate from
 * the helper's own evaluation. The default binding must be checked first. */
XR_FUNC XrXirStatus xir_effects_interface_default_callback(const XrXirArtifact *, uint32_t helper,
    bool *may_suspend);
#endif
