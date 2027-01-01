/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir.c - Owned and reverified XIR stage transitions
 *
 * KEY CONCEPT:
 *   Published artifacts do not retain construction buffers or frontend arenas.
 */

#include "xxir_place_loans.h"
#include "xxir_drain.h"
#include "xxir_nominal_access.h"
#include "xxir_internal.h"
#include "xxir_source_replay_internal.h"
#include "../types/xcompile_memory.h"
#include "../types/xcompile_span.h"
#include "../types/xty_receive_control.h"
#include "xxir_generic.h"
#include "../types/xty_pool.h"
#include "xxir_native_callable.h"
#include "xxir_operand_roles.h"
#include "../base/xmalloc.h"
#include "../base/xsha256.h"
#include "../base/xchecks.h"
#include <stdatomic.h>

XR_DATADEF const XrXirOpShape xr_xir_op_shapes[XR_XIR_OP_COUNT] = {
    {0, 0, 0, false, XR_XIR_MEMORY_NONE},
#define XR_XIR_OP(name, stages, rule, operands, edges, terminal, memory) \
    {stages, operands, edges, terminal != 0, XR_XIR_MEMORY_##memory},
#include "xxir_ops.def"
#undef XR_XIR_OP
};

const char *xr_xir_op_name(XrXirOp op) {
    switch (op) {
#define XR_XIR_OP(name, stages, rule, operands, edges, terminal, memory) \
    case XR_XIR_##name: return #name;
#include "xxir_ops.def"
#undef XR_XIR_OP
    default: return NULL;
    }
}

const XrXirCompileContext *xr_xir_compile_artifact_context(const XrXirArtifact *artifact) {
    return artifact ? &artifact->context : NULL;
}

const XrXirModule *xr_xir_compile_artifact_module(const XrXirArtifact *artifact) {
    return artifact ? &artifact->module : NULL;
}

const XrXirTarget *xr_xir_compile_artifact_target(const XrXirArtifact *artifact) {
    return artifact && !xr_xir_target_unbound(&artifact->target) ? &artifact->target : NULL;
}

const XrXirFunctionLayout *xr_xir_compile_artifact_layout(const XrXirArtifact *artifact, uint32_t function) {
    return artifact && artifact->layouts && function < artifact->module.function_count ?
        &artifact->layouts[function] : NULL;
}

void xr_xir_compile_artifact_free(XrXirArtifact *artifact) {
    if (!artifact)
        return;
    XrXirFunction *functions = (XrXirFunction *) artifact->module.functions;
    for (uint32_t i = 0; functions && i < artifact->module.function_count; ++i) {
        xr_compile_resources_free((void *) functions[i].name);
        xr_compile_resources_free((void *) functions[i].parameters);
        xr_compile_resources_free((void *) functions[i].consume_parameters);
        xr_compile_resources_free((void *) functions[i].escaping_parameters);
        xr_compile_resources_free((void *) functions[i].blocks);
        xr_compile_resources_free((void *) functions[i].instructions);
        xr_compile_resources_free((void *) functions[i].operands);
        if (artifact->layouts) {
            xr_compile_resources_free((void *) artifact->layouts[i].offsets);
            xr_compile_resources_free((void *) artifact->layouts[i].parameters);
            xr_compile_resources_free((void *) artifact->layouts[i].owned_offsets);
        }
    }
    xir_source_facts_release(artifact->source_facts);
    xr_xir_compile_effects_free(artifact->checked_effects);
    xr_xir_compile_effects_free(artifact->program_final);
    xr_xir_compile_construction_free(artifact->construction);
    xr_compile_resources_free(artifact->layouts);
    xr_xir_compile_checked_packet_free(&artifact->checked_packet);
    xr_compile_resources_free(artifact->source_ranges.rows);
    xr_xir_compile_generics_free((XrXirGeneric *) artifact->module.generics, artifact->module.function_count);
    xr_xir_compile_declarations_free((XrXirDeclarations *) artifact->module.declarations);
    xr_xir_compile_types_free((XrXirTypes *) artifact->module.types);
    xr_xir_compile_provenance_free((XrXirProvenance *)artifact->module.provenance);
    if (artifact->module.defaults) {
        xr_compile_resources_free((void *)artifact->module.defaults->records);
        xr_compile_resources_free((void *)artifact->module.defaults);
    }
    xr_compile_resources_free(functions);
    xr_compile_resources_free(artifact);
}

static void *copy_bytes(const XrXirCompileContext *compile_context, const void *source, size_t size, XrXirStatus *allocation_status) {
    return xir_compile_copy(compile_context, source, size, allocation_status);
}

/* A borrowed control never enters any published compile context. */
static XrXirStatus lower_control_poll(XrCompileRequestControl *control) {
    return control ? xir_compile_resource_status(xr_compile_request_control_poll(control)) : XR_XIR_OK;
}
static void *lower_copy_bytes(const XrXirCompileContext *context, const void *source,
    size_t bytes, XrXirStatus *status, XrCompileRequestControl *control) {
    if (!control) return copy_bytes(context,source,bytes,status);
    if (*status!=XR_XIR_OK || !bytes) return NULL;
    if (!source) { *status=XR_XIR_BAD_STRUCTURE;return NULL; }
    void *memory=xir_compile_alloc(context,bytes,status);
    if (!memory) return NULL;
    *status=xir_compile_resource_status(xir_lower_copy_span(control,memory,source,bytes));
    if (*status!=XR_XIR_OK) { xr_compile_resources_free(memory);return NULL; }
    return memory;
}

static bool clone_defaults(const XrXirCompileContext *compile_context, const XrXirDefaultTable *source, XrXirModule *destination, XrXirStatus *allocation_status, XrCompileRequestControl *control) {
    if (!source) return true;
    XrXirDefaultTable *table = xir_compile_calloc(compile_context, 1, sizeof(*table), allocation_status);
    if (!table) return false;
    destination->defaults = table;
    table->records = lower_copy_bytes(compile_context, source->records, (size_t)source->count * sizeof(*source->records), allocation_status, control);
    if (!table->records) return false;
    table->count = source->count;
    return true;
}

#include "xxir_construction.inc.c"

static XrXirProvenance *provenance_clone(const XrXirCompileContext *context,
    const XrXirProvenance *source, XrXirStatus *allocation_status, XrCompileRequestControl *control);

static XrXirArtifact *source_artifact_clone(const XrXirCompileContext *context,
    const XrXirArtifact *source,XrXirStatus *status, XrCompileRequestControl *control);

static XrXirArtifact *clone_module_receiving(const XrXirCompileContext *compile_context,
    const XrXirModule *source, const XrXirConstruction *construction,
    XrXirStatus *allocation_status, XrXirProvenance **owned_provenance,
    XrCompileRequestControl *control) {
    XrXirArtifact *copy = xir_type_copy_zero(compile_context,1,sizeof(*copy),allocation_status,control);
    if (!copy)
        return NULL;
    XrXirFunction *functions = xir_type_copy_zero(compile_context,source->function_count,sizeof(*functions),allocation_status,control);
    if (!functions) {
        xr_compile_resources_free(copy);
        return NULL;
    }
    copy->context = *compile_context;
    copy->evaluation_only=xir_effect_evidence_is_evaluation(source)?1u:0u;
    copy->module = (XrXirModule) {source->stage, functions, source->function_count, NULL, NULL, NULL, NULL, source->linkage_kind, NULL};
    XrXirGeneric *generics = NULL;
    if ((*allocation_status = xr_xir_compile_generics_clone(compile_context, source, &generics,control)) != XR_XIR_OK) {
        xr_xir_compile_artifact_free(copy); return NULL;
    }
    copy->module.generics = generics;
    XrXirTypes *types = NULL;
    if ((*allocation_status = xr_xir_compile_types_clone(compile_context, source->types, control, &types)) != XR_XIR_OK) {
        xr_xir_compile_artifact_free(copy); return NULL;
    }
    copy->module.types = types;
    *allocation_status = xir_construction_clone(compile_context, types, construction, &copy->construction,control);
    if (*allocation_status != XR_XIR_OK) { xr_xir_compile_artifact_free(copy); return NULL; }
    XrXirDeclarations *declarations = NULL;
    if ((*allocation_status = xr_xir_compile_declarations_clone(compile_context, source->declarations, source->function_count, control, &declarations)) != XR_XIR_OK) {
        xr_xir_compile_artifact_free(copy);
        return NULL;
    }
    copy->module.declarations = declarations;
    if (!clone_defaults(compile_context, source->defaults, &copy->module, allocation_status, control)) {
        xr_xir_compile_artifact_free(copy); return NULL;
    }
    for (uint32_t i = 0; i < source->function_count; ++i) {
        if (control && (*allocation_status=lower_control_poll(control))!=XR_XIR_OK) {
            xr_xir_compile_artifact_free(copy);return NULL;
        }
        const XrXirFunction *from = &source->functions[i];
        XrXirFunction *to = &functions[i];
        bool native=source->declarations && source->declarations->functions[i].native_callable;
        bool package = source->declarations &&
            (source->declarations->functions[i].promises & XR_XIR_FUNCTION_PACKAGE_C);
        if (native) {
            *allocation_status=xir_native_callable_verify(source,i);
            if (*allocation_status!=XR_XIR_OK) {xr_xir_compile_artifact_free(copy);return NULL;}
        }
        *to = *from;
        to->name=NULL;to->parameters=NULL;to->blocks=NULL;to->instructions=NULL;to->operands=NULL;
        to->consume_parameters=NULL;
        to->escaping_parameters=NULL;
        to->name = lower_copy_bytes(compile_context, from->name, from->name_length, allocation_status, control);
        to->parameters = lower_copy_bytes(compile_context, from->parameters,
                                   (size_t) from->parameter_count * sizeof(*from->parameters), allocation_status, control);
        to->consume_parameters=lower_copy_bytes(compile_context,from->consume_parameters,
            (size_t)from->consume_parameter_count*sizeof(*from->consume_parameters),allocation_status,control);
        to->escaping_parameters=lower_copy_bytes(compile_context,from->escaping_parameters,
            (size_t)from->escaping_parameter_count*sizeof(*from->escaping_parameters),allocation_status,control);
        to->blocks = lower_copy_bytes(compile_context, from->blocks, (size_t) from->block_count * sizeof(*from->blocks), allocation_status, control);
        to->instructions = lower_copy_bytes(compile_context, from->instructions,
                                     (size_t) from->instruction_count * sizeof(*from->instructions), allocation_status, control);
        to->operands = lower_copy_bytes(compile_context, from->operands, (size_t) from->operand_count * sizeof(*from->operands), allocation_status, control);
        if (!to->name || (to->parameter_count && !to->parameters) ||
            (to->consume_parameter_count && !to->consume_parameters) ||
            (to->escaping_parameter_count && !to->escaping_parameters) ||
            (!native && !package && (!to->blocks || !to->instructions)) || (to->operand_count && !to->operands)) {
            if (*allocation_status==XR_XIR_OK) *allocation_status=XR_XIR_BAD_STRUCTURE;
            xr_xir_compile_artifact_free(copy);
            return NULL;
        }
    }
    if (source->provenance) {
        if (owned_provenance) {
            if (!*owned_provenance || source->provenance != *owned_provenance)
                *allocation_status = XR_XIR_BAD_STRUCTURE;
            if (*allocation_status != XR_XIR_OK) { xr_xir_compile_artifact_free(copy); return NULL; }
            copy->module.provenance = *owned_provenance; *owned_provenance = NULL;
        } else {
            copy->module.provenance = provenance_clone(compile_context, source->provenance, allocation_status, control);
            if (!copy->module.provenance) { xr_xir_compile_artifact_free(copy); return NULL; }
        }
    }
    return copy;
}

#include "xxir_provenance.inc.c"
#include "xxir_source_facts.inc.c"
#include "xxir_comptime_settle.inc.c"
#include "xxir_provenance_match.inc.c"
#include "xxir_types_lower.inc.c"
#include "xxir_checked_codec.inc.c"

static XrXirStatus transition_error(XrXirStatus status, XrXirDiagnostic *diagnostic) {
    if (diagnostic)
        *diagnostic = (XrXirDiagnostic) {status, UINT32_MAX, UINT32_MAX, UINT32_MAX, XR_XIR_DIAGNOSTIC_NONE, 0};
    return status;
}

XR_FUNC XrXirStatus xir_artifact_clone_checked(const XrXirArtifact *source,
    XrXirArtifact **output,XrXirDiagnostic *diagnostic,XrCompileRequestControl *control) {
    if (!source || !output || *output || !xir_compile_context_valid(&source->context))
        return transition_error(XR_XIR_BAD_STRUCTURE,diagnostic);
    if (source->module.stage!=XR_XIR_CHECKED)
        return transition_error(XR_XIR_BAD_STAGE,diagnostic);
    XrXirStatus status=xir_receive_poll(control);
    if (status==XR_XIR_OK && XR_XIR_PARANOID)
        status=xir_artifact_verify(source,diagnostic,control);
    XrXirArtifact *copy=NULL;
    if (status==XR_XIR_OK) copy=source_artifact_clone(&source->context,source,&status,control);
    if (status==XR_XIR_OK && XR_XIR_PARANOID)
        status=xir_artifact_verify(copy,diagnostic,control);
    if (status==XR_XIR_OK) status=xir_receive_poll(control);
    if (status!=XR_XIR_OK) {
        xr_xir_compile_artifact_free(copy);
        return transition_error(status,diagnostic);
    }
    *output=copy;
    return XR_XIR_OK;
}

static XrXirStatus artifact_verify_owned_effects(const XrXirArtifact *artifact,
    XrXirEffects **output, const XrXirEffects *source_effects,
    XrXirEffects **receiving_effects, const XirCtfeFrameScope *ctfe_scope,
    XrXirDiagnostic *diagnostic, XrCompileRequestControl *control);

XrXirStatus xr_xir_compile_recheck_v2(const XrXirCompileContext *compile_context, const XrXirModule *checked, const XrXirTarget *target, const XrXirConstruction *construction, XrXirArtifact **output, XrXirDiagnostic *diagnostic, XrCompileRequestControl *control) {
    XrXirStatus allocation_status = XR_XIR_OK;
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *budget = &compile_state;
    if (!output || *output) return transition_error(XR_XIR_BAD_STRUCTURE, diagnostic);

    if (!checked || checked->stage != XR_XIR_CHECKED) return transition_error(XR_XIR_BAD_STAGE, diagnostic);
    if (target && !xr_xir_target_unbound(target) && !xr_xir_target_is_host(target))
        return transition_error(XR_XIR_BAD_LAYOUT, diagnostic);
    const XrXirArtifact *source = checked->provenance ? checked->provenance->source : NULL;
    if (source && target && !xr_xir_target_equal(&source->target, target))
        return transition_error(XR_XIR_BAD_LAYOUT, diagnostic);
    XrXirStatus entry_status=xir_receive_poll(control);
    if (entry_status!=XR_XIR_OK) return transition_error(entry_status,diagnostic);
    XrXirCompileContext limits = *budget;
    XrXirStatus status=XR_XIR_OK;
#if XR_XIR_PARANOID
    status=xir_compile_verify_effects_input(&limits,(XirEffectInput){checked,construction,control},NULL,diagnostic);
#endif
    if (status != XR_XIR_OK) return status;
    XrXirArtifact *copy = clone_module_receiving(compile_context,checked,construction,&allocation_status,NULL,control);
    if (!copy) return transition_error(allocation_status, diagnostic);
    copy->context = limits;
    if (target) copy->target = *target;
    else if (source) copy->target = source->target;
    status = source_facts_prepare(copy,diagnostic, control);
#if XR_XIR_PARANOID
    if (status==XR_XIR_OK) status = artifact_verify_owned_effects(copy,NULL,NULL,NULL,NULL,diagnostic,control);
#endif
    if (status==XR_XIR_OK) status=xir_receive_poll(control);
    if (status != XR_XIR_OK) { xr_xir_compile_artifact_free(copy); return status; }
    *output = copy; return XR_XIR_OK;
}

/* Reject overlapping request and owner/output slots before any dereference or
 * acceptance. Address comparison only refuses aliases; it proves no input. */
static bool provenance_receiving_slot_alias(const XirProvenanceReceiving *receiving,
    const void *slot) {
    uintptr_t request=(uintptr_t)receiving,location=(uintptr_t)slot;
    return request<=location ? location-request<sizeof(*receiving) :
        request-location<sizeof(void *);
}

/* Only this producer's uniquely owned provenance is moved. One operation
 * owns the finite derivation; both complete checks read their actual input. */
XrXirStatus xr_xir_compile_recheck_provenance_take(const XrXirCompileContext *compile_context,
    const XrXirModule *checked, const XirProvenanceReceiving *receiving,
    XrXirProvenance **owned_provenance, XrXirArtifact **output, XrXirDiagnostic *diagnostic, XrCompileRequestControl *control) {
    if (!xir_compile_context_valid(compile_context) || !receiving || !output || !owned_provenance ||
        (void *)output == (void *)owned_provenance ||
        provenance_receiving_slot_alias(receiving,output) ||
        provenance_receiving_slot_alias(receiving,owned_provenance) || *output || !*owned_provenance)
        return transition_error(XR_XIR_BAD_STRUCTURE, diagnostic);
    if (!checked || checked->stage != XR_XIR_CHECKED)
        return transition_error(XR_XIR_BAD_STAGE, diagnostic);
    const XrXirProvenance *candidate = *owned_provenance;
    if (checked->provenance != candidate || !xir_effect_kind_is_closed(candidate->kind) ||
        !candidate->source || candidate->source->context.resources != compile_context->resources)
        return transition_error(XR_XIR_BAD_STRUCTURE, diagnostic);
    XrXirStatus entry_status=xir_receive_poll(control);
    if (entry_status!=XR_XIR_OK) return transition_error(entry_status,diagnostic);
    XrXirProvenance *receiving_owner = *owned_provenance; *owned_provenance = NULL;
    XrXirStatus status = XR_XIR_OK;
    XrXirArtifact *receiving_copy = NULL;
#if XR_XIR_PARANOID
    XrXirEffects *receiving_effects=NULL;
#endif

    const XirProvenanceReceiving request=*receiving;
    XrXirModule receiving_module = *checked;
    receiving_module.provenance = receiving_owner;
    XrXirCompileContext limits = *compile_context;
#if XR_XIR_PARANOID
    status = xir_compile_verify_receiving_collect(&limits,(XirEffectInput){&receiving_module,
        request.construction,control},request.source_effects,&receiving_effects,diagnostic);
    if (status != XR_XIR_OK) goto done;
#endif
    receiving_copy = clone_module_receiving(compile_context, &receiving_module, request.construction,
        &status, &receiving_owner,control);
    if (!receiving_copy) { status = transition_error(status, diagnostic); goto done; }
    receiving_copy->context = limits;
    receiving_copy->target = candidate->source->target;
#if XR_XIR_PARANOID
    status = artifact_verify_owned_effects(receiving_copy, NULL, request.source_effects,
        receiving_effects?&receiving_effects:NULL, NULL, diagnostic, control);
#endif
    if (status==XR_XIR_OK) status=xir_receive_poll(control);
    if (status == XR_XIR_OK) { *output = receiving_copy; receiving_copy = NULL; }
done:
#if XR_XIR_PARANOID
    xr_xir_compile_effects_free(receiving_effects);
#endif
    xr_xir_compile_artifact_free(receiving_copy);
    xr_xir_compile_provenance_free(receiving_owner);
    return status;
}

static XrXirStatus transition_shape(const XrXirModule *input, XrXirStage source,
    const XrXirCompileContext *budget, const XrXirTarget *target, XrXirDiagnostic *diagnostic) {
    if (!input || input->stage != source)
        return transition_error(XR_XIR_BAD_STAGE, diagnostic);
    if (source == XR_XIR_CHECKED) {
        if (!xr_xir_target_is_host(target))
            return transition_error(XR_XIR_BAD_LAYOUT, diagnostic);
        if (input->linkage_kind != XR_XIR_PROGRAM)
            return transition_error(XR_XIR_BAD_STAGE, diagnostic);
        if (input->generics || input->defaults || (input->types && input->types->interfaces))
            return transition_error(XR_XIR_BAD_STAGE, diagnostic);
        if (input->types) {
            if (input->types->count && !input->types->nodes) return transition_error(XR_XIR_BAD_STRUCTURE,diagnostic);

        }
        XrXirLayout layout;
        XrXirStatus layout_status = xr_xir_compile_layout(budget, NULL, XR_XIR_I64, target, XR_XIR_LAYOUT_FRAME, &layout);
        if (layout_status != XR_XIR_OK) return transition_error(layout_status, diagnostic);
    }
    return XR_XIR_OK;
}

typedef XrXirStatus (*TransitionPacketWriter)(const XrXirArtifact *,
    XrXirCheckedPacket *, XrXirDiagnostic *, XrCompileRequestControl *);
typedef struct TransitionInputProof {
    TransitionPacketWriter writer;
    XrXirArtifact **owned_input;
    XrXirEffects **receiving_effects;
    const XrXirTarget *checked_target;
    XirCtfeFrameScope *ctfe_scope;
} TransitionInputProof;

/* The private reader transfers its fully verified, unaliased decoded owner.
 * Borrowed inputs still need an independent deep copy before any mutation. */
static XrXirStatus transition_owned(const XrXirModule *input, const XrXirConstruction *construction,
    const XrXirCompileContext *budget, XrXirArtifact **output,
    XrXirDiagnostic *diagnostic, const XrXirTarget *target, const TransitionInputProof *proof, XrCompileRequestControl *control) {
    XrXirStage source = input->stage;
    XrXirStatus allocation_status = XR_XIR_OK, status = XR_XIR_OK;
    XrXirCompileContext limits = *budget;
    XrXirArtifact *copy;
    if (proof->owned_input) {
        copy = *proof->owned_input;
        if (!copy || &copy->module != input)
            return transition_error(XR_XIR_BAD_STRUCTURE, diagnostic);
        *proof->owned_input = NULL;
    } else {
        copy = clone_module_receiving(budget,input,construction,&allocation_status,NULL,control);
        if (!copy) return transition_error(allocation_status, diagnostic);
        if (proof->checked_target) copy->target = *proof->checked_target;
    }
    copy->context = limits;
    budget = &limits;
    if (source == XR_XIR_CHECKED && XR_XIR_PARANOID) {
        status = proof->writer(copy, &copy->checked_packet, diagnostic, control);
        if (status != XR_XIR_OK) { xr_xir_compile_artifact_free(copy); return status; }

        XrSHA256Context hash;xr_sha256_init(&hash);
        status=xir_compile_resource_status(xir_lower_sha256_span(control,&hash,
            copy->checked_packet.bytes,copy->checked_packet.length));
        if (status!=XR_XIR_OK) {xr_xir_compile_artifact_free(copy);return transition_error(status,diagnostic);}
        xr_sha256_final(&hash,copy->checked_identity);
    }
    if (copy->source_facts) { xir_source_facts_release(copy->source_facts);copy->source_facts=NULL; }
    copy->module.stage = source == XR_XIR_BUILT ? XR_XIR_CHECKED : XR_XIR_LOWERED;
    if (copy->module.stage == XR_XIR_LOWERED) {
        XrXirCompileContext projection_budget = limits;
        status = lower_nominal_types(&copy->module, &projection_budget, control);
        if (status == XR_XIR_OK) status = lower_place_loans(&copy->module, control);
        if (status == XR_XIR_OK) status = lower_binding_cells(&copy->module, &projection_budget, control);
        if (status != XR_XIR_OK) { xr_xir_compile_artifact_free(copy); return transition_error(status, diagnostic); }
        XrXirConstruction *physical=NULL;
        status = xir_construction_lower(budget,copy->module.types,copy->construction,&physical,control);
        if (status != XR_XIR_OK) { xr_xir_compile_artifact_free(copy); return transition_error(status, diagnostic); }
        xr_xir_compile_construction_free(copy->construction);copy->construction=physical;
        copy->target = *target;
        for (uint32_t f = 0; f < copy->module.function_count; ++f) {
            status=lower_control_poll(control);
            if (status!=XR_XIR_OK) { xr_xir_compile_artifact_free(copy);return transition_error(status,diagnostic); }
            const XrXirFunction *function = &copy->module.functions[f];
            XrXirInstruction *instructions = (XrXirInstruction *) function->instructions;

            for (uint32_t i = 0; i < function->instruction_count; ++i) {
                if (control && !(i&255u)) {
                    status=lower_control_poll(control);
                    if (status!=XR_XIR_OK) { xr_xir_compile_artifact_free(copy);return transition_error(status,diagnostic); }
                }
                instructions[i].immediate = xir_lowered_immediate(&instructions[i]);
                instructions[i].op = xir_lowered_op(copy->module.types, &instructions[i]);
            }
        }
        status = proof->ctfe_scope ? xir_ctfe_layout_build(copy, proof->ctfe_scope, control) :
            xr_xir_compile_layout_build(copy, control);
        if (status != XR_XIR_OK) {
            xr_xir_compile_artifact_free(copy);
            return transition_error(status, diagnostic);
        }
    }
    if(status==XR_XIR_OK&&copy->module.stage==XR_XIR_CHECKED&&proof->receiving_effects&&
        *proof->receiving_effects)
        status=xir_effects_retain(budget,*proof->receiving_effects,&copy->checked_effects,control);
    if (status==XR_XIR_OK && copy->module.stage==XR_XIR_CHECKED)
        status=source_facts_prepare(copy,diagnostic, control);
    /* Evaluation admits each operation it reaches and reads no summary. */
    if(status==XR_XIR_OK&&copy->module.stage==XR_XIR_LOWERED&&(XR_XIR_PARANOID||!proof->ctfe_scope)) {
        status=xir_effects_lower_verified_input(budget,
            (XirEffectInput){&copy->module,copy->construction,control},copy->checked_effects,&copy->program_final);
        if(status!=XR_XIR_OK)status=transition_error(status,diagnostic);
        /* The scoped batch verifies its layouts before evaluating any root. */
        if(status==XR_XIR_OK&&XR_XIR_PARANOID&&!proof->ctfe_scope)
            status=artifact_verify_owned_effects(copy,NULL,NULL,NULL,NULL,diagnostic,control);
    }
#if XR_XIR_PARANOID
    else if(status==XR_XIR_OK)
        status=artifact_verify_owned_effects(copy,NULL,NULL,proof->receiving_effects,NULL,diagnostic,control);
#endif
    if (status != XR_XIR_OK) {
        xr_xir_compile_artifact_free(copy);
        return status;
    }
    status=lower_control_poll(control);
    if (status!=XR_XIR_OK) { xr_xir_compile_artifact_free(copy);return transition_error(status,diagnostic); }
    *output = copy;
    return XR_XIR_OK;
}

static XrXirStatus transition(const XrXirModule *input, const XrXirConstruction *construction, XrXirStage source,
    const XrXirCompileContext *budget, XrXirArtifact **output,
    XrXirDiagnostic *diagnostic, const XrXirTarget *target,XrCompileRequestControl *control) {
    if (!xir_compile_context_valid(budget) || !output || *output)
        return transition_error(XR_XIR_BAD_STRUCTURE, diagnostic);
    XrXirStatus status = transition_shape(input, source, budget, target, diagnostic);
    if (status==XR_XIR_OK) status=xir_receive_poll(control);
    XrXirEffects *receiving_effects=NULL;
    bool collect=source==XR_XIR_BUILT && input && !input->provenance;
    if (status == XR_XIR_OK) status = collect?
        xir_compile_verify_built_collect(budget,(XirEffectInput){input,construction,control},&receiving_effects,diagnostic):
        xir_compile_verify_effects_input(budget,(XirEffectInput){input,construction,control},NULL,diagnostic);
    if (status != XR_XIR_OK) return status;
    /* Complete admission precedes the private exact clone. Its encoder needs
     * no second admission; complete receiving checks precede publication. */
    const TransitionInputProof proof = {checked_encode,NULL,receiving_effects?&receiving_effects:NULL,NULL,NULL};
    status=transition_owned(input, construction, budget, output, diagnostic, target, &proof,control);
    xr_xir_compile_effects_free(receiving_effects);return status;
}

/* The reader owns and verifies the only input; no decoded view escapes. */
XR_FUNC XrXirStatus xr_xir_compile_checked_read_lower(const XrXirCompileContext *context,
    const void *bytes, size_t length, const XrXirTarget *target,
    XrXirArtifact **output, XrXirDiagnostic *diagnostic) {
    if (!xir_compile_context_valid(context) || !output || *output)
        return transition_error(XR_XIR_BAD_STRUCTURE, diagnostic);
    XrXirArtifact *checked = NULL;
    XrXirStatus status = xr_xir_compile_checked_read(context, bytes, length, &checked, diagnostic);
    if (status == XR_XIR_OK && !xir_artifact_accepts_target(checked, target))
        status = transition_error(XR_XIR_BAD_LAYOUT, diagnostic);
    if (status == XR_XIR_OK)
        status = transition_shape(&checked->module, XR_XIR_CHECKED, &checked->context, target, diagnostic);
    const TransitionInputProof proof = {checked_encode,&checked,NULL,NULL,NULL};
    if (status == XR_XIR_OK)
        status = transition_owned(&checked->module, checked->construction, &checked->context, output, diagnostic, target, &proof, NULL);
    xr_xir_compile_artifact_free(checked);
    return status;
}


XR_FUNC XrXirStatus xir_check(const XrXirCompileContext *compile_context,const XrXirModule *built,
    const XrXirConstruction *construction,XrXirArtifact **output,XrXirDiagnostic *diagnostic,XrCompileRequestControl *control) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *budget = &compile_state;
    return transition(built, construction, XR_XIR_BUILT, budget, output, diagnostic, NULL,control);
}
XrXirStatus xr_xir_compile_check_v2(const XrXirCompileContext *context,const XrXirModule *built,
    const XrXirConstruction *construction,XrXirArtifact **output,XrXirDiagnostic *diagnostic) {
    return xir_check(context,built,construction,output,diagnostic,NULL);
}

/* Body admission enforces ownership, initialization and type obligations once.
 * Effects reuse that admission; structural replay is paranoid-only. */
XR_FUNC XrXirStatus xr_xir_compile_check_refined_v2(const XrXirCompileContext *context,
    const XrXirModule *built, const XrXirTarget *target, const XrXirConstruction *construction,
    const XrXirRootRefiner *refiner, XrCompileRequestControl *control, XrXirEffects **pending, XrXirArtifact **output, XrXirDiagnostic *diagnostic) {
    if (!pending || !*pending) return transition_error(XR_XIR_BAD_STRUCTURE,diagnostic);
    XrXirEffects *prepared=*pending;*pending=NULL;
    XrXirStatus status=!xir_compile_context_valid(context) || !output || *output || !refiner ||
        !refiner->context ? XR_XIR_BAD_STRUCTURE : lower_control_poll(control);
    if (status!=XR_XIR_OK) status=transition_error(status,diagnostic);
    if (status==XR_XIR_OK && !xr_xir_target_is_host(target)) status=transition_error(XR_XIR_BAD_LAYOUT,diagnostic);
    if (status==XR_XIR_OK) status=transition_shape(built,XR_XIR_BUILT,context,NULL,diagnostic);
#if XR_XIR_PARANOID
    if (status == XR_XIR_OK)
        status = xir_compile_structure_verify_input(context,(XirEffectInput){built,construction,control},diagnostic);
#endif
    XrXirEffects *effects = NULL;
    if (status == XR_XIR_OK) status = xir_effects_finish_prepared_input(context,
        (XirEffectInput){built,construction,control},refiner,&prepared,&effects,diagnostic);
    xr_xir_compile_effects_free(prepared);
    if (status == XR_XIR_OK) {
        /* What refuses the program is found in EFFECTS, which explain it. */
        const bool admitted = refiner->admit != NULL;
        if (admitted) status = xir_compile_check_effect_declarations(context,(XirEffectInput){built,construction,control},effects,diagnostic);
        if (status == XR_XIR_OK && (!admitted || XR_XIR_PARANOID))
            status = xir_compile_verify_effects_input(context,(XirEffectInput){built,construction,control},effects,diagnostic);
    }
    if (status == XR_XIR_OK) status = xir_compile_drains_check(context, built, control, diagnostic);
    if (status == XR_XIR_BAD_TYPE && effects && diagnostic && refiner->explain)
        refiner->explain(refiner->context, built, effects, diagnostic);
    XrXirArtifact *copy = NULL;
    if (status == XR_XIR_OK) {
        copy = clone_module_receiving(context,built,construction,&status,NULL,control);
        if (copy) {
            copy->module.stage = XR_XIR_CHECKED;
            copy->target = *target;
#if XR_XIR_PARANOID
            status = xir_compile_verify_effects_input(context,(XirEffectInput){&copy->module,copy->construction,control},effects,diagnostic);
#endif
            copy->checked_effects=effects;effects=NULL;
        }
    }
    xr_xir_compile_effects_free(effects);
    if (status==XR_XIR_OK) status=source_facts_prepare(copy,diagnostic, control);
    if (status==XR_XIR_OK) status=lower_control_poll(control);
    if (status != XR_XIR_OK) {
        xr_xir_compile_artifact_free(copy);
        if (diagnostic) diagnostic->status = status;
        return status;
    }
    *output = copy; return XR_XIR_OK;
}

#include "xxir_generated.inc.c"

static XrXirStatus lower_borrow(const XrXirArtifact *checked, const XrXirTarget *target,
    XirCtfeFrameScope *ctfe_scope, XrCompileRequestControl *control, XrXirArtifact **output,
    XrXirDiagnostic *diagnostic) {
    if (!checked || !output || *output || !xir_compile_context_valid(&checked->context))
        return transition_error(XR_XIR_BAD_STRUCTURE,diagnostic);
    XrXirStatus status=lower_control_poll(control);
    if (status!=XR_XIR_OK) status=transition_error(status,diagnostic);
    if (status==XR_XIR_OK && !xir_artifact_accepts_target(checked,target)) status=transition_error(XR_XIR_BAD_LAYOUT,diagnostic);
    if (status==XR_XIR_OK) status=transition_shape(&checked->module,XR_XIR_CHECKED,&checked->context,target,diagnostic);
    if (status == XR_XIR_OK && XR_XIR_PARANOID)
        status = xir_artifact_verify(checked, diagnostic, control);
    const TransitionInputProof proof={checked->evaluation_only?checked_evaluation_encode:checked_encode,NULL,NULL,&checked->target,ctfe_scope};
    return status==XR_XIR_OK?transition_owned(&checked->module,checked->construction,
        &checked->context,output,diagnostic,target,&proof,control):status;
}

XrXirStatus xr_xir_compile_lower(const XrXirArtifact *checked, const XrXirTarget *target, XrCompileRequestControl *control,
    XrXirArtifact **output, XrXirDiagnostic *diagnostic) {
    return lower_borrow(checked, target, NULL, control, output, diagnostic);
}

/* Accepting this private request consumes its only owner, including failure.
 * Complete input and receiving verification remain independent gates. */
static XrXirStatus lower_take(XrXirArtifact **owned_input, const XrXirTarget *target,
    XirCtfeFrameScope *ctfe_scope, XrCompileRequestControl *control, XrXirArtifact **output,
    XrXirDiagnostic *diagnostic) {
    if (!owned_input || !*owned_input || !output || output == owned_input || *output ||
        !xir_compile_context_valid(&(*owned_input)->context))
        return transition_error(XR_XIR_BAD_STRUCTURE, diagnostic);
    XrXirArtifact *checked = *owned_input;
    *owned_input = NULL;
    XrXirCompileContext limits = checked->context;
    XrXirStatus status=lower_control_poll(control);
    if (status!=XR_XIR_OK) status=transition_error(status,diagnostic);
    if (status==XR_XIR_OK && !xir_artifact_accepts_target(checked,target)) status=transition_error(XR_XIR_BAD_LAYOUT,diagnostic);
    if (status==XR_XIR_OK) status=transition_shape(&checked->module,XR_XIR_CHECKED,&limits,target,diagnostic);
    if (status == XR_XIR_OK && XR_XIR_PARANOID)
        status = xir_artifact_verify(checked,diagnostic,control);
    if (status == XR_XIR_OK && (checked->checked_packet.bytes || checked->checked_packet.length))
        status = transition_error(XR_XIR_BAD_STRUCTURE, diagnostic);
    if (status == XR_XIR_OK && XR_XIR_PARANOID) {
        status = xr_xir_compile_layout_verify(checked);
        if (status != XR_XIR_OK) status = transition_error(status, diagnostic);
    }
    const TransitionInputProof proof = {checked->evaluation_only?checked_evaluation_encode:checked_encode,&checked,NULL,NULL,ctfe_scope};
    if (status == XR_XIR_OK)
        status = transition_owned(&checked->module, checked->construction, &limits, output, diagnostic, target, &proof, control);
    xr_xir_compile_artifact_free(checked);
    return status;
}

XR_FUNC XrXirStatus xr_xir_compile_lower_take(XrXirArtifact **owned_input,
    const XrXirTarget *target, XrCompileRequestControl *control, XrXirArtifact **output,
    XrXirDiagnostic *diagnostic) {
    return lower_take(owned_input, target, NULL, control, output, diagnostic);
}

static bool ctfe_lower_scope_ready(const XirCtfeFrameScope *scope) {
    return scope && scope->roots && scope->count && !scope->reachable;
}

static XrXirStatus ctfe_lower_finish(XirCtfeFrameScope *scope, XrXirStatus status) {
    if (status != XR_XIR_OK) {
        xr_compile_resources_free(scope->reachable);
        scope->reachable = NULL;
    }
    return status;
}

XR_FUNC XrXirStatus xir_ctfe_lower_take(XrXirArtifact **owned_input, const XrXirTarget *target,
    XirCtfeFrameScope *scope, XrCompileRequestControl *control, XrXirArtifact **output,
    XrXirDiagnostic *diagnostic) {
    if (!ctfe_lower_scope_ready(scope))
        return transition_error(XR_XIR_BAD_STRUCTURE, diagnostic);
    return ctfe_lower_finish(scope, lower_take(owned_input, target, scope, control, output, diagnostic));
}

XR_FUNC XrXirStatus xir_ctfe_lower_borrow(const XrXirArtifact *checked, const XrXirTarget *target,
    XirCtfeFrameScope *scope, XrCompileRequestControl *control, XrXirArtifact **output,
    XrXirDiagnostic *diagnostic) {
    if (!ctfe_lower_scope_ready(scope))
        return transition_error(XR_XIR_BAD_STRUCTURE, diagnostic);
    return ctfe_lower_finish(scope, lower_borrow(checked, target, scope, control, output, diagnostic));
}

static XrXirStatus artifact_verify_owned_effects(const XrXirArtifact *artifact,
    XrXirEffects **output, const XrXirEffects *source_effects,
    XrXirEffects **receiving_effects, const XirCtfeFrameScope *ctfe_scope,
    XrXirDiagnostic *diagnostic, XrCompileRequestControl *control) {
    if (!artifact || (output && (*output || source_effects || receiving_effects))) return XR_XIR_BAD_STRUCTURE;
    if (!xr_xir_target_unbound(&artifact->target) && !xr_xir_target_is_host(&artifact->target))
        return transition_error(XR_XIR_BAD_LAYOUT, diagnostic);
    if(receiving_effects && (!*receiving_effects || artifact->module.stage!=XR_XIR_CHECKED ||
        (artifact->module.provenance && !xir_effect_kind_is_closed(artifact->module.provenance->kind))))
        return transition_error(XR_XIR_BAD_STRUCTURE,diagnostic);
    if (artifact->evaluation_only>1 ||
        !!artifact->evaluation_only!=xir_effect_evidence_is_evaluation(&artifact->module))
        return transition_error(XR_XIR_BAD_STRUCTURE,diagnostic);
    XrXirCompileContext compile_state = artifact->context;
    XrXirCompileContext *budget = &compile_state;
    XrXirCompileContext limits = *budget;
    XrXirStatus controlled=xir_receive_poll(control);
    if (controlled!=XR_XIR_OK) return transition_error(controlled,diagnostic);
    if (artifact->module.stage == XR_XIR_LOWERED &&
        (XR_XIR_PARANOID || artifact->checked_packet.bytes || artifact->checked_packet.length)) {
        const XrXirCheckedPacket *packet = &artifact->checked_packet;
        if (!packet->bytes || packet->length < 64)
            return transition_error(XR_XIR_BAD_STRUCTURE, diagnostic);
        if (packet->length > SIZE_MAX)
            return transition_error(XR_XIR_BUDGET, diagnostic);


        uint8_t digest[32];XrSHA256Context hash;xr_sha256_init(&hash);
        controlled=xir_compile_resource_status(xir_lower_sha256_span(control,&hash,packet->bytes,packet->length));
        if (controlled!=XR_XIR_OK) return transition_error(controlled,diagnostic);
        xr_sha256_final(&hash,digest);
        if (memcmp(digest, artifact->checked_identity, sizeof(digest)))
            return transition_error(XR_XIR_BAD_STRUCTURE, diagnostic);
        if (artifact->evaluation_only) {
            if (packet->length<76 || memcmp(packet->bytes,"XRCEV\0\0\0",8))
                return transition_error(XR_XIR_BAD_STRUCTURE,diagnostic);
            const XirEvaluationRoot *root=&artifact->module.provenance->evaluation;
            uint32_t wanted[3]={root->caller,root->instruction,root->callee};

            for (uint32_t i=0;i<3;++i) {
                const uint8_t *p=packet->bytes+64+4*i;
                uint32_t actual=(uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
                if (actual!=wanted[i]) return transition_error(XR_XIR_BAD_STRUCTURE,diagnostic);
            }
        } else if (!memcmp(packet->bytes,"XRCEV\0\0\0",8))
            return transition_error(XR_XIR_BAD_STRUCTURE,diagnostic);
    }
    const XrXirProvenance *provenance=artifact->module.provenance;
    if (artifact->module.stage==XR_XIR_CHECKED && provenance && provenance->kind==XR_XIR_EVIDENCE_TEMPLATE) {
        XrXirStatus status=source_semantics_match(&limits,artifact,diagnostic,control);
        if (status!=XR_XIR_OK) return transition_error(status,diagnostic);
        if (!output) return transition_error(xir_receive_poll(control),diagnostic);
    }
    if (artifact->source_facts && (!output || !provenance || provenance->kind!=XR_XIR_EVIDENCE_TEMPLATE))
        return transition_error(XR_XIR_BAD_STRUCTURE,diagnostic);
    if (provenance && xir_effect_kind_is_closed(provenance->kind) && provenance->source &&
        provenance->source->module.provenance &&
        provenance->source->module.provenance->kind==XR_XIR_EVIDENCE_TEMPLATE) {
        const XrXirArtifact *source=provenance->source;
        const XirSourceFacts *facts=source->source_facts;
        /* Common provenance verification below checks this same Source body,
         * effects and permissions on every request. Bind its retained owner,
         * terminal and layout here without running those full checks twice.
         * A separately supplied derivation cannot stand in for stored facts. */
        const XrXirEffects *semantics=facts?facts->effects:source->checked_effects;
        XrXirStatus status;
        if(facts&&(!source_effects||source_effects==facts->effects))
            status=source_facts_input_match(&limits,source,facts,control);
        else status=source_semantics_match(&limits,source,diagnostic,control);
        if (status==XR_XIR_OK) status=xir_effects_source_terminal_input(&limits,(XirEffectInput){&source->module,source->construction,control},semantics);
        if (status==XR_XIR_OK) status=xr_xir_compile_layout_match_verified(source);
        if (status!=XR_XIR_OK) return transition_error(status,diagnostic);
        if (!source_effects) source_effects=semantics;
    }
    XrXirEffects *owned=NULL;
    XirEffectInput input={xr_xir_compile_artifact_module(artifact),artifact->construction,control};
    XrXirStatus status = ctfe_scope ?
        xir_compile_verify_ctfe_effects_input(&limits,input,source_effects,ctfe_scope->reachable,diagnostic) :
        receiving_effects ? (provenance?
        xir_compile_verify_receiving_replay(&limits,input,source_effects,*receiving_effects,diagnostic):
        xir_compile_verify_built_replay(&limits,input,*receiving_effects,diagnostic)) :
        output ? xir_compile_verify_receiving_effects_input(&limits,input,source_effects,&owned,diagnostic) :
        xir_compile_verify_provenance_effects_input(&limits,input,source_effects,diagnostic);
    if (status != XR_XIR_OK) return status;
    if(receiving_effects) { xr_xir_compile_effects_free(*receiving_effects);*receiving_effects=NULL; }
    if (!ctfe_scope) status = xr_xir_compile_layout_match_verified(artifact);
    if (status!=XR_XIR_OK) { xr_xir_compile_effects_free(owned);return transition_error(status,diagnostic); }
    status=xir_receive_poll(control);
    if (status!=XR_XIR_OK) {xr_xir_compile_effects_free(owned);return transition_error(status,diagnostic);}
    if (output) *output=owned;
    return XR_XIR_OK;
}
XrXirStatus xr_xir_compile_artifact_verify(const XrXirArtifact *artifact, XrXirDiagnostic *diagnostic) {
    return artifact_verify_owned_effects(artifact,NULL,NULL,NULL,NULL,diagnostic,NULL);
}
XR_FUNC XrXirStatus xir_artifact_verify(const XrXirArtifact *artifact,
    XrXirDiagnostic *diagnostic,XrCompileRequestControl *control) {
    return artifact_verify_owned_effects(artifact,NULL,NULL,NULL,NULL,diagnostic,control);
}

XR_FUNC XrXirStatus xir_artifact_verify_ctfe(const XrXirArtifact *artifact,
    const XirCtfeFrameScope *scope, XrCompileRequestControl *control) {
    if (!artifact || artifact->module.stage != XR_XIR_LOWERED || !scope || !scope->reachable)
        return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = xir_ctfe_layout_match_verified(artifact, scope, control);
    if (status != XR_XIR_OK) return status;
    return artifact_verify_owned_effects(artifact, NULL, NULL, NULL, scope, NULL, control);
}

/* Raw implementation sources already need full inference. Keep its owner
 * only within specialization so later current reads can replay its evidence. */
XR_FUNC XrXirStatus xir_artifact_verify_raw_source_effects(const XrXirArtifact *artifact,
    XrXirEffects **output,XrXirDiagnostic *diagnostic,XrCompileRequestControl *control) {
    if(!artifact || !output || *output || artifact->module.stage!=XR_XIR_CHECKED ||
        artifact->module.provenance || !artifact->module.declarations || !artifact->module.declarations->implementations)
        return transition_error(XR_XIR_BAD_STRUCTURE,diagnostic);
    return artifact_verify_owned_effects(artifact,output,NULL,NULL,NULL,diagnostic,control);
}

/* An explicit owning collector still returns a new complete derivation.
 * Persistent Source consumers use the separate lifetime lease; this owning
 * interface never returns the Artifact's retained immutable owner. */
XR_FUNC XrXirStatus xr_xir_compile_artifact_verify_owned_effects(const XrXirArtifact *artifact,
    XrXirEffects **output, XrXirDiagnostic *diagnostic) {
    if (!artifact || !output || *output) return transition_error(XR_XIR_BAD_STRUCTURE,diagnostic);
    const XrXirModule *module=xr_xir_compile_artifact_module(artifact);
    if (!module || module->stage!=XR_XIR_CHECKED) return transition_error(XR_XIR_BAD_STAGE,diagnostic);
    if (!module->provenance || module->provenance->kind!=XR_XIR_EVIDENCE_TEMPLATE)
        return transition_error(XR_XIR_BAD_STRUCTURE,diagnostic);
    return artifact_verify_owned_effects(artifact,output,NULL,NULL,NULL,diagnostic,NULL);
}
