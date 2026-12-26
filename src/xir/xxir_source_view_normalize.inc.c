/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_view_normalize.inc.c - Transactional Source lifetime relocation
 */
#include "xxir_view_normalize_internal.h"
#include "xxir_source_view_construction.inc.c"
static void *source_view_copy(SourceContext *ctx,const void *input,size_t count,size_t element) {
    if (!count) return NULL;
    void *output=source_alloc(ctx,count,element);
    if (!output || !((ctx)->diagnostic.status == XR_XIR_OK)) return NULL;
    memcpy(output,input,count*element);return output;
}
static bool source_view_value(SourceContext *ctx,const XirViewNormalizedFunction *map,
    uint32_t parameters,uint32_t *value) {
    if (*value==UINT32_MAX) return true;
    if (*value>=(uint64_t)parameters+map->old_instructions)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Source lifetime value identity is invalid");
    *value=map->values[*value];return true;
}
static bool source_view_instruction(SourceContext *ctx,const XirViewNormalizedFunction *map,
    uint32_t parameters,uint32_t *instruction) {
    if (*instruction==UINT32_MAX) return true;
    if (*instruction>=map->old_instructions)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Source lifetime instruction identity is invalid");
    uint32_t value=parameters+*instruction;
    if (!source_view_value(ctx,map,parameters,&value)) return false;
    *instruction=value-parameters;return true;
}
static bool source_view_debug_handlers(SourceContext *ctx,const XirViewNormalizedFunction *map,
    uint32_t parameters,SourceFunction *body) {
    XrXirSourceDebugHandler *handlers=source_view_copy(ctx,body->debug_handlers,body->handler_count,sizeof(*handlers));
    XrXirSourceDebugRoute *routes=source_view_copy(ctx,body->debug_routes,body->route_count,sizeof(*routes));
    if ((body->handler_count && !handlers) || (body->route_count && !routes)) return false;
    for (uint32_t h=0;h<body->handler_count;++h) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK) || !source_view_value(ctx,map,parameters,&handlers[h].error) ||
            !source_view_instruction(ctx,map,parameters,&handlers[h].propagation)) return false;
        XrXirSourceDebugSelector *selectors=source_view_copy(ctx,handlers[h].selectors,
            handlers[h].selector_count,sizeof(*selectors));
        if (handlers[h].selector_count && !selectors) return false;
        for (uint32_t s=0;s<handlers[h].selector_count;++s) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK) || !source_view_instruction(ctx,map,parameters,&selectors[s].first) ||
                !source_view_instruction(ctx,map,parameters,&selectors[s].accepted) ||
                !source_view_instruction(ctx,map,parameters,&selectors[s].rejected)) return false;
        }
        handlers[h].selectors=selectors;
    }
    for (uint32_t r=0;r<body->route_count;++r) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK) || !source_view_instruction(ctx,map,parameters,&routes[r].instruction) ||
            !source_view_instruction(ctx,map,parameters,&routes[r].edge) ||
            !source_view_value(ctx,map,parameters,&routes[r].error)) return false;
    }
    body->debug_handlers=handlers;body->debug_routes=routes;return true;
}
static bool source_view_debug(SourceContext *ctx,uint32_t f,const XirViewNormalization *n,SourceFunction *body) {
    const XrXirFunction *old=ctx->functions+f,*function=n->bodies+f;
    const XirViewNormalizedFunction *map=n->functions+f;
    if (body->debug_points) {
        XrXirSourceDebugPoint *points=source_alloc(ctx,function->instruction_count,sizeof(*points));
        if (!points) return false;
        for (uint32_t i=0;i<old->instruction_count;++i) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            uint32_t destination=map->values[old->parameter_count+i]-old->parameter_count;
            points[destination]=body->debug_points[i];
        }
        body->debug_points=points;
    }
    XrXirSourceDebugBinding *bindings=source_view_copy(ctx,body->debug_bindings,
        body->debug_binding_count,sizeof(*bindings));
    XrXirSourceDebugThrow *throws=source_view_copy(ctx,body->debug_throws,body->throw_count,sizeof(*throws));
    if ((body->debug_binding_count && !bindings) || (body->throw_count && !throws)) return false;
    for (uint32_t b=0;b<body->debug_binding_count;++b)
        if (!((ctx)->diagnostic.status == XR_XIR_OK) || !source_view_value(ctx,map,old->parameter_count,&bindings[b].value)) return false;
    for (uint32_t t=0;t<body->throw_count;++t) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK) || !source_view_instruction(ctx,map,old->parameter_count,&throws[t].instruction) ||
            !source_view_value(ctx,map,old->parameter_count,&throws[t].operand)) return false;
    }
    body->debug_bindings=bindings;body->debug_throws=throws;
    return source_view_debug_handlers(ctx,map,old->parameter_count,body);
}
static bool source_view_roots(SourceContext *ctx,uint32_t f,const XirViewNormalization *n,SourceFunction *body) {
    const XrXirFunction *old=ctx->functions+f,*function=n->bodies+f;
    const XirViewNormalizedFunction *map=n->functions+f;
    if (body->root_values && body->count!=old->instruction_count)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Source lifetime root inventory is stale");
    SourceRootValue *roots=source_alloc(ctx,function->instruction_count,sizeof(*roots));
    if (!roots) return false;
    for (uint32_t i=0;i<function->instruction_count;++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        roots[i]=(SourceRootValue){.declared=XR_XIR_UNIT,.peer=UINT32_MAX};
    }
    for (uint32_t i=0;i<old->instruction_count;++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        uint32_t at=map->values[old->parameter_count+i]-old->parameter_count;
        roots[at]=body->root_values?body->root_values[i]:(SourceRootValue){.declared=old->instructions[i].type,.peer=UINT32_MAX};
        if (!source_view_value(ctx,map,old->parameter_count,&roots[at].peer)) return false;
    }
    body->root_values=roots;
    if (body->constructor_places) {
        uint32_t nominal=ctx->identities[f].nominal_owner;
        if (!nominal || nominal>ctx->nominals.count)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Source constructor lifetime owner is invalid");
        uint32_t count=ctx->nominals.declarations[nominal-1u].field_count;
        body->constructor_places=source_view_copy(ctx,body->constructor_places,count,sizeof(*body->constructor_places));
        if (count && !body->constructor_places) return false;
        for (uint32_t i=0;i<count;++i)
            if (!source_view_value(ctx,map,old->parameter_count,body->constructor_places+i)) return false;
    }
    return true;
}
/* A snapshot keeps its code; only its names of the executable function move. */
static bool source_view_regions(SourceContext *ctx,const XirViewNormalizedFunction *map,uint32_t parameters,SourceFunction *body) {
    const XrXirInitializationRegion *sources=body->initialization_regions;
    XrXirInitializationRegion **tail=&body->initialization_regions;
    for (const XrXirInitializationRegion *source=sources;source;source=source->next) {
        uint32_t values=parameters+source->function.instruction_count;
        XrXirInitializationRegion *copy=source_view_copy(ctx,source,1,sizeof(*copy));
        if (!copy) return false;
        *tail=copy;tail=&copy->next;
        copy->values=source_view_copy(ctx,source->values,(size_t)values+1u,sizeof(*copy->values));
        if (!copy->values) return false;
        for (uint32_t v=0;v<values;++v)
            if (!source_view_value(ctx,map,parameters,&copy->values[v])) return false;
        if (!copy->parent) copy->checkpoint=map->boundaries[copy->checkpoint];
    }
    for (XrXirInitializationRegion *copy=body->initialization_regions;copy;copy=copy->next) {
        if (!copy->parent) continue;
        XrXirInitializationRegion *parent=body->initialization_regions;
        for (const XrXirInitializationRegion *source=sources;source!=copy->parent;source=source->next) parent=parent->next;
        copy->parent=parent;
    }
    return true;
}
static SourceRootQuery *source_view_queries(SourceContext *ctx,const XirViewNormalization *n) {
    SourceRootQuery *head=NULL,**next=&head;
    for (SourceRootQuery *q=ctx->root_queries;q;q=q->next) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return NULL;
        SourceRootQuery *copy=source_view_copy(ctx,q,1,sizeof(*q));if (!copy) return NULL;
        if (q->function>=ctx->function_count) {source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Source lifetime query function is invalid");return NULL;}
        const XirViewNormalizedFunction *map=n->functions+q->function;
        if (map->instructions && !source_view_value(ctx,map,ctx->functions[q->function].parameter_count,&copy->value)) return NULL;
        copy->next=NULL;*next=copy;next=&copy->next;
    }
    return head;
}
/* Uses that no view or pointer allows, whatever else borrows the same data. */
static const char *source_view_use_refused(const SourceContext *ctx,const XrXirDiagnostic *diagnostic) {
    if (diagnostic->function>=ctx->function_count) return NULL;
    const XrXirFunction *body=ctx->functions+diagnostic->function;
    if (diagnostic->instruction>=body->instruction_count) return NULL;
    const XrXirInstruction *op=body->instructions+diagnostic->instruction;
    if (op->op==XR_XIR_FUNCTION_REF && xr_xir_operand_table_range_valid(body,op))
        for (uint32_t a=0;a<op->args[1];++a)
            if (source_type_holds_pointer(ctx,xr_xir_operand_type(body,body->operands[op->args[0]+a])))
                return "E0383: a closure cannot capture a pointer, because nothing keeps its data alive";
    if (op->op!=XR_XIR_LOCAL_NEW && op->op!=XR_XIR_PLACE_WRITE) return NULL;
    const XrXirType stored=xr_xir_operand_type(body,op->args[op->op==XR_XIR_PLACE_WRITE]);
    uint32_t flags=0;
    return source_type_holds_pointer(ctx,stored) ||
        (xr_xir_compile_view_type_flags(&ctx->compile,&ctx->types,stored,&flags)==XR_XIR_OK && flags) ?
        "E0383: a variable that holds a view or a pointer cannot be assigned again" : NULL;
}
/* A loan that is still used forbids what the instruction does to its owner. */
static XrXirStatus source_view_failure(SourceContext *ctx,const XrXirDiagnostic *diagnostic,XrXirStatus status) {
    SourceNode *site=NULL;XrXirSourceRange range={0};
    const char *refused=status==XR_XIR_BAD_VALUE || status==XR_XIR_UNRESOLVED ?
        source_view_use_refused(ctx,diagnostic) : NULL;
    if (status==XR_XIR_BUDGET && source_growth_explain(ctx)) return ctx->diagnostic.status;
    if (diagnostic->function<ctx->function_count) {
        const SourceFunction *body=ctx->bodies+diagnostic->function;
        site=body->node;ctx->module=body->module;
        if (body->debug_points && diagnostic->instruction<ctx->functions[diagnostic->function].instruction_count)
            range=body->debug_points[diagnostic->instruction].range;
    }
    source_fail(ctx,site,status,status==XR_XIR_BUDGET ? "the program is too large to check" :
        diagnostic->reason==XR_XIR_DIAGNOSTIC_CALLBACK_LOAN_UNRESOLVED && status==XR_XIR_UNRESOLVED ?
        "a callback that takes a Slice must be known to only read it" :
        status==XR_XIR_BAD_STRUCTURE ? "internal compiler error: the loans of this function cannot be read" :
        refused ? refused : SOURCE_LOAN_CONFLICT);
    if (range.line>0) {ctx->diagnostic.module=range.module;ctx->diagnostic.line=range.line;ctx->diagnostic.column=range.column;}
    return ctx->diagnostic.status;
}
static XrXirStatus source_view_checked_copy(void *owner,const XrXirModule *module,
    uint32_t function,bool *preserved) {
    SourceContext *ctx=owner;
    if (!ctx || !module || !preserved) return XR_XIR_BAD_STRUCTURE;
    *preserved=false;
    if (module->functions!=ctx->functions || module->function_count!=ctx->function_count ||
        function>=ctx->function_count) return XR_XIR_BAD_STRUCTURE;
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return ctx->diagnostic.status;
    const SourceFunction *body=ctx->bodies+function;
    if (!body->checked_library) return XR_XIR_OK;
    const XrXirDeclarations *declarations=module->declarations;
    if (!ctx->graph || !declarations || declarations->functions!=ctx->identities ||
        declarations->modules!=ctx->modules || declarations->module_count!=ctx->module_count ||
        body->module>=declarations->module_count || declarations->functions[function].module!=body->module ||
        body->node || body->recipes || body->parameters!=module->functions[function].parameters)
        return XR_XIR_BAD_STRUCTURE;
    /* Installed core bodies are current owned copies outside the module graph.
     * They undergo ordinary normalization and claim no preserved artifact. */
    if (body->module>=(uint32_t)ctx->graph->spec_count) return XR_XIR_OK;
    const XrModuleSpec *spec=ctx->graph->specs+body->module;
    if (spec->representation!=XR_MODULE_CHECKED_LIBRARY) return XR_XIR_OK;
    const XrXirArtifact *artifact=source_owned_artifact(spec);
    if (!artifact) return XR_XIR_BAD_STRUCTURE;
    const XrXirModule *library=xr_xir_compile_artifact_module(artifact);
    const XrXirCompileContext *context=xr_xir_compile_artifact_context(artifact);
    if (!artifact || !library || library->stage!=XR_XIR_CHECKED || library->linkage_kind!=XR_XIR_LIBRARY ||
        !context || context->resources!=ctx->compile.resources) return XR_XIR_BAD_STRUCTURE;
    SourceLibraryUnit *unit=source_library_unit(ctx,library);
    if (!unit) return ctx->diagnostic.status==XR_XIR_OK?XR_XIR_BAD_STRUCTURE:ctx->diagnostic.status;
    if (unit->artifact!=artifact || unit->construction!=xr_xir_compile_artifact_construction(artifact) ||
        body->node || body->recipes || body->parameters!=module->functions[function].parameters)
        return XR_XIR_BAD_STRUCTURE;
    *preserved=true;return XR_XIR_OK;
}

static bool source_view_effect_contract(SourceContext *ctx,uint32_t f,const XirViewNormalization *n,
    SourceFunction *body,XrXirFunctionEffectContract *contract) {
    const XirViewNormalizedFunction *map=&n->functions[f];
    if (!map->instructions) return true;
    if (body->library_effect)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"checked library effect coordinates changed");
    uint32_t parameters=ctx->functions[f].parameter_count;
    uint64_t capacity=(uint64_t)parameters+n->bodies[f].instruction_count;
    if (capacity>UINT32_MAX || contract->formula.term_count>capacity ||
        contract->value_count!=body->effect_value_capacity || contract->binding_count>body->effect_binding_capacity ||
        contract->values!=(contract->value_count?body->effect_values:NULL) ||
        contract->bindings!=(contract->binding_count?body->effect_bindings:NULL))
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Source effect lifetime inventory changed shape");
    body->effect_terms=capacity?source_alloc(ctx,(size_t)capacity,sizeof(*body->effect_terms)):NULL;
    body->effect_values=source_view_copy(ctx,contract->values,contract->value_count,sizeof(*body->effect_values));
    body->effect_bindings=source_view_copy(ctx,contract->bindings,contract->binding_count,sizeof(*body->effect_bindings));
    if ((capacity&&!body->effect_terms) || (contract->value_count&&!body->effect_values) ||
        (contract->binding_count&&!body->effect_bindings)) return false;
    body->effect_binding_capacity=contract->binding_count;
    for (uint32_t t=0;t<contract->formula.term_count;++t) {
        body->effect_terms[t]=contract->formula.terms[t];
        if (body->effect_terms[t].kind==XR_XIR_ROOT_TERM_CONTEXT_CALL &&
            !source_view_instruction(ctx,map,parameters,&body->effect_terms[t].index)) return false;
    }
    for (uint32_t v=0;v<contract->value_count;++v)
        if (!source_view_instruction(ctx,map,parameters,&body->effect_values[v].instruction)) return false;
    for (uint32_t b=0;b<contract->binding_count;++b)
        if (!source_view_instruction(ctx,map,parameters,&body->effect_bindings[b].instruction) ||
            !source_view_value(ctx,map,parameters,&body->effect_bindings[b].value)) return false;
    contract->formula.terms=contract->formula.term_count?body->effect_terms:NULL;
    contract->values=contract->value_count?body->effect_values:NULL;
    contract->bindings=contract->binding_count?body->effect_bindings:NULL;
    return true;
}

static bool source_view_effects(SourceContext *ctx,const XirViewNormalization *n,
    SourceFunction *bodies,XrXirProvenance **output) {
    *output=NULL;
    if (!ctx->effect_evidence) return true;
    if (ctx->effect_evidence->contract_count!=ctx->function_count || !ctx->effect_evidence->contracts)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Source effect lifetime owner changed shape");
    XrXirProvenance *evidence=source_view_copy(ctx,ctx->effect_evidence,1,sizeof(*evidence));
    if (!evidence) return false;
    evidence->contracts=source_view_copy(ctx,ctx->effect_evidence->contracts,
        ctx->function_count,sizeof(*evidence->contracts));
    if (!evidence->contracts) return false;
    for (uint32_t f=0;f<ctx->function_count;++f)
        if (!source_request_poll(ctx,NULL) ||
            !source_view_effect_contract(ctx,f,n,bodies+f,evidence->contracts+f)) return false;
    *output=evidence;
    return true;
}

static XrXirStatus source_view_normalize(SourceContext *ctx,const XrXirModule *module,XrXirDiagnostic *diagnostic) {
    XirViewNormalization *n=NULL;
    XirViewNormalizationSource source={module,ctx,source_view_checked_copy,ctx->semantic_prepare,ctx->request};
    XrXirStatus status=xir_compile_view_normalize_source_verified(&ctx->compile,module,&source,&n,diagnostic);
    if (status!=XR_XIR_OK) return status;
    XrXirConstruction *construction=NULL;
    XrXirFunction *functions=source_alloc(ctx,ctx->function_capacity,sizeof(*functions));
    SourceFunction *bodies=source_alloc(ctx,ctx->function_capacity,sizeof(*bodies));
    uint64_t added=0;
    if (!functions || !bodies) goto source_failure;
    for (uint32_t f=0;f<ctx->function_count;++f) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto source_failure;
        functions[f]=n->bodies[f];bodies[f]=ctx->bodies[f];
        if (!n->functions[f].instructions) continue;
        added+=functions[f].instruction_count-ctx->functions[f].instruction_count;
        if (added>ctx->remaining_instructions) {source_fail(ctx,NULL,XR_XIR_BUDGET,"Source lifetime instructions exhausted");goto source_failure;}
        functions[f].instructions=source_view_copy(ctx,functions[f].instructions,functions[f].instruction_count,sizeof(*functions[f].instructions));
        functions[f].blocks=source_view_copy(ctx,functions[f].blocks,functions[f].block_count,sizeof(*functions[f].blocks));
        functions[f].operands=source_view_copy(ctx,functions[f].operands,functions[f].operand_count,sizeof(*functions[f].operands));
        if (!functions[f].instructions || !functions[f].blocks || (functions[f].operand_count && !functions[f].operands) ||
            !source_view_roots(ctx,f,n,bodies+f) || !source_view_regions(ctx,n->functions+f,functions[f].parameter_count,bodies+f) ||
            !source_view_debug(ctx,f,n,bodies+f)) goto source_failure;
        bodies[f].count=functions[f].instruction_count;bodies[f].operands=(uint32_t *)functions[f].operands;
        bodies[f].operand_count=bodies[f].operand_capacity=functions[f].operand_count;
    }
    SourceRootQuery *queries=source_view_queries(ctx,n);if (ctx->diagnostic.status!=XR_XIR_OK) goto source_failure;
    XrXirProvenance *effect_evidence=NULL;
    if (!source_view_effects(ctx,n,bodies,&effect_evidence)) goto source_failure;
    XrXirModule replacement=*module;replacement.functions=functions;replacement.provenance=effect_evidence;
    if (!source_view_construction(ctx,n,&construction)) goto source_failure;
#if XR_XIR_PARANOID
    status=xir_compile_view_prepare_ordinary(&ctx->compile,(XirEffectInput){&replacement,construction,ctx->request},diagnostic);
    for (uint32_t f=0;status==XR_XIR_OK && f<ctx->function_count;++f)
        if (bodies[f].initialization_regions)
            status=xr_xir_compile_initialization_check(&ctx->compile,&replacement,f,bodies[f].initialization_regions,diagnostic);
    if (status==XR_XIR_OK) status=xir_compile_view_return_origins_verified(&ctx->compile,(XirEffectInput){&replacement,construction,ctx->request},diagnostic);
#endif
    if (status==XR_XIR_OK) status=xir_effects_relocate_prepared(&ctx->compile,
        ctx->semantic_prepare,&replacement,n,ctx->request);
    if (status==XR_XIR_OK) status=xir_effects_accept_view_normalization(&ctx->compile,
        ctx->semantic_prepare,&replacement,n,ctx->request);
#if XR_XIR_PARANOID
    if (status==XR_XIR_OK) {
        XirViewLiveRequest request={.diagnostic=diagnostic,.control=ctx->request};
        status=xir_compile_view_liveness_loans_verified(&ctx->compile,&replacement,ctx->semantic_prepare,&request);
    }
    if (status==XR_XIR_OK) status=xir_compile_view_roots_verified(&ctx->compile,(XirEffectInput){&replacement,construction,ctx->request},NULL,NULL,diagnostic);
#endif
    if (status==XR_XIR_OK) {
        xr_xir_compile_construction_free(ctx->construction);
        ctx->view_normalized=true;
        ctx->construction=construction;construction=NULL;
        ctx->effect_evidence=effect_evidence;
        ctx->functions=functions;ctx->bodies=bodies;ctx->root_queries=queries;ctx->remaining_instructions-=(uint32_t)added;
    }
    xr_xir_compile_construction_free(construction);xir_compile_view_normalization_free(n);return status;
source_failure:
    xr_xir_compile_construction_free(construction);xir_compile_view_normalization_free(n);
    return ctx->diagnostic.status==XR_XIR_OK?status:ctx->diagnostic.status;
}

/* The numeric effects belong to this exact relocated SSA generation. Access
 * still runs before declaration obligations and before any Checked publication. */
static void source_effect_explain(void *,const XrXirModule *,const XrXirEffects *,const XrXirDiagnostic *);
static XrXirStatus source_view_admit(void *owner,const XrXirModule *module,
    const XrXirEffects *effects,XrXirDiagnostic *diagnostic) {
    SourceContext *ctx=owner;
    if (!ctx->view_normalized) {
        bool needed=false;
        if (!source_view_preparation_needed(ctx,&needed)) return ctx->diagnostic.status;
        if (!needed) return XR_XIR_OK;
    }
    XrXirStatus status=xir_compile_view_cell_access_verified_input(&ctx->compile,
        (XirEffectInput){module,ctx->construction,ctx->request},effects,diagnostic);
    if (status==XR_XIR_BAD_VALUE && diagnostic->reason!=XR_XIR_DIAGNOSTIC_NONE && diagnostic->function<module->function_count) {
        source_effect_explain(ctx,module,effects,diagnostic);
        if (ctx->diagnostic.status!=XR_XIR_OK) return ctx->diagnostic.status;
    }
    if (status!=XR_XIR_OK) status=source_view_failure(ctx,diagnostic,status);
    return status;
}
