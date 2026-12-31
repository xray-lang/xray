/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_module_query.inc.c - Exclusive module and class field loans from owned effects
 *
 * KEY CONCEPT:
 *   A ref argument or a view lends either a binding or a field of a class
 *   object. The call conflicts when the code it runs may touch the same target
 *   by another path. A binding is named, so the terms of that code answer: a
 *   Slice conflicts only with a write to it, a MutSlice and a ref with any
 *   access. An object has no name. The code may change every field of a class
 *   that the types of its arguments, of the module bindings that it uses and of
 *   what its functions hold lead to, and one object of a class is not proven
 *   apart from another. A view that stays in use across a call that does not
 *   receive it is a loan that the call must respect in the same way.
 */
#include "xxir_effect_module_export_internal.h"

struct XirModuleEffectExport { XirModuleEffectExportView view; };
XR_FUNC void xir_effects_module_export_free(XirModuleEffectExport *owned) {
    if (!owned) return;
    xr_compile_resources_free((void *)owned->view.functions);
    xr_compile_resources_free((void *)owned->view.terms);
    xr_compile_resources_free((void *)owned->view.callback_loans);
    xr_compile_resources_free(owned);
}
XR_FUNC XrXirStatus xir_effects_module_export_view(const XirModuleEffectExport *owned, XirModuleEffectExportView *output) {
    if (!owned || !output) return XR_XIR_BAD_STRUCTURE;
    *output = owned->view; return XR_XIR_OK;
}
static bool effect_module_export_kind(uint8_t kind, XirModuleEffectTermKind *output) {
    switch (kind) {
    case EFFECT_MODULE_SLOT: *output=XIR_MODULE_EFFECT_SLOT; return true;
    case EFFECT_MODULE_CALLBACK: *output=XIR_MODULE_EFFECT_CALLBACK; return true;
    case EFFECT_MODULE_CAPTURE: *output=XIR_MODULE_EFFECT_CAPTURE; return true;
    case EFFECT_MODULE_UNKNOWN: *output=XIR_MODULE_EFFECT_UNKNOWN; return true;
    case EFFECT_MODULE_FIELD: *output=XIR_MODULE_EFFECT_FIELD; return true;
    case EFFECT_MODULE_PARAMETER: *output=XIR_MODULE_EFFECT_PARAMETER; return true;
    default: return false;
    }
}
typedef struct EffectModuleProjection {
    const XrXirArtifact *actual, *producer;
    const XrXirProvenance *instance;
    const EffectCheckedRoots *roots;
    size_t term_limit, callback_loan_limit, value_limit, value_origin_limit, access_limit;
    uint32_t module_count, slot_count;
    size_t dependency_count;
} EffectModuleProjection;

/* Check slot owners and dependencies on both sides of allocation. The
 * receiving state layout takes both directly from the Artifact declarations. */
static XrXirStatus effect_module_export_layout(const EffectModuleProjection *projection, size_t *total) {
    const XrXirDeclarations *actual=projection->actual->module.declarations;
    const XrXirDeclarations *source=projection->producer->module.declarations;
    if (!actual || !source || actual->module_count!=projection->module_count ||
        source->module_count!=projection->module_count ||
        actual->slot_count!=projection->slot_count || source->slot_count!=projection->slot_count ||
        (projection->slot_count && (!actual->slots || !source->slots)) ||
        (projection->module_count && (!actual->modules || !source->modules))) return XR_XIR_BAD_STRUCTURE;
    if ((uint64_t)projection->module_count*sizeof(*actual->modules)>SIZE_MAX ||
        (uint64_t)projection->slot_count*sizeof(*actual->slots)>SIZE_MAX) return XR_XIR_OVERFLOW;
    for (uint32_t slot=0;slot<projection->slot_count;++slot) {
        uint32_t owner = actual->slots[slot].module;
        if (owner >= projection->module_count || owner != source->slots[slot].module) return XR_XIR_BAD_STRUCTURE;
    }
    size_t count=0;
    for (uint32_t module=0;module<projection->module_count;++module) {
        const XrXirSourceModule *a=&actual->modules[module], *b=&source->modules[module];
        if (a->dependency_count!=b->dependency_count) return XR_XIR_BAD_STRUCTURE;
        if (a->dependency_count>SIZE_MAX/sizeof(*a->dependencies)-count) return XR_XIR_OVERFLOW;
        if (a->dependency_count && (!a->dependencies || !b->dependencies ||
            memcmp(a->dependencies,b->dependencies,(size_t)a->dependency_count*sizeof(*a->dependencies))))
            return XR_XIR_BAD_STRUCTURE;
        count+=a->dependency_count;
    }
    *total=count;
    return XR_XIR_OK;
}

/* The specializing producer retains its exact Source derivation rather than
 * solving the same facts again for each physical function. Its real origins
 * relocate rows; no absent equation is replaced with an empty summary. */
static XrXirStatus effect_module_producer(const XrXirArtifact *artifact,
    EffectModuleProjection *projection) {
    *projection = (EffectModuleProjection){.actual=artifact,.producer=artifact};
    if (!artifact->program_final && !artifact->checked_effects) {
        const XrXirProvenance *instance=artifact->module.provenance;
        if (!instance || instance->kind!=XR_XIR_EVIDENCE_INSTANCE || !instance->source ||
            !instance->origins || instance->count!=artifact->module.function_count ||
            instance->source==artifact || instance->source->context.resources!=artifact->context.resources)
            return XR_XIR_BAD_STRUCTURE;
        projection->producer=instance->source; projection->instance=instance;
    }
    const XrXirDeclarations *actual=artifact->module.declarations;
    const XrXirDeclarations *source=projection->producer->module.declarations;
    if (!actual || !source || actual->module_count!=source->module_count || actual->slot_count!=source->slot_count)
        return XR_XIR_BAD_STRUCTURE;
    return XR_XIR_OK;
}
static XrXirStatus effect_module_export_projection(const XrXirArtifact *artifact,
    EffectModuleProjection *projection) {
    XrXirStatus status = effect_module_producer(artifact, projection);
    if (status != XR_XIR_OK) return status;
    projection->module_count = artifact->module.declarations->module_count;
    projection->slot_count = artifact->module.declarations->slot_count;
    return effect_module_export_layout(projection, &projection->dependency_count);
}
static XrXirStatus effect_module_export_function(const EffectModuleProjection *projection,
    uint32_t function, uint32_t *origin) {
    *origin=projection->instance ? projection->instance->origins[function].function : function;
    if (*origin>=projection->producer->module.function_count) return XR_XIR_BAD_STRUCTURE;
    const XrXirFunction *actual=&projection->actual->module.functions[function];
    const XrXirFunction *source=&projection->producer->module.functions[*origin];
    const XrXirFunctionIdentity *a=&projection->actual->module.declarations->functions[function];
    const XrXirFunctionIdentity *b=&projection->producer->module.declarations->functions[*origin];
    return actual->parameter_count==source->parameter_count && actual->instruction_count==source->instruction_count &&
        a->module==b->module && a->capture_count==b->capture_count ? XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
}
#include "xxir_effect_iterator_plan.inc.c"

/* A witness can name a source function with no emitted instance. */
static bool effect_module_witness_valid(const EffectModuleProjection *projection, uint32_t function) {
    return !projection->instance || function == UINT32_MAX || function < projection->producer->module.function_count;
}

static XrXirStatus effect_module_export_set(const EffectModuleProjection *projection, uint32_t node, uint8_t property,
    XirModuleEffectSpan *span, size_t *used, XirModuleEffectTerm *terms) {
    const EffectCheckedRoots *roots=projection->roots;
    if (node >= roots->nodes) return XR_XIR_BAD_STRUCTURE;
    if (!roots->module_access) { *span = (XirModuleEffectSpan){0}; return XR_XIR_OK; }
    size_t first = *used; uint32_t visited = 0;
    for (uint32_t m = roots->node[node].module_sets[property]; m != UINT32_MAX;) {
        if (m >= roots->module_members || visited++ >= roots->module_members || *used == SIZE_MAX) return XR_XIR_BAD_STRUCTURE;
        EffectModuleMember member = roots->module_member[m]; XirModuleEffectTermKind kind;
        /* Nothing outside of the function can name a variable of it, and loans of
         * fields are decided here. */
        if (member.node == node && (member.kind == EFFECT_MODULE_VARIABLE || member.kind == EFFECT_MODULE_CONSTANT ||
            member.kind == EFFECT_MODULE_OBJECT)) { m = member.next; continue; }
        if (member.node != node || member.property != property || !effect_module_export_kind(member.kind, &kind)) return XR_XIR_BAD_STRUCTURE;
        if (kind == XIR_MODULE_EFFECT_SLOT && member.identity >= projection->slot_count) return XR_XIR_BAD_STRUCTURE;
        if (property == EFFECT_MODULE_ORIGIN && (kind == XIR_MODULE_EFFECT_PARAMETER ||
            kind == XIR_MODULE_EFFECT_CAPTURE || kind == XIR_MODULE_EFFECT_CALLBACK)) {
            uint32_t owner = roots->node[node].function;
            if (owner >= roots->functions) return XR_XIR_BAD_STRUCTURE;
            if (member.identity >= roots->function[owner].parameters) return XR_XIR_UNSUPPORTED;
        }
        if (!effect_module_witness_valid(projection, member.function)) return XR_XIR_BAD_STRUCTURE;
        if (terms) {
            if (*used>=projection->term_limit) return XR_XIR_BAD_STRUCTURE;
            terms[*used] = (XirModuleEffectTerm){kind,member.identity};
        }
        ++*used; m = member.next;
    }
    *span = (XirModuleEffectSpan){*used == first ? 0 : first,*used - first}; return XR_XIR_OK;
}
static XrXirStatus effect_module_export_loans(const EffectModuleProjection *projection, uint32_t declaration,
    size_t *loans, XirModuleCallbackLoan *destination) {
    const EffectCheckedRoots *roots = projection->roots;
    const EffectCheckFunction *source = &roots->function[declaration];
    uint32_t visited = 0;
    for (uint32_t link = source->callback_loans; link;) {
        if (link > roots->callback_loans || visited++ >= roots->callback_loans || *loans == SIZE_MAX)
            return XR_XIR_BAD_STRUCTURE;
        EffectCheckCallbackLoan from = roots->callback_loan[link - 1];
        XirModuleCallbackLoan relation = from.relation;
        link = from.next;
        if (from.function != declaration || relation.callback_parameter >= source->parameters)
            return XR_XIR_BAD_STRUCTURE;
        if (relation.loan_kind == XIR_MODULE_EFFECT_UNKNOWN) {
            if (relation.loan_parameter >= source->values) return XR_XIR_BAD_STRUCTURE;
            continue;
        }
        if (relation.loan_parameter >= source->parameters ||
            (relation.loan_kind != XIR_MODULE_EFFECT_PARAMETER && relation.loan_kind != XIR_MODULE_EFFECT_CAPTURE))
            return XR_XIR_BAD_STRUCTURE;
        if (!effect_module_witness_valid(projection, from.witness.function)) return XR_XIR_BAD_STRUCTURE;
        if (destination) {
            if (*loans >= projection->callback_loan_limit) return XR_XIR_BAD_STRUCTURE;
            destination[*loans] = relation;
        }
        ++*loans;
    }
    return XR_XIR_OK;
}

/* The validated origin set has one entry per (kind, identity). Resolve
 * the sole lender against the instantiated signature. Captures occupy the
 * physical prefix and can never supply an escaping view. */
static uint32_t effect_module_lender(const EffectCheckedRoots *roots, const EffectCheckFunction *row,
    const XrXirModule *module, uint32_t function, size_t count) {
    if (count != 1) return UINT32_MAX;
    const XrXirFunction *body = &module->functions[function];
    const XrXirTypeNode *result = xr_xir_type_node(module->types, body->result);
    if (!result || result->kind != XR_XIR_TYPE_SLICE) return UINT32_MAX;
    uint32_t link = roots->node[row->result].module_sets[EFFECT_MODULE_ORIGIN];
    const EffectModuleMember *origin = &roots->module_member[link];
    uint32_t p = origin->identity;
    if (origin->kind != EFFECT_MODULE_PARAMETER || p < row->capture_count ||
        p >= body->parameter_count || !body->parameters || body->parameters[p] != body->result)
        return UINT32_MAX;
    return p;
}

static XrXirStatus effect_module_export_terms(EffectModuleProjection *projection, XirModuleEffectExportView *view, bool copy) {
    const EffectCheckedRoots *roots = projection->roots;
    size_t used = 0, value = 0, origins = 0, loans = 0, accesses = 0; XrXirStatus status = XR_XIR_OK;
    for (uint32_t f = 0; f < view->function_count && status == XR_XIR_OK; ++f) {
        uint32_t declaration=0; status=effect_module_export_function(projection,f,&declaration);
        if (status != XR_XIR_OK) return status;
        const EffectCheckFunction *source = effect_checked_root_row(roots, declaration);
        const XrXirModule *module = &projection->actual->module;
        const XrXirFunction *body = &module->functions[f];
        if (!source || source->parameters != body->parameter_count ||
            source->result != source->last || roots->node[source->result].function != declaration ||
            (copy && (value > projection->value_limit || source->values > projection->value_limit - value)))
            return XR_XIR_BAD_STRUCTURE;
        XirModuleEffectFunction row = {.module=source->module,.parameter_count=source->parameters,
            .capture_count=source->capture_count,.result_parameter=UINT32_MAX};
        /* Checked owns read conflicts. Validate the access chain on both
         * passes without reserving space for it in the receiving module. */
        XirModuleEffectSpan access;
        status = effect_module_export_set(projection, source->root, EFFECT_MODULE_ACCESS, &access, &accesses, NULL);
        if (status == XR_XIR_OK)
            status = effect_module_export_set(projection, source->root, EFFECT_MODULE_WRITE, &row.write, &used,
                copy ? (XirModuleEffectTerm *)view->terms : NULL);
        XirModuleEffectSpan result = {0};
        if (status == XR_XIR_OK)
            status = effect_module_export_set(projection, source->result, EFFECT_MODULE_ORIGIN, &result, &origins, NULL);
        if (status == XR_XIR_OK && copy)
            row.result_parameter = effect_module_lender(roots, source, module, f, result.count);
        size_t first_loan = loans;
        if (status == XR_XIR_OK)
            status = effect_module_export_loans(projection, declaration, &loans,
                copy ? (XirModuleCallbackLoan *)view->callback_loans : NULL);
        row.callback_loans=(XirModuleEffectSpan){loans==first_loan?0:first_loan,loans-first_loan};
        if (copy) ((XirModuleEffectFunction *)view->functions)[f] = row;
        if (source->values > SIZE_MAX - value) return XR_XIR_OVERFLOW;
        /* The checked banks precede comptime folding, which can shorten a
         * body. Verify every original local's owner and chain on both passes. */
        for (uint32_t v = 0; v < source->values && status == XR_XIR_OK; ++v) {
            uint32_t node = source->first + v;
            if (roots->node[node].function != declaration) return XR_XIR_BAD_STRUCTURE;
            XirModuleEffectSpan origin;
            status = effect_module_export_set(projection, node, EFFECT_MODULE_ORIGIN, &origin, &origins, NULL);
        }
        value += source->values;
    }
    if (accesses > SIZE_MAX - used || origins > SIZE_MAX - used - accesses) return XR_XIR_BAD_STRUCTURE;
    if (copy && (used!=view->term_count || loans!=view->callback_loan_count || accesses!=projection->access_limit ||
        value!=projection->value_limit || origins!=projection->value_origin_limit))
        return XR_XIR_BAD_STRUCTURE;
    if (!copy) {
        view->term_count=used; view->callback_loan_count=loans;
        projection->value_limit=value; projection->value_origin_limit=origins; projection->access_limit=accesses;
    }
    return status;
}
static XrXirStatus effect_module_export_allocate(const XrXirCompileContext *context, XirModuleEffectExportView *view) {
    XrXirStatus status = XR_XIR_OK;
    view->functions = xir_compile_calloc(context, view->function_count, sizeof(*view->functions), &status);
    view->terms = xir_compile_calloc(context, view->term_count, sizeof(*view->terms), &status);
    view->callback_loans=view->callback_loan_count ?
        xir_compile_calloc(context,view->callback_loan_count,sizeof(*view->callback_loans),&status) : NULL;
    return status;
}
/* Count and copy are separate synchronous reads of the same final input.
 * Compare the construction on both sides of each read. Body correspondence,
 * term walks and layout checks cannot allocate or call out, so a read needs
 * only one pair of comparisons, including for private materializers. */
static XrXirStatus effect_module_export_pass(EffectModuleProjection *projection,
    const XrXirEffects *effects, XirModuleEffectExportView *view, bool copy) {
    const XrXirCompileContext *context = &projection->actual->context;
    const XrXirArtifact *producer = projection->producer;
    XirEffectInput input = {&producer->module, producer->construction, NULL};
    XrXirStatus status = effect_input_facts_match(context, input, effects->input_facts);
    if (status == XR_XIR_OK) status = effect_source_body_current(context, input.module, effects);
    if (status == XR_XIR_OK && !input.module->declarations) return XR_XIR_BAD_STRUCTURE;
    if (status == XR_XIR_OK) status = effect_module_export_terms(projection, view, copy);
    if (status == XR_XIR_OK && copy) {
        size_t dependencies = 0;
        status = effect_module_export_layout(projection, &dependencies);
        if (status == XR_XIR_OK && dependencies != projection->dependency_count) status = XR_XIR_BAD_STRUCTURE;
    }
    if (status == XR_XIR_OK) status = effect_input_facts_match(context, input, effects->input_facts);
    return status;
}
XR_FUNC XrXirStatus xir_effects_module_export_copy(const XrXirArtifact *artifact, XirModuleEffectExport **output) {
    if (!artifact || !output || *output) return XR_XIR_BAD_STRUCTURE;
    if (artifact->module.stage != XR_XIR_CHECKED && artifact->module.stage != XR_XIR_LOWERED) return XR_XIR_BAD_STAGE;
    const XrXirCompileContext *context = &artifact->context;
    EffectModuleProjection projection={0};
    XrXirStatus status=effect_module_export_projection(artifact,&projection);
    if (status!=XR_XIR_OK) return status;
    const XrXirArtifact *producer=projection.producer;
    const XrXirEffects *effects = producer->program_final ? producer->program_final : producer->checked_effects;
    if (!effects || !effect_final_outcomes(effects) || !effects->checked_roots)
        return XR_XIR_BAD_STRUCTURE;
    projection.roots=effects->checked_roots;
    XirModuleEffectExportView measured = {.function_count=artifact->module.function_count,
        .slot_count=projection.slot_count, .module_access_complete=projection.roots->module_access,
        .callback_loans_complete=projection.roots->callback_loans_closed};
    status = effect_module_export_pass(&projection, effects, &measured, false);
    if (status != XR_XIR_OK) return status;
    projection.term_limit=measured.term_count;
    projection.callback_loan_limit=measured.callback_loan_count;
    XirModuleEffectExport *owned = xir_compile_calloc(context, 1, sizeof(*owned), &status);
    if (!owned) return status;
    owned->view = measured;
    status = effect_module_export_allocate(context, &owned->view);
    if (status == XR_XIR_OK) status = effect_module_export_pass(&projection, effects, &owned->view, true);
    if (status != XR_XIR_OK) { xir_effects_module_export_free(owned); return status; }
    *output = owned; return XR_XIR_OK;
}

/* A public signature names the callback and lender by parameter ordinal. What
 * the callback does to a wait of this function is part of the same signature,
 * and only the caller's own task can write what a Slice parameter shows. */
static XrXirStatus effect_interface_loans(const XrXirArtifact *artifact, uint32_t function,
    EffectModuleProjection projection, size_t count, XirInterfaceLoans *output) {
    const EffectCheckFunction *row = &projection.roots->function[function];
    const XrXirFunction *body = &artifact->module.functions[function];
    if (!output || !projection.roots->callback_loans_closed || row->capture_count) return XR_XIR_UNSUPPORTED;
    if (row->parameters != body->parameter_count || !body->parameters) return XR_XIR_BAD_STRUCTURE;
    if (count > UINT32_MAX) return XR_XIR_OVERFLOW;
    XrXirStatus status = XR_XIR_OK;
    XirModuleCallbackLoan *items = xir_compile_calloc(&artifact->context, count, sizeof(*items), &status);
    if (!items) return status;
    projection.callback_loan_limit = count;
    size_t copied = 0;
    status = effect_module_export_loans(&projection, function, &copied, items);
    if (status == XR_XIR_OK && copied != count) status = XR_XIR_BAD_STRUCTURE;
    const XrXirTypes *types = artifact->module.types;
    for (uint32_t i = 0; status == XR_XIR_OK && i < count; ++i) {
        const XirModuleCallbackLoan *loan = &items[i];
        uint32_t p = loan->callback_parameter;
        const XrXirTypeNode *callback = xr_xir_callable_signature(types, body->parameters[p]);
        const XrXirTypeNode *slice = xr_xir_type_node(types, body->parameters[loan->loan_parameter]);
        if (loan->loan_kind != XIR_MODULE_EFFECT_PARAMETER || !slice || slice->kind != XR_XIR_TYPE_SLICE ||
            !callback || xr_xir_function_parameter_escaping(body, p)) status = XR_XIR_UNSUPPORTED;
    }
    if (status == XR_XIR_OK) *output = (XirInterfaceLoans){items, (uint32_t)count};
    else xr_compile_resources_free(items);
    return status;
}

XR_FUNC XrXirStatus xir_effects_interface_contract(const XrXirArtifact *artifact, uint32_t function,
    uint32_t slice_lender, XirInterfaceLoans *terms, XirInterfaceSuspension *output) {
    if (!output || (terms && (terms->items || terms->count))) return XR_XIR_BAD_STRUCTURE;
    XrXirFunctionEffects control;
    XrXirStatus status = xr_xir_checked_control(artifact, function, &control);
    if (status != XR_XIR_OK) return status;
    const EffectCheckedRoots *roots = artifact->checked_effects->checked_roots;
    if (!artifact->module.declarations) return XR_XIR_BAD_STRUCTURE;
    if (!roots->module_access && artifact->module.declarations->slot_count) return XR_XIR_UNSUPPORTED;

    /* Count obligations on the original row. No access sets, values or
     * witnesses have to cross an owner boundary to answer this question. */
    const EffectModuleProjection projection = {.roots = roots, .slot_count = artifact->module.declarations->slot_count};
    const EffectCheckFunction *row = &roots->function[function];
    size_t origins = 0, loans = 0;
    XirModuleEffectSpan span;
    status = effect_module_export_set(&projection, row->result,
        EFFECT_MODULE_ORIGIN, &span, &origins, NULL);
    if (status == XR_XIR_OK) status = effect_module_export_loans(&projection, function, &loans, NULL);
    if (status != XR_XIR_OK) return status;
    if (origins != (slice_lender == UINT32_MAX ? 0u : 1u)) return XR_XIR_UNSUPPORTED;
    if (slice_lender != UINT32_MAX) {
        if (row->parameters != artifact->module.functions[function].parameter_count ||
            row->result != row->last || roots->node[row->result].function != function)
            return XR_XIR_BAD_STRUCTURE;
        if (row->capture_count || !roots->callback_loans_closed ||
            effect_module_lender(roots, row, &artifact->module, function, origins) != slice_lender)
            return XR_XIR_UNSUPPORTED;
    }
    if (loans) {
        status = effect_interface_loans(artifact, function, projection, loans, terms);
        if (status != XR_XIR_OK) return status;
    }
    *output = control.suspend_conditional ? XIR_INTERFACE_BY_CALLBACK :
        control.may_suspend ? XIR_INTERFACE_MAY_SUSPEND : XIR_INTERFACE_SYNC;
    return XR_XIR_OK;
}

/* Read the formal's term even when an independent wait already sets the
 * function bit. The term identifies the parameter, never its witness. */
XR_FUNC XrXirStatus xir_effects_interface_callback(const XrXirArtifact *artifact, uint32_t function,
    uint32_t parameter, XirInterfaceCallback *output) {
    if (!output) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = effect_artifact_row(artifact, function, NULL);
    if (status != XR_XIR_OK) return status;
    const EffectCheckedRoots *roots = artifact->checked_effects->checked_roots;
    const EffectCheckFunction *row = &roots->function[function];
    const XrXirFunction *body = &artifact->module.functions[function];
    if (row->parameters != body->parameter_count || !row->bits || !row->requires) return XR_XIR_BAD_STRUCTURE;
    if (parameter >= row->parameters) return XR_XIR_BAD_VALUE;
    if (!xr_xir_callable_signature(artifact->module.types, body->parameters[parameter]) ||
        xr_xir_function_parameter_escaping(body, parameter)) return XR_XIR_BAD_TYPE;
    const uint32_t bit = effect_suspend_bit(parameter);
    *output = effect_suspend_has(row->requires, bit) ? XIR_INTERFACE_CALLBACK_SYNC :
        effect_suspend_has(effect_check_suspend_bits(roots, row->root), bit) ? XIR_INTERFACE_CALLBACK_FOLLOWED :
        XIR_INTERFACE_CALLBACK_FREE;
    return XR_XIR_OK;
}

/* A default helper has no formals. Its result is the closed equation used
 * by default call substitution, including joins and opaque type bounds. */
XR_FUNC XrXirStatus xir_effects_interface_default_callback(const XrXirArtifact *artifact,
    uint32_t helper, bool *may_suspend) {
    if (!may_suspend) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = effect_artifact_row(artifact, helper, NULL);
    if (status != XR_XIR_OK) return status;
    if (!artifact->module.functions) return XR_XIR_BAD_STRUCTURE;
    const EffectCheckedRoots *roots = artifact->checked_effects->checked_roots;
    const EffectCheckFunction *row = &roots->function[helper];
    const XrXirFunction *body = &artifact->module.functions[helper];
    /* The checked row was validated in its own coordinates. Folding can
     * change the physical instruction count without changing this result. */
    if (!row->default_callback || row->parameters || body->parameter_count || row->result != row->last ||
        roots->node[row->result].function != helper || roots->node[row->result].type != body->result ||
        !xr_xir_callable_signature(artifact->module.types, body->result) ||
        *effect_check_suspend_bits(roots, row->result) & ~EFFECT_SUSPENDS) return XR_XIR_BAD_STRUCTURE;
    *may_suspend = effect_checked_waits(roots, row->result);
    return XR_XIR_OK;
}

/* property selects ACCESS or WRITE terms of the code a call runs. REACH says
 * whether a type leads to the class that declares a field, and is NULL for a
 * field that has no identity. */
typedef struct EffectModuleTarget {
    uint8_t kind, property;
    uint32_t identity;
    XirTypeReach *reach;
} EffectModuleTarget;

static XirReachTarget effect_module_object(EffectModuleTarget target) {
    return (XirReachTarget) {.declaration = target.identity >> XIR_CLASS_FIELD_BITS};
}

/* What the questions about one function of the finished module go by. */
typedef struct EffectModuleQuery {
    const XrXirCompileContext *context;
    const EffectCheckedRoots *roots;
    const XrXirModule *module;
    uint32_t function;
    XrXirStatus status;
} EffectModuleQuery;

static bool effect_module_target_type(EffectModuleTarget target, XrXirType type) {
    return !target.reach || xir_type_reaches(target.reach, effect_module_object(target), type);
}

static bool effect_module_target_matches(const EffectModuleQuery *q, EffectModuleTarget target, EffectModuleMember member) {
    if (target.kind != EFFECT_MODULE_FIELD)
        return member.kind == target.kind && (member.identity == target.identity || target.identity == UINT32_MAX);
    if (member.kind == EFFECT_MODULE_OBJECT) return effect_module_target_type(target, (XrXirType) member.identity);
    const XrXirDeclarations *d = q->module->declarations;
    return (member.kind == EFFECT_MODULE_SLOT || member.kind == EFFECT_MODULE_CONSTANT) &&
        (!d || member.identity >= d->slot_count || effect_module_target_type(target, d->slots[member.identity].type));
}

static void effect_module_conflict_target(EffectModuleTarget target, XirModuleBorrowConflict *conflict) {
    if (target.kind == EFFECT_MODULE_FIELD) conflict->field = target.identity;
    else if (target.kind == EFFECT_MODULE_SLOT) conflict->slot = target.identity;
    else conflict->variable = target.identity;
}

static bool effect_module_conflict_member(const EffectModuleQuery *q, EffectModuleMember member,
    EffectModuleTarget target, XirModuleBorrowConflict *conflict) {
    const EffectCheckedRoots *roots = q->roots;
    if (member.kind == EFFECT_MODULE_CALLBACK) {
        const EffectCheckFunction row = roots->function[q->function];
        /* The caller made this function before the variable existed. */
        if (target.kind == EFFECT_MODULE_VARIABLE && member.identity < row.parameters) return false;
        if (member.identity >= row.parameters) {
            effect_module_conflict_target(target, conflict);
            conflict->unknown = true;
            return true;
        }
        if (!effect_iterator_type(q->module->types, roots->node[row.first + member.identity].type) &&
            !effect_module_unknown(roots, q->module->types, row.first + member.identity)) return false;
        conflict->unknown = true;
    } else if (member.kind == EFFECT_MODULE_UNKNOWN) {
        conflict->unknown = true;
    } else if (!effect_module_target_matches(q, target, member)) {
        return false;
    }
    effect_module_conflict_target(target, conflict);
    conflict->access_function = member.function;
    conflict->access_instruction = member.instruction;
    return true;
}

static bool effect_module_conflict_set(const EffectModuleQuery *q, uint32_t node, uint8_t property,
    EffectModuleTarget target, XirModuleBorrowConflict *conflict) {
    for (uint32_t m = q->roots->node[node].module_sets[property]; m != UINT32_MAX; m = q->roots->module_member[m].next)
        if (effect_module_conflict_member(q, q->roots->module_member[m], target, conflict)) return true;
    return false;
}

static bool effect_module_conflict_call(const EffectModuleQuery *q, EffectCheckCall call,
    EffectModuleTarget target, XirModuleBorrowConflict *conflict) {
    if (call.fixed_effects) return false;
    const EffectCheckedRoots *roots = q->roots;
    EffectCheckFunction callee = roots->function[roots->node[call.target].function];
    XR_DCHECK(roots->node[call.output].function == q->function, "a call belongs to the function that makes it");
    conflict->callee = callee.declaration;
    for (uint32_t m = roots->node[call.target].module_sets[target.property]; m != UINT32_MAX;) {
        EffectModuleMember member = roots->module_member[m];
        m = member.next;
        if (member.kind == EFFECT_MODULE_VARIABLE) continue; /* One of the callee. */
        if (member.kind == EFFECT_MODULE_CALLBACK || member.kind == EFFECT_MODULE_CAPTURE) {
            if (member.identity >= call.count) continue;
            uint32_t actual = roots->argument[call.first + member.identity];
            uint8_t property = member.kind == EFFECT_MODULE_CALLBACK ? target.property : EFFECT_MODULE_ORIGIN;
            if (effect_module_conflict_set(q, actual, property, target, conflict)) return true;
        } else if (effect_module_conflict_member(q, member, target, conflict)) {
            return true;
        }
    }
    return false;
}

/* Checks the objects that the function value NODE holds. The terms of a known
 * function leave them out, because each value holds its own. */
static bool effect_module_conflict_held(const EffectModuleQuery *q, uint32_t node, EffectModuleTarget target,
    XirModuleBorrowConflict *conflict) {
    for (uint32_t m = q->roots->node[node].module_sets[EFFECT_MODULE_ACCESS]; m != UINT32_MAX; m = q->roots->module_member[m].next)
        if (q->roots->module_member[m].kind == EFFECT_MODULE_OBJECT &&
            effect_module_conflict_member(q, q->roots->module_member[m], target, conflict)) return true;
    return false;
}

/* Checks the function that NODE stands for. */
static bool effect_module_conflict_run(const EffectModuleQuery *q, uint32_t node,
    EffectModuleTarget target, XirModuleBorrowConflict *conflict) {
    const EffectCheckNode *run = &q->roots->node[node];
    if (!xr_xir_type_is_callable(q->module->types, run->type)) return false;
    if (!run->erased && !run->callable_opaque) return effect_module_conflict_set(q, node, target.property, target, conflict);
    if (!effect_module_unknown(q->roots, q->module->types, node)) return false;
    effect_module_conflict_target(target, conflict);
    conflict->callee = UINT32_MAX;
    conflict->unknown = true;
    return true;
}

/* Whether an interface lets the code of CALLEE call methods of the types that only its caller knows. */
static bool effect_module_calls_through_types(const XrXirModule *module, int64_t callee) {
    const XrXirGeneric *generic = module->generics ? &module->generics[callee] : NULL;
    for (uint32_t p = 0; generic && generic->constraints && p < generic->parameter_count; ++p)
        if (generic->constraints[p].interface_count) return true;
    return false;
}

/* Checks what the operands lead to. A generic function can do nothing with a
 * value of a type parameter but what the constraints say. Without an interface
 * the types that the callee declares count, and it can hand the value to a
 * function that it was given. What a function holds, it says by its terms where
 * it runs. */
static bool effect_module_conflict_operands(const EffectModuleQuery *q, const XrXirInstruction *op, EffectModuleTarget target,
    XirModuleBorrowConflict *conflict) {
    const XrXirFunction *body = &q->module->functions[q->function];
    const XrXirFunction *callee = (op->op == XR_XIR_CALL || op->op == XR_XIR_INVOKE) && op->immediate >= 0 &&
        op->immediate < q->module->function_count ? &q->module->functions[op->immediate] : NULL;
    const bool declared = callee && !effect_module_calls_through_types(q->module, op->immediate);
    for (uint32_t a = 0; a < op->args[1]; ++a) {
        const uint32_t operand = body->operands[op->args[0] + a];
        const XrXirType given = xr_xir_place_type(q->module->types, body, operand);
        const XrXirType type = declared && a < callee->parameter_count ? callee->parameters[a] : given;
        if (!(effect_module_object_type(q->module->types, type) && effect_module_target_type(target, type)) &&
            !(target.reach && xir_type_reaches_by_running(target.reach, effect_module_object(target), given))) continue;
        effect_module_conflict_target(target, conflict);
        if (callee) conflict->callee = (uint32_t) op->immediate;
        return true;
    }
    return false;
}

/* Checks the code one call instruction runs against one lent target. */
static bool effect_module_borrow_conflict(EffectModuleQuery *q, const XrXirInstruction *op, uint32_t instruction,
    uint32_t argument, EffectModuleTarget target, XirModuleBorrowConflict *conflict) {
    const EffectCheckedRoots *roots = q->roots;
    const EffectCheckFunction row = roots->function[q->function];
    /* The template of an instance has the answer. There a type parameter hides
     * the objects behind it, which the types of the instance would show. */
    if (target.kind == EFFECT_MODULE_FIELD && xir_effect_evidence_is_closed(q->module)) return false;
    if (target.kind == EFFECT_MODULE_FIELD && target.identity != XIR_CLASS_FIELD_ANY) {
        target.reach = xir_type_reach(q->context, q->module->types, roots->reach, &q->status);
        if (!target.reach) return false;
    }
    if (target.kind == EFFECT_MODULE_FIELD && effect_module_borrow_op(op->op) &&
        effect_module_conflict_operands(q, op, target, conflict)) return true;
    for (uint32_t c = roots->node[row.root].calls; c != UINT32_MAX; c = roots->call[c].next) {
        EffectCheckCall call = roots->call[c];
        EffectCheckFunction callee = roots->function[roots->node[call.target].function];
        if (call.instruction != instruction || call.target != callee.root || call.protocol != 2 ||
            ((op->op == XR_XIR_CALL || op->op == XR_XIR_INVOKE) && argument < callee.capture_count)) continue;
        if (effect_module_conflict_call(q, call, target, conflict)) return true;
    }
    /* A step of an Iterator runs the body of the generator that made it. */
    if (xr_xir_op_advances_iterator(op->op) || op->op == XR_XIR_ITERATOR_CLOSE)
        return effect_module_conflict_set(q, row.first + op->args[0], target.property, target, conflict);
    for (uint32_t p = 0; p < row.pending_count; ++p) {
        EffectCheckPending pending = roots->pending[row.pending_first + p];
        if (pending.instruction != instruction) continue;
        if (pending.kind == EFFECT_CHECK_HIGHER_ORDER) {
            if (effect_module_conflict_held(q, pending.receiver, target, conflict)) return true;
            if (!(roots->alias[pending.receiver_alias].module_transfer & EFFECT_MODULE_TRANSFER_EXECUTE)) continue;
            if (effect_module_conflict_run(q, pending.receiver, target, conflict)) return true;
            /* A target that is not known can also call the functions it is given. */
            for (uint32_t a = 0; !pending.receiver_only && a < pending.argument_count; ++a)
                if (effect_module_conflict_run(q, roots->argument[pending.argument_first + a], target, conflict)) return true;
        } else if (!pending.linked && effect_module_requirement_unknown(q->module->types, pending)) {
            effect_module_conflict_target(target, conflict);
            conflict->callee = UINT32_MAX;
            conflict->unknown = true;
            return true;
        }
    }
    return false;
}

/* 1 for a Slice, 2 for a MutSlice, 0 for a value of another type. */
static uint8_t effect_module_view_mode(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return !node ? 0 : node->kind == XR_XIR_TYPE_SLICE ? 1 : node->kind == XR_XIR_TYPE_MUT_SLICE ? 2 : 0;
}

/* What a call must leave alone while a view of this origin is in use. */
static EffectModuleTarget effect_module_view_target(EffectModuleMember origin, uint8_t view) {
    const bool unknown = origin.kind == EFFECT_MODULE_UNKNOWN;
    /* What the code may write is only known for a binding, so for a field all that it uses counts. */
    return (EffectModuleTarget){.kind = unknown ? EFFECT_MODULE_SLOT : origin.kind,
        .property = view == 1 && origin.kind != EFFECT_MODULE_FIELD ? EFFECT_MODULE_WRITE : EFFECT_MODULE_ACCESS,
        .identity = unknown ? UINT32_MAX : origin.identity};
}
/* Whether ORIGIN names storage that code of another function can reach. */
static bool effect_module_shared_origin(const EffectCheckedRoots *roots, EffectCheckFunction row, EffectModuleMember origin) {
    return origin.kind == EFFECT_MODULE_SLOT || origin.kind == EFFECT_MODULE_FIELD || origin.kind == EFFECT_MODULE_VARIABLE ||
        (origin.kind == EFFECT_MODULE_CAPTURE && origin.identity < row.parameters && roots->node[row.first + origin.identity].cell);
}
#define EFFECT_MODULE_NO_CONFLICT (XirModuleBorrowConflict){.slot = UINT32_MAX, .field = XIR_CLASS_FIELD_NONE, \
    .variable = UINT32_MAX, .callee = UINT32_MAX, .loan = UINT32_MAX, \
    .access_function = UINT32_MAX, .access_instruction = UINT32_MAX}

XR_FUNC XrXirStatus xir_effects_view_origin(const XrXirCompileContext *context,
    const XrXirEffects *effects, const XrXirModule *module, uint32_t function, uint32_t value,
    uint32_t field, XirViewOrigin *output) {
    if (!output || !module || !effects || !effects->checked_roots || function >= module->function_count ||
        !xir_effects_context_matches(context, effects, module->function_count)) return XR_XIR_BAD_STRUCTURE;
    *output = (XirViewOrigin){0};
    const EffectCheckedRoots *roots = effects->checked_roots;
    EffectCheckFunction row = roots->function[function];
    if (value >= row.values) return XR_XIR_BAD_STRUCTURE;
    if (!roots->module_access ||
        !effect_module_view_mode(module->types, xr_xir_operand_type(&module->functions[function], value))) return XR_XIR_OK;
    output->known = true;
    for (uint32_t m = roots->node[row.first + value].module_sets[EFFECT_MODULE_ORIGIN]; m != UINT32_MAX;
        m = roots->module_member[m].next) {
        EffectModuleMember origin = roots->module_member[m];
        /* A captured variable is a binding. What a captured view borrows from is not known here. */
        if (origin.kind == EFFECT_MODULE_UNKNOWN || origin.kind == EFFECT_MODULE_CALLBACK ||
            (origin.kind == EFFECT_MODULE_CAPTURE && (origin.identity >= row.parameters ||
                !roots->node[row.first + origin.identity].cell))) output->known = false;
        if (origin.kind != EFFECT_MODULE_FIELD) continue;
        output->object = true;
        output->field |= origin.identity == field || origin.identity == XIR_CLASS_FIELD_ANY ||
            field == XIR_CLASS_FIELD_ANY;
    }
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xir_effects_view_call(const XrXirCompileContext *context,
    const XrXirEffects *effects, const XrXirModule *module, uint32_t function, uint32_t instruction,
    uint32_t value, XirModuleBorrowConflict *output) {
    if (!output || !module || !effects || !effects->checked_roots || function >= module->function_count ||
        !xir_effects_context_matches(context, effects, module->function_count) ||
        instruction >= module->functions[function].instruction_count) return XR_XIR_BAD_STRUCTURE;
    *output = EFFECT_MODULE_NO_CONFLICT;
    const EffectCheckedRoots *roots = effects->checked_roots;
    const XrXirFunction *body = &module->functions[function];
    EffectCheckFunction row = roots->function[function];
    if (value >= row.values) return XR_XIR_BAD_STRUCTURE;
    uint8_t view = effect_module_view_mode(module->types, xr_xir_operand_type(body, value));
    XrXirOp op = body->instructions[instruction].op;
    bool defaulted = op == XR_XIR_CALL_DEFAULT || op == XR_XIR_INVOKE_DEFAULT;
    if (!view || !roots->module_access) return defaulted ? XR_XIR_UNRESOLVED : XR_XIR_OK;
    EffectModuleQuery query = {.context = context, .roots = roots, .module = module, .function = function};
    for (uint32_t m = roots->node[row.first + value].module_sets[EFFECT_MODULE_ORIGIN]; m != UINT32_MAX;
        m = roots->module_member[m].next) {
        EffectModuleMember origin = roots->module_member[m];
        const bool shared = effect_module_shared_origin(roots, row, origin);
        if (defaulted && !shared) return XR_XIR_UNRESOLVED;
        if (shared && effect_module_borrow_conflict(&query, &body->instructions[instruction], instruction, UINT32_MAX,
                effect_module_view_target(origin, view), output)) {
            output->view = view;
            output->loan = value;
            output->named = value >= body->parameter_count &&
                body->instructions[value - body->parameter_count].op == XR_XIR_PLACE_LOAN;
            return XR_XIR_OK;
        }
    }
    return query.status;
}

XR_FUNC XrXirStatus xir_effects_module_borrow_site(const XrXirCompileContext *context,
    const XrXirEffects *effects, const XrXirModule *module, uint32_t function, uint32_t instruction,
    XirModuleBorrowConflict *output) {
    if (!output || !module || !effects || !effects->checked_roots || function >= module->function_count ||
        !xir_effects_context_matches(context, effects, module->function_count) ||
        instruction >= module->functions[function].instruction_count) return XR_XIR_BAD_STRUCTURE;
    XirModuleBorrowConflict conflict = EFFECT_MODULE_NO_CONFLICT;
    const EffectCheckedRoots *roots = effects->checked_roots;
    const XrXirFunction *body = &module->functions[function];
    const XrXirInstruction *op = &body->instructions[instruction];
    if (!effect_module_borrow_op(op->op)) {
        *output = conflict;
        return XR_XIR_OK;
    }
    if (op->args[0] > body->operand_count || op->args[1] > body->operand_count - op->args[0])
        return XR_XIR_BAD_STRUCTURE;
    EffectCheckFunction row = roots->function[function];
    EffectModuleQuery query = {.context = context, .roots = roots, .module = module, .function = function};
    for (uint32_t a = 0; a < op->args[1]; ++a) {
        uint32_t operand = body->operands[op->args[0] + a];
        if (operand >= row.values) return XR_XIR_BAD_STRUCTURE;
        uint8_t view = effect_module_view_mode(module->types, xr_xir_operand_type(body, operand));
        if (view) {
            for (uint32_t m = roots->node[row.first + operand].module_sets[EFFECT_MODULE_ORIGIN]; m != UINT32_MAX;
                m = roots->module_member[m].next) {
                EffectModuleMember origin = roots->module_member[m];
                bool unknown = origin.kind == EFFECT_MODULE_UNKNOWN;
                if (!unknown && !effect_module_shared_origin(roots, row, origin)) continue;
                EffectModuleTarget target = effect_module_view_target(origin, view);
                if (effect_module_borrow_conflict(&query, op, instruction, a, target, &conflict)) {
                    conflict.view = view;
                    conflict.loan = operand;
                    conflict.unknown_owner = unknown;
                    goto done;
                }
            }
            continue;
        }
        if (!effect_module_loan_operand(module->types, body, operand)) continue;
        conflict.loan = operand;
        /* A reference to a whole binding has the origin of the binding. */
        uint32_t lent = row.first + xr_xir_borrowed_binding(body, operand);
        for (uint32_t m = roots->node[lent].module_sets[EFFECT_MODULE_ORIGIN]; m != UINT32_MAX;) {
            EffectModuleMember origin = roots->module_member[m];
            m = origin.next;
            if (origin.kind == EFFECT_MODULE_FIELD || !effect_module_shared_origin(roots, row, origin)) continue;
            EffectModuleTarget target = {.kind = origin.kind, .property = EFFECT_MODULE_ACCESS, .identity = origin.identity};
            if (effect_module_borrow_conflict(&query, op, instruction, a, target, &conflict)) goto done;
        }
        uint32_t field = XIR_CLASS_FIELD_NONE;
        if (xir_class_field_root(module->types, body, operand, &field)) {
            EffectModuleTarget target = {.kind = EFFECT_MODULE_FIELD, .property = EFFECT_MODULE_ACCESS, .identity = field};
            if (effect_module_borrow_conflict(&query, op, instruction, a, target, &conflict)) goto done;
        }
    }
done:
    *output = conflict;
    return query.status;
}

static XrXirStatus effect_module_borrows_verify(const XrXirCompileContext *context,
    const XrXirModule *module, const XrXirEffects *effects, XrXirDiagnostic *diagnostic) {
    if (!effects || !effects->checked_roots) return XR_XIR_BAD_STRUCTURE;
    if (!effects->checked_roots->module_access) return XR_XIR_OK;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        const XrXirFunction *function = &module->functions[f];
        for (uint32_t i = 0; i < function->instruction_count; ++i) {
            XirModuleBorrowConflict conflict = {0};
            XrXirStatus status = xir_effects_module_borrow_site(context, effects, module, f, i, &conflict);
            if (status != XR_XIR_OK) return status;
            if (conflict.field != XIR_CLASS_FIELD_NONE) {
                *diagnostic = (XrXirDiagnostic){XR_XIR_BAD_TYPE, f, UINT32_MAX, i,
                    XR_XIR_DIAGNOSTIC_FIELD_BORROW,0};
                return XR_XIR_BAD_TYPE;
            }
            if (!xir_module_borrow_conflicts(&conflict)) continue;
            *diagnostic = (XrXirDiagnostic){XR_XIR_BAD_TYPE, f, UINT32_MAX, i,
                conflict.unknown ? XR_XIR_DIAGNOSTIC_MODULE_BORROW_UNKNOWN : XR_XIR_DIAGNOSTIC_MODULE_BORROW_ACCESS,0};
            return XR_XIR_BAD_TYPE;
        }
    }
    return XR_XIR_OK;
}
