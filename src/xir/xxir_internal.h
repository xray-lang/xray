/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_internal.h - Private ownership of immutable XIR artifacts
 *
 * KEY CONCEPT:
 *   Only checked stage transitions construct physical layout tables.
 */

#ifndef XXIR_INTERNAL_H
#define XXIR_INTERNAL_H

#ifndef XR_XIR_PARANOID
#define XR_XIR_PARANOID 0
#endif

#include "xxir.h"
#include "xxir_checked.h"
#include "xxir_checked_source_ranges.h"
#include "xxir_effects.h"
#include "xxir_effect_control_internal.h"
#include "xxir_execution_internal.h"
#include "xxir_effect_contract_internal.h"
#include "xxir_construction_internal.h"
#include "xxir_effect_input_internal.h"

/* Structural admission precedes this synchronous declaration-local body check. */
XR_FUNC XrXirStatus xir_compile_local_errors_verify(const XrXirCompileContext *context,
    const XrXirModule *module,XrXirDiagnostic *diagnostic);
XR_FUNC XrXirStatus xir_effects_local_errors_verify_input(const XrXirCompileContext *context,
    XirEffectInput input,const XrXirEffects *effects,XrXirDiagnostic *diagnostic);
/* slot names a lent module binding, field a lent class field (both UINT32_MAX
 * when the call conflicts with neither). view is 1 when the binding is lent as
 * a Slice, 2 as a MutSlice, 0 to a call by ref. A named place has the view that
 * its loan is, and says that the name was given `ref`. */
typedef struct XirModuleBorrowConflict {
    uint32_t slot, field, callee, access_function, access_instruction;
    uint8_t view;
    bool named, unknown, unknown_owner;
} XirModuleBorrowConflict;
XR_FUNC XrXirStatus xir_effects_module_borrow_site(const XrXirCompileContext *, const XrXirEffects *,
    const XrXirModule *, uint32_t, uint32_t, XirModuleBorrowConflict *);
/* What a view borrows from. known is false when a part of the answer is
 * missing; object says that a field of some object has the storage, and field
 * that the field asked for may be the one. */
typedef struct XirViewOrigin { bool known, object, field; } XirViewOrigin;
XR_FUNC XrXirStatus xir_effects_view_origin(const XrXirCompileContext *, const XrXirEffects *,
    const XrXirModule *, uint32_t function, uint32_t value, uint32_t field, XirViewOrigin *);
/* Whether the code that one call runs conflicts with a view that stays in use. */
XR_FUNC XrXirStatus xir_effects_view_call(const XrXirCompileContext *, const XrXirEffects *,
    const XrXirModule *, uint32_t function, uint32_t instruction, uint32_t value, XirModuleBorrowConflict *);
XR_FUNC XrXirStatus xir_effects_module_borrows_verify_input(const XrXirCompileContext *,
    XirEffectInput, const XrXirEffects *, XrXirDiagnostic *);

/* Requires verified source and type pools; proves function correspondence and instance closure. */
XR_FUNC XrXirStatus xr_xir_compile_provenance_functions_match(const XrXirCompileContext *compile_context, const XrXirModule *source, const XrXirModule *destination, const XrXirProvenance *instance, XrXirDiagnostic *diagnostic);
/* Complete current Source admission and correspondence use a genuine
 * same-call derivation. A raw entry constructs its owner; the private producer
 * borrow still repeats every field, type, contract and permission gate. */
XR_FUNC XrXirStatus xr_xir_compile_provenance_verify(const XrXirCompileContext *context,
    const XrXirModule *destination, const XrXirProvenance *instance,
    const XrXirEffects *source_effects,XrCompileRequestControl *control,XrXirDiagnostic *diagnostic);
XR_FUNC void xr_xir_compile_provenance_free(XrXirProvenance *provenance);
XR_FUNC XrXirStatus xr_xir_compile_provenance_copy(const XrXirCompileContext *compile_context,
    const XrXirProvenance *source, XrXirProvenance **output, XrCompileRequestControl *control);
/* Only the same specialization call supplies the fresh owning derivation.
 * Full Source verification and physical correspondence precede every copy. */
XR_FUNC XrXirStatus xr_xir_compile_provenance_copy_source_effects(const XrXirCompileContext *context,
    const XrXirProvenance *source, const XrXirEffects *source_effects, XrXirProvenance **output, XrCompileRequestControl *control);
XR_FUNC XrXirStatus xir_effects_source_body_match_input(const XrXirCompileContext *context, XirEffectInput input, const XrXirEffects *effects);
/* Exact Lowered fields are compared without allocating or running callbacks.
 * This supplies correspondence only; independent semantic proof remains required. */

/* These borrows are compare-only metadata of the same owned semantic input;
 * current same-ledger payload bounds precede canonical metadata traversal.
 * Bounds grant no effect proof. Callers must compare every current field
 * before publishing a Program. */

/* Metadata shape cannot authorize substitutions; the common owner derives facts. */
XR_FUNC XrXirStatus xir_effect_contract_shape_verify(const XrXirCompileContext *context,
    const XrXirModule *module);
/* Called only after an ordinary scalar direct/capture argument match BAD_TYPE.
 * This bounded candidate is not proof; the same-owner final gate derives it. */
XR_FUNC XrXirStatus xir_effect_call_binding_candidate(const XrXirCompileContext *context,
    const XrXirModule *module, uint32_t caller, uint32_t instruction, uint32_t parameter);
/* Synchronous readonly view of one fully checked current metadata generation.
 * The caller keeps both modules immutable for this traversal, discards this
 * borrow on mutation, and never publishes it as a permission or Source cache. */
typedef struct XirEffectIndirectBindings {
    const XrXirModule *module,*source;
    const XrXirProvenance *provenance;
} XirEffectIndirectBindings;
XR_FUNC XrXirStatus xir_effect_indirect_bindings_open(const XrXirCompileContext *,
    const XrXirModule *,XirEffectIndirectBindings *empty);
XR_FUNC XrXirStatus xir_effect_indirect_binding_candidate(const XrXirCompileContext *,
    const XirEffectIndirectBindings *,uint32_t caller,uint32_t instruction,uint32_t parameter);
typedef struct XirEffectCallableBound {
    const XrXirTypes *source, *destination;
    const XrXirType *arguments;
    uint32_t argument_count;
    XrXirType declared, actual;
} XirEffectCallableBound;
/* Outer callable bounds alone may weaken; all nested substitutions are exact.
 * This structural relation is not an effect-instance or permission proof. */
XR_FUNC XrXirStatus xir_effect_callable_bound_matches(const XrXirCompileContext *context,
    const XirEffectCallableBound *request);
/* Requires the real module's complete prior descriptor, generic-call,
 * binder/Unit-use and body admission. This helper does not reconstruct those
 * proofs from metadata. Definition-local structural matching of open callable
 * types: both pools
 * must be the authentic module pool; the function's full declaration context
 * supplies symbolic binder identities. This never proves execution authority
 * and cannot replace a real generic-call substitution vector. */
XR_FUNC XrXirStatus xir_effect_callable_bound_matches_definition(const XrXirCompileContext *context,
    const XrXirModule *module,uint32_t function,const XirEffectCallableBound *request);
/* These values borrow only the current verified effects owner. */
XR_FUNC const XrXirFunctionEffectContract *xir_effects_contract(
    const XrXirEffects *effects, uint32_t function);
/* A genuine Source constructor reads the previous completed derivation.
 * UINT32_MAX identifies a failure before the target was validated. Only a
 * successful read supplies the reference's contextual permissions. */
typedef struct XirEffectReference {
    XrXirStatus status;
    uint32_t target, mask;
} XirEffectReference;
XR_FUNC XirEffectReference xir_effects_construction_reference(const XrXirCompileContext *context,
    const XrXirEffects *effects, uint32_t functions, uint32_t function, uint32_t instruction, int64_t immediate);
/* Source emits only changed conversion metadata to its unpublished equations.
 * Closing consumes those changes on the same dependency owner. */
typedef struct XirEffectConversion {
    XrXirOp operation;
    uint32_t root_mask;
    bool may_suspend;
} XirEffectConversion;
XR_FUNC XrXirStatus xir_effects_construction_conversion(const XrXirCompileContext *,
    const XrXirEffects *,uint32_t function,uint32_t instruction,const XirEffectConversion *);
/* Takes the bounds that the types of BODY now set, for its parameters, its
 * values and what they hold. Facts with another source stay as recorded. */
XR_FUNC XrXirStatus xir_effects_construction_types(const XrXirCompileContext *,
    const XrXirEffects *,uint32_t function,const XrXirTypes *types,const XrXirFunction *body);
XR_FUNC XrXirStatus xir_effects_construction_close(const XrXirCompileContext *,
    const XrXirEffects *,XrCompileRequestControl *);
/* A ledger identity guard grants no source, type or execution proof. */
XR_FUNC bool xir_effects_context_matches(const XrXirCompileContext *context,
    const XrXirEffects *effects, uint32_t functions);
XR_FUNC XrXirStatus xir_effects_parameters_match_input(const XrXirCompileContext *context,
    XirEffectInput input, const XrXirEffects *effects);

/* Requires verified source and pools plus that source's freshly derived owner.
 * The actual origins and capture operands are correspondence, never authority. */
typedef struct XirEffectCaptureRequest {
    const XrXirModule *source;
    const XrXirTypes *types;
    const XrXirFunction *actual;
    const XrXirEffects *effects;
    const XrXirOrigin *caller, *target;
    uint32_t instruction;
    const XrXirOrigin *owners;
    uint32_t owner_count;
    const XrXirConstruction *construction;
    XrCompileRequestControl *control;
} XirEffectCaptureRequest;
typedef struct XirEffectCaptureBound { uint32_t flags; bool refined; } XirEffectCaptureBound;

typedef struct XirSourceFacts XirSourceFacts;

struct XrXirArtifact {
    XrXirModule module;
    XrXirConstruction *construction;
    XrXirCompileContext context;
    XrXirTarget target;
    XrXirFunctionLayout *layouts;
    XrXirCheckedPacket checked_packet;
    XirCheckedSourceRanges source_ranges;
    uint8_t checked_identity[32];
    XirSourceFacts *source_facts;
    XrXirEffects *checked_effects;
    XrXirEffects *program_final;
    uint32_t evaluation_only;
};

/* Raw XIR has no target facts. A bound owner cannot be consumed on a different target. */
static inline bool xir_artifact_accepts_target(const XrXirArtifact *artifact, const XrXirTarget *target) {
    return artifact && xr_xir_target_is_host(target) &&
        (xr_xir_target_unbound(&artifact->target) || xr_xir_target_equal(&artifact->target, target));
}

/* Purpose is a grammar fence, never a proof. Current full correspondence and
 * the unique evaluation root are independently verified on every operation. */
static inline bool xir_artifact_is_evaluation(const XrXirArtifact *artifact) {
    return artifact && (artifact->evaluation_only || xir_effect_evidence_is_evaluation(&artifact->module));
}
/* The private packet grammar cannot enter ordinary Checked transport or a
 * runtime Program. It owns the same complete current semantic field traversal. */
XR_FUNC XrXirStatus xir_evaluation_write(const XrXirArtifact *artifact,
    XrXirCheckedPacket *output,XrXirDiagnostic *diagnostic, XrCompileRequestControl *control);
XR_FUNC XrXirStatus xir_evaluation_read(const XrXirCompileContext *context,
    const void *bytes,size_t length,XrXirArtifact **output,XrXirDiagnostic *diagnostic, XrCompileRequestControl *control);

/* Immutable Source inputs are owned only by a genuine final Checked Template.
 * Acquisition repeats full current field/permission and independent terminal
 * proof on that same live ledger. The returned lifetime lease is no permission;
 * each later Artifact operation still performs its complete fresh admission. */
XR_FUNC XrXirStatus xir_source_facts_acquire(const XrXirArtifact *artifact,
    XirSourceFacts **output,XrXirDiagnostic *diagnostic, XrCompileRequestControl *control);
XR_FUNC void xir_source_facts_release(XirSourceFacts *facts);
XR_FUNC const XrXirEffects *xir_source_facts_effects(const XirSourceFacts *facts);
/* Only the private decoder calls this on its unpublished complete EOF owner. */
XR_FUNC XrXirStatus xir_source_facts_prepare_decoded(XrXirArtifact *artifact,
    XrXirDiagnostic *diagnostic, XrCompileRequestControl *control);
XR_FUNC XrXirStatus xir_effects_source_terminal_input(const XrXirCompileContext *context, XirEffectInput input, const XrXirEffects *effects);

/* Requires completed structural and type verification; never re-enters verification. */
XR_FUNC XrXirStatus xr_xir_compile_effects_infer_verified_input(const XrXirCompileContext *compile_context, XirEffectInput input, XrXirEffects **output);
XR_FUNC XrXirStatus xir_effects_lower_verified_input(const XrXirCompileContext *context,
    XirEffectInput input, const XrXirEffects *checked, XrXirEffects **output);
XR_FUNC XrXirStatus xir_effects_infer_lifetimes_input(const XrXirCompileContext *context,
    XirEffectInput input, XrXirEffects **output, XrXirDiagnostic *diagnostic);
struct XirStorageFlow;
struct XirViewNormalization;
/* The value of a function that was evaluated while the program compiled. */
typedef struct XirSettledValue {
    uint32_t function;
    XrXirType type;
    int64_t bits;
    const char *bytes; /* a string result only */
    size_t length;
} XirSettledValue;
/* A result that one instruction gives. */
static inline bool xir_settled_type(XrXirType type) {
    return type == XR_XIR_UNIT || type == XR_XIR_BOOL || type == XR_XIR_RUNE || type == XR_XIR_STRING ||
        xr_xir_type_is_integer(type) || xr_xir_float_bits(type);
}
/* Consumes nothing. The artifact is still private to its compilation. */
XR_FUNC XrXirStatus xir_artifact_settle(XrXirArtifact *artifact, const XirSettledValue *value);
/* Private construction preparation grants no artifact or execution authority. */
typedef struct XrXirRootRefiner {
    void *context;
    XrXirStatus (*update)(void *, const XrXirEffects *, bool *);
    /* The diagnostic consumer copies its presentation before the owner expires. */
    void (*explain)(void *, const XrXirModule *, const XrXirEffects *, const XrXirDiagnostic *);
    XrXirStatus (*begin)(void *, const XrXirEffects *);
    XrXirStatus (*observe)(void *, const XrXirModule *, uint32_t, uint32_t, const XrXirInstruction *);
    XrXirStatus (*points)(void *, const XirExecutionOwner *, struct XirStorageFlow *, bool, bool *);
    XrXirStatus (*prepare)(void *, const XirExecutionOwner *, struct XirStorageFlow *, const XirRestrictionReceiver *);
    /* Reads closed numeric equations before refinement and publication.
     * Neither borrowed module nor provisional semantic owner may escape. */
    XrXirStatus (*admit)(void *, const XrXirModule *, const XrXirEffects *, XrXirDiagnostic *);
} XrXirRootRefiner;
/* Ordinary admission precedes collection. Preparation owns numeric equations
 * and synchronous observer output, with no public effect facts yet. */
XR_FUNC XrXirStatus xir_effects_prepare_verified_input(const XrXirCompileContext *,
    XirEffectInput, const XrXirRootRefiner *, XrXirEffects **,XrXirDiagnostic *);
/* A finish consumes its private owner on every outcome. All Source callbacks
 * finish before a successful independent result becomes visible. */
XR_FUNC XrXirStatus xir_effects_finish_prepared_input(const XrXirCompileContext *,
    XirEffectInput, const XrXirRootRefiner *, XrXirEffects **, XrXirEffects **, XrXirDiagnostic *);
XR_FUNC XrXirStatus xir_effects_relocate_prepared(const XrXirCompileContext *,
    XrXirEffects *, const XrXirModule *, const struct XirViewNormalization *, XrCompileRequestControl *);
XR_FUNC XrXirStatus xir_effects_accept_view_normalization(const XrXirCompileContext *,
    XrXirEffects *, const XrXirModule *, const struct XirViewNormalization *, XrCompileRequestControl *);
XR_FUNC const XirExecutionOwner *xir_effects_prepared_execution(const XrXirEffects *);
XR_FUNC struct XirStorageFlow *xir_effects_prepared_storage(const XrXirEffects *);
XR_FUNC XrXirStatus xir_effects_defer_lifetime(const XrXirCompileContext *, XrXirEffects *,
    const XrXirDiagnostic *);
XR_FUNC bool xir_effects_declaration_open_dispatch(const XrXirEffects *effects, uint32_t function,
    uint32_t *origin, uint32_t *instruction);
/* Both outputs may be omitted when validating a row for a separate query. */
XR_FUNC XrXirStatus xir_checked_effect_row(const XrXirArtifact *, uint32_t,
    XrXirFunctionEffects *, XrXirRootEffects *);
/* Read suspension and its optional witness before or after publication.
 * A failed query leaves both destinations intact. */
XR_FUNC XrXirStatus xir_effects_declaration_read(const XrXirCompileContext *,
    const XrXirEffects *, uint32_t, XrXirFunctionEffects *, XrXirEffectWitness *);
/* Sets one row of XirInstructionEffect bits for each instruction. */
XR_FUNC XrXirStatus xir_effects_instructions_read(const XrXirCompileContext *context, XirEffectInput input,
    const XrXirEffects *effects, uint32_t function, uint8_t *facts);
XR_FUNC XrXirStatus xir_compile_task_arguments_verified(const XrXirCompileContext *, const XrXirModule *, uint32_t callee);
XR_FUNC XrXirStatus xir_compile_task_transfer_verified(const XrXirCompileContext *,
    const XrXirModule *, uint32_t, bool transfer);

XR_FUNC XrXirStatus xr_xir_compile_structure_verify_v2(const XrXirCompileContext *context,
    const XrXirModule *module, const XrXirConstruction *construction, XrXirDiagnostic *diagnostic);
/* Request pointers expire with these synchronous complete verifier calls. */
XR_FUNC XrXirStatus xir_compile_structure_verify_input(const XrXirCompileContext *context,
    XirEffectInput input,XrXirDiagnostic *diagnostic);
XR_FUNC XrXirStatus xir_compile_verify_effects_input(const XrXirCompileContext *context,
    XirEffectInput input,const XrXirEffects *effects,XrXirDiagnostic *diagnostic);
/* Source has admitted the body; language obligations consume its sole effect summary. */
XR_FUNC XrXirStatus xir_compile_check_effect_declarations(const XrXirCompileContext *context,
    XirEffectInput input,const XrXirEffects *effects,XrXirDiagnostic *diagnostic);
XR_FUNC XrXirStatus xir_compile_verify_source_effects_input(const XrXirCompileContext *context,
    XirEffectInput input,const XrXirEffects *effects,XrXirDiagnostic *diagnostic);
XR_FUNC XrXirStatus xir_compile_verify_raw_source_effects_input(const XrXirCompileContext *context,
    XirEffectInput input,const XrXirEffects *effects,XrXirDiagnostic *diagnostic);
XR_FUNC XrXirStatus xir_compile_verify_provenance_effects_input(const XrXirCompileContext *context,
    XirEffectInput input,const XrXirEffects *source_effects,XrXirDiagnostic *diagnostic);
XR_FUNC XrXirStatus xir_compile_verify_owned_effects_input(const XrXirCompileContext *context,
    XirEffectInput input,XrXirEffects **output,XrXirDiagnostic *diagnostic);
XR_FUNC XrXirStatus xir_compile_verify_receiving_effects_input(const XrXirCompileContext *context,
    XirEffectInput input,const XrXirEffects *source_effects,XrXirEffects **output,XrXirDiagnostic *diagnostic);
/* These current readers consume genuine canonical Input and Final storage. */

XR_FUNC XrXirStatus xr_xir_compile_verify_effects_v2(const XrXirCompileContext *context,
    const XrXirModule *module, const XrXirConstruction *construction, const XrXirEffects *effects, XrXirDiagnostic *diagnostic);
/* This same-call Source borrow is never a verification exemption. Fresh
 * structure, body/domain correspondence and all permission obligations run. */
XR_FUNC XrXirStatus xr_xir_compile_verify_source_effects_v2(const XrXirCompileContext *context,
    const XrXirModule *source, const XrXirConstruction *construction,
    const XrXirEffects *effects, XrXirDiagnostic *diagnostic);
XR_FUNC XrXirStatus xr_xir_compile_verify_provenance_effects_v2(const XrXirCompileContext *context,
    const XrXirModule *module, const XrXirConstruction *construction,
    const XrXirEffects *source_effects, XrXirDiagnostic *diagnostic);
/* Returns only the same complete checker's fresh, owned Template derivation.
 * Output must be empty. Failure preserves it; success transfers ownership to
 * this private producer call. Neither entry accepts prepared caller facts. */
XR_FUNC XrXirStatus xr_xir_compile_verify_owned_effects_v2(const XrXirCompileContext *context,
    const XrXirModule *module, const XrXirConstruction *construction,
    XrXirEffects **output, XrXirDiagnostic *diagnostic);
XR_FUNC XrXirStatus xr_xir_compile_artifact_verify_owned_effects(const XrXirArtifact *artifact,
    XrXirEffects **output, XrXirDiagnostic *diagnostic);
/* Complete analysis collects this call's fresh owner for every admitted stage.
 * It accepts no prepared facts and publishes only after all obligations pass. */
XR_FUNC XrXirStatus xr_xir_compile_verify_receiving_effects_v2(const XrXirCompileContext *context,
    const XrXirModule *module,const XrXirConstruction *construction,
    const XrXirEffects *source_effects,XrXirEffects **output,XrXirDiagnostic *diagnostic);
XR_FUNC XrXirStatus xr_xir_compile_verify_analyzed_effects_v2(const XrXirCompileContext *context,
    const XrXirModule *module, const XrXirConstruction *construction,
    XrXirEffects **output, XrXirDiagnostic *diagnostic);
XR_FUNC XrXirStatus xr_xir_compile_check_refined_v2(const XrXirCompileContext *context,
    const XrXirModule *built, const XrXirTarget *target, const XrXirConstruction *construction,
    const XrXirRootRefiner *refiner, XrCompileRequestControl *control, XrXirEffects **prepared, XrXirArtifact **output, XrXirDiagnostic *diagnostic);
/* A derived complete-outcome fact grants no call or source permissions.
 * Checked import and specialization rebuild it from authentic declarations. */
XR_FUNC XrXirStatus xir_compile_worker_error_verify(const XrXirCompileContext *context,
    const XrXirModule *module,uint32_t function);
XR_FUNC XrXirStatus xir_effects_spawn_verify(const XrXirCompileContext *, const XrXirEffects *,
    uint32_t function, uint32_t instruction, bool pinned, XrXirDiagnosticReason *reason);
XR_FUNC XrXirStatus xir_effects_generator_verify(const XrXirCompileContext *, const XrXirEffects *,
    uint32_t function, XrXirDiagnosticReason *reason);
XR_FUNC XrXirStatus xir_effects_parallel_verify(const XrXirCompileContext *, const XrXirEffects *,
    uint32_t function);
/* The module checker admitted these scalar adapters before retiring bodies. */
XR_FUNC XrXirStatus xir_effects_scalar_witness(const XrXirCompileContext *context,
    const XrXirEffects *effects, uint32_t interface, uint32_t member, XrXirType receiver, uint32_t *output);

XR_FUNC XrXirStatus xr_xir_compile_layout_build(XrXirArtifact *artifact, XrCompileRequestControl *control);
/* The Source evaluator borrows the selected roots for one synchronous batch.
 * Its unique owner releases the reachability table with the private artifact. */
typedef struct XirCtfeFrameScope {
    const uint32_t *roots;
    uint32_t count;
    uint8_t *reachable;
} XirCtfeFrameScope;

static inline bool xir_ctfe_references_entry(XrXirOp op) {
    return op == XR_XIR_CALL || op == XR_XIR_INVOKE ||
        op == XR_XIR_FUNCTION_REF;
}

XR_FUNC XrXirStatus xir_ctfe_layout_build(XrXirArtifact *artifact, XirCtfeFrameScope *scope,
    XrCompileRequestControl *control);
XR_FUNC XrXirStatus xir_ctfe_layout_match_verified(const XrXirArtifact *artifact,
    const XirCtfeFrameScope *scope, XrCompileRequestControl *control);
XR_FUNC XrXirStatus xir_compile_verify_ctfe_effects_input(const XrXirCompileContext *context,
    XirEffectInput input, const XrXirEffects *source_effects,
    const uint8_t *physical_scope, XrXirDiagnostic *diagnostic);
XR_FUNC XrXirStatus xir_artifact_verify_ctfe(const XrXirArtifact *artifact,
    const XirCtfeFrameScope *scope, XrCompileRequestControl *control);

/* Clone an admitted immutable Checked Artifact into an independent owner. */
XR_FUNC XrXirStatus xir_artifact_clone_checked(const XrXirArtifact *source,
    XrXirArtifact **output,XrXirDiagnostic *diagnostic,XrCompileRequestControl *control);
/* Copy a compiler-produced immutable Checked module. Raw inputs require
 * complete admission before this private ownership operation. Pass the owning
 * target for bound inputs, or NULL only for raw, target-neutral IR. */
XR_FUNC XrXirStatus xr_xir_compile_recheck_v2(const XrXirCompileContext *compile_context, const XrXirModule *checked, const XrXirTarget *target, const XrXirConstruction *construction, XrXirArtifact **output, XrXirDiagnostic *diagnostic, XrCompileRequestControl *control);
/* Retain a published semantic result on its existing allocation ledger. */
XR_FUNC XrXirStatus xir_effects_retain(const XrXirCompileContext *context,
    XrXirEffects *effects,XrXirEffects **output,XrCompileRequestControl *control);
/* Rejection preserves both slots. Acceptance clears the unique provenance
 * slot and every subsequent failure releases that owner. The main body and
 * construction are still cloned; paranoid builds verify the receiving copy.
 * The provenance must have been allocated on this same finite ledger. */
typedef struct XirProvenanceReceiving {
    const XrXirConstruction *construction;
    const XrXirEffects *source_effects;
} XirProvenanceReceiving;
XR_FUNC XrXirStatus xr_xir_compile_recheck_provenance_take(const XrXirCompileContext *context,
    const XrXirModule *checked, const XirProvenanceReceiving *receiving,
    XrXirProvenance **owned_provenance, XrXirArtifact **output, XrXirDiagnostic *diagnostic, XrCompileRequestControl *control);
XR_FUNC XrXirStatus xr_xir_compile_layout_verify(const XrXirArtifact *artifact);
/* Only the complete artifact checker in this call supplies the metadata
 * admission. Every physical row and function bound is still recomputed. */
XR_FUNC XrXirStatus xr_xir_compile_layout_match_verified(const XrXirArtifact *artifact);

/* Request rejection preserves both slots and charges no work. Acceptance
 * clears the unique input slot; every later failure releases that owner.
 * Same-slot and occupied-output aliases are rejected before acceptance.
 * The caller must own the Artifact exclusively; all full proofs still run. */
XR_FUNC XrXirStatus xr_xir_compile_lower_take(XrXirArtifact **owned_input,
    const XrXirTarget *target, XrCompileRequestControl *control, XrXirArtifact **output, XrXirDiagnostic *diagnostic);
/* Only scoped CTFE consumes these physical artifacts. The caller owns
 * the resulting reachability mask. Public Lowered still requires every frame. */
XR_FUNC XrXirStatus xir_ctfe_lower_take(XrXirArtifact **owned_input,
    const XrXirTarget *target, XirCtfeFrameScope *scope, XrCompileRequestControl *control,
    XrXirArtifact **output, XrXirDiagnostic *diagnostic);
XR_FUNC XrXirStatus xir_ctfe_lower_borrow(const XrXirArtifact *checked,
    const XrXirTarget *target, XirCtfeFrameScope *scope, XrCompileRequestControl *control,
    XrXirArtifact **output, XrXirDiagnostic *diagnostic);

/* Couples fresh owned decoding and its full verification to immediate lowering.
 * Accepts bytes only; no published artifact grants a verification exemption. */
XR_FUNC XrXirStatus xr_xir_compile_checked_read_lower(const XrXirCompileContext *context,
    const void *bytes, size_t length, const XrXirTarget *target,
    XrXirArtifact **output, XrXirDiagnostic *diagnostic);

/* Verify the diagnostic inventory at an ordinary Library publication boundary. */
XR_FUNC XrXirStatus xir_checked_library_ranges_verify(const XrXirArtifact *artifact,
    XrCompileRequestControl *control);

/* Encoding still requires fresh full admission. Request callbacks are borrowed
 * synchronously and never become part of the packet or its input artifact. */
XR_FUNC XrXirStatus xir_checked_write(const XrXirArtifact *artifact,
    XrXirCheckedPacket *output, XrXirDiagnostic *diagnostic, XrCompileRequestControl *control);
XR_FUNC XrXirStatus xir_checked_read(const XrXirCompileContext *context,const void *bytes,size_t length,
    XrXirArtifact **output,XrXirDiagnostic *diagnostic,XrCompileRequestControl *control);
XR_FUNC XrXirStatus xir_artifact_verify(const XrXirArtifact *artifact,
    XrXirDiagnostic *diagnostic,XrCompileRequestControl *control);
XR_FUNC XrXirStatus xir_check(const XrXirCompileContext *context,const XrXirModule *built,
    const XrXirConstruction *construction,XrXirArtifact **output,XrXirDiagnostic *diagnostic,XrCompileRequestControl *control);

/* Full-module verification can authenticate imported public return types.
 * Metadata-only verification retains its direct-import checks. */
XR_FUNC XrXirStatus xir_module_declarations_verify(const XrXirCompileContext *context,
    const XrXirModule *module, XrCompileRequestControl *control);

/* Anonymous and structurally valid non-module identities do not prove a foreign package. */
XR_FUNC bool xir_compile_module_known_foreign_package(const XrXirDeclarations *declarations,
    uint32_t origin, uint32_t target);

#endif // XXIR_INTERNAL_H
