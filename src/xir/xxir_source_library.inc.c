/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_library.inc.c - Checked library declaration import
 *
 * KEY CONCEPT: Checked definitions enter the existing inventory without an AST.
 */
#include "xxir_internal.h"
#include "xxir_library_catalog_internal.h"
#include "xxir_library_import_shape.inc.c"
#include "xxir_source_library_names.inc.c"
#include "xxir_source_receive_control.inc.c"
static bool source_library_display_names(SourceContext *,uint32_t,const XrXirLiteral *,const uint32_t *,uint32_t);
static bool source_owned_checked(const XrModuleSpec *spec) {
    return spec->representation==XR_MODULE_CHECKED_LIBRARY || spec->representation==XR_MODULE_CHECKED_HISTORY;
}
static const XrXirArtifact *source_owned_artifact(const XrModuleSpec *spec) {
    return spec->representation==XR_MODULE_CHECKED_HISTORY ? (spec->history ? spec->history->checked : NULL) :
        spec->representation==XR_MODULE_CHECKED_LIBRARY && spec->resource ? spec->resource->checked : NULL;
}
static uint32_t source_owned_module(const XrModuleSpec *spec) {
    return spec->representation==XR_MODULE_CHECKED_HISTORY ? spec->history_module :
        spec->resource ? spec->resource->checked_module : UINT32_MAX;
}
static bool source_library_view(SourceContext *ctx,uint32_t module,
    const XrXirArtifact *artifact,const XrXirModule *library) {
    const XrModuleResourceBinding *resource=ctx->graph->specs[module].resource;
    if(!resource || resource->checked!=artifact)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Checked library resource is missing");
    const XrXirDeclarations *d = library->declarations;
    const XrModuleSpec *spec = &ctx->graph->specs[module];
    if (!d || resource->checked_module >= d->module_count) {
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Checked library module ordinal is invalid");
    }
    const XrXirSourceModule *view = &d->modules[resource->checked_module];
    size_t length = source_text_size(ctx,spec->canonical);
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (view->name_length != length || spec->dep_count < 0 ||
        (uint32_t)spec->dep_count != view->dependency_count ||
        resource->dependency_count != view->dependency_count ||
        (view->dependency_count && !resource->dependencies)) {
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Checked library module view disagrees with its declaration");
    }
    uint32_t progress=0;
    for (size_t byte = 0; byte < length; ++byte) {
        if (!source_receive_step(ctx,&progress)) return false;
        if (view->name[byte] != spec->canonical[byte]) {
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Checked library module identity is invalid");
        }
    }
    for (uint32_t e = 0; e < view->dependency_count; ++e) {
        if (!source_receive_step(ctx,&progress)) return false;
        const XrModuleResourceBinding *edge = resource->dependencies[e];
        int target = spec->dep_indices[e];
        if (!edge || edge->checked != artifact || edge->checked_module != view->dependencies[e] ||
            target < 0 || target >= ctx->graph->spec_count || ctx->graph->specs[target].resource != edge) {
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Checked library dependency view is invalid");
        }
    }
    return source_request_poll(ctx,NULL);
}
/* Checked decode and catalog publication already proved effects, ranges and
 * import shape for this immutable template. A different structural budget
 * must still admit the complete input before any reachable subset is used. */
static bool source_library_admitted(const SourceContext *ctx,const XrXirArtifact *artifact) {
#if XR_XIR_PARANOID
    (void)ctx;
    (void)artifact;
    return false;
#else
    const XrXirCompileLimits *a=&artifact->context.limits,*b=&ctx->compile.limits;
    return artifact->module.stage==XR_XIR_CHECKED && !artifact->evaluation_only &&
        artifact->module.provenance && artifact->module.provenance->kind==XR_XIR_EVIDENCE_TEMPLATE &&
        artifact->source_facts && artifact->checked_effects &&
        a->functions==b->functions && a->parameters==b->parameters && a->blocks==b->blocks &&
        a->instructions==b->instructions && a->frame_bytes==b->frame_bytes;
#endif
}
static const XrXirModule *source_library_module(SourceContext *ctx,uint32_t module) {
    if (!source_request_poll(ctx,NULL)) return NULL;
    const XrModuleResourceBinding *resource=ctx->graph->specs[module].resource;
    const XrXirLibraryCatalog *catalog=ctx->graph->resolver ? ctx->graph->resolver->config.catalog : NULL;
    if (catalog && !xir_library_catalog_owns(catalog,resource)) {
        source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Checked library binding is not owned by this catalog");return NULL;
    }
    if(!resource||!resource->checked){source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Checked library resource is missing");return NULL;}
    const XrXirArtifact *artifact=resource->checked;
    const XrXirCompileContext *owner=xr_xir_compile_artifact_context(artifact);
    if (!owner || owner->resources!=ctx->compile.resources) {
        source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Checked library has a foreign resource owner");return NULL;
    }
    if (catalog && (!xr_xir_target_is_host(&ctx->target) || !xr_xir_target_equal(&artifact->target,&ctx->target))) {
        source_fail(ctx,NULL,XR_XIR_BAD_LAYOUT,"Checked library target does not match this request");return NULL;
    }
    const XrXirModule *library=xr_xir_compile_artifact_module(artifact);
    if(library->linkage_kind!=XR_XIR_LIBRARY||!library->function_count){
        source_fail(ctx,NULL,XR_XIR_BAD_STAGE,"Checked library kind is required");return NULL;
    }
    if (!catalog || !source_library_admitted(ctx,artifact)) {
        const XrXirConstruction *construction=xr_xir_compile_artifact_construction(artifact);
        XrXirStatus status=xir_compile_verify_effects_input(&ctx->compile,(XirEffectInput){library,construction,ctx->request},NULL,NULL);
        if(status!=XR_XIR_OK){source_fail(ctx,NULL,status,"Checked library verification failed");return NULL;}
        status=library_catalog_shape(library,construction);
        if(status!=XR_XIR_OK){source_fail(ctx,NULL,status,"Checked library import subset is not admitted");return NULL;}
        status=xir_checked_library_ranges_verify(artifact,ctx->request);
        if(status!=XR_XIR_OK){source_fail(ctx,NULL,status,"Checked library diagnostic ranges are invalid");return NULL;}
    }
    return source_library_view(ctx,module,artifact,library)?library:NULL;
}
static const XrXirModule *source_owned_module_view(SourceContext *ctx,uint32_t module) {
    const XrModuleSpec *spec=&ctx->graph->specs[module];
    if (spec->representation==XR_MODULE_CHECKED_LIBRARY) return source_library_module(ctx,module);
    if (spec->representation!=XR_MODULE_CHECKED_HISTORY) {
        source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"owned Checked module view is missing");return NULL;
    }
    const XrXirModule *history=source_history_module(ctx,spec->history);
    if (history && spec->history_module>=history->declarations->module_count) {
        source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"history module ordinal is outside its Checked owner");return NULL;
    }
    return history;
}
/* Each artifact is installed once even when several of its module views are
 * reachable. An absent module map entry is not an initialization dependency. */
static bool source_library_first(SourceContext *ctx, uint32_t module) {
    const XrXirArtifact *artifact=source_owned_artifact(&ctx->graph->specs[module]);
    for (uint32_t prior = 0; prior < module; ++prior) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (source_owned_checked(&ctx->graph->specs[prior]) &&
            source_owned_artifact(&ctx->graph->specs[prior])==artifact) return false;
    }
    return true;
}
static bool source_library_group_first(SourceContext *ctx,uint32_t module) {
    const XrXirArtifact *artifact=source_owned_artifact(&ctx->graph->specs[module]);
    if(!artifact) return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Checked library resource is missing");
    for(uint32_t prior=0;prior<module;++prior) {
        if(!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        const XrModuleSpec *spec=&ctx->graph->specs[prior];
        if(spec->representation==XR_MODULE_CHECKED_LIBRARY && source_owned_artifact(spec)==artifact) return false;
    }
    return true;
}
static bool source_library_inventory(SourceContext *ctx, uint32_t module,
    const XrXirModule *library, uint32_t *count, uint32_t *slots) {
    const XrXirDeclarations *d = library->declarations;
    uint32_t source_module=source_owned_module(&ctx->graph->specs[module]);
    if (!d || source_module >= d->module_count)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library module view is invalid");
    const XrXirSlotFacts *facts=NULL;
    if (library->linkage_kind==XR_XIR_LIBRARY) {
        const XrXirArtifact *artifact=source_owned_artifact(&ctx->graph->specs[module]);
        facts=xr_xir_compile_construction_slots(xr_xir_compile_artifact_construction(artifact));
        if (!facts || facts->count!=d->slot_count || (facts->count && !facts->rows))
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library constant inventory needs complete facts");
    }
    uint32_t total = 0;
    for (uint32_t f = 0; f < library->function_count; ++f) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (d->functions[f].module == source_module &&
            f != d->modules[source_module].initializer) ++total;
    }
    for (uint32_t s=0; s<d->slot_count; ++s) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (d->slots[s].module!=source_module) continue;
        if (*slots==UINT32_MAX)
            return source_fail(ctx,NULL,XR_XIR_BUDGET,"library slot inventory exhausted");
        ++*slots;
    }
    *count = total; return true;
}
#include "xxir_source_library_types.inc.c"

/* All views of one Checked owner are counted in one allocation-free read.
 * Every view still proves its identity and dependency edges. Only counts leave
 * this scope; subsequent copying and final construction retain their checks. */
static bool source_library_group_inventory(SourceContext *ctx,uint32_t *functions,
    uint32_t *slots,uint32_t *nominals,uint32_t *interfaces) {
    uint32_t first=ctx->module;
    const XrXirArtifact *artifact=source_owned_artifact(&ctx->graph->specs[first]);
    const XrXirModule *library=source_library_module(ctx,first);
    if(!library) return false;
    for(uint32_t m=first;m<(uint32_t)ctx->graph->spec_count;++m) {
        if(!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        const XrModuleSpec *spec=&ctx->graph->specs[m];
        if(spec->representation!=XR_MODULE_CHECKED_LIBRARY || source_owned_artifact(spec)!=artifact) continue;
        ctx->module=m;
        if(m!=first && !source_library_view(ctx,m,artifact,library)) return false;
        uint32_t imported=0;
        if(!source_library_inventory(ctx,m,library,&imported,slots)) return false;
        if(imported>ctx->compile.limits.functions || *functions>ctx->compile.limits.functions-imported)
            return source_fail(ctx,NULL,XR_XIR_BUDGET,"library function inventory exhausted");
        *functions+=imported;
        if(!source_library_declaration_inventory(ctx,m,library,nominals,interfaces)) return false;
    }
    ctx->module=first;return true;
}

typedef struct SourceLibraryMap {
    const SourceHistoryUnit *history;
    SourceLibraryUnit *unit;
    uint32_t *modules;
    uint32_t module_count;
    uint32_t *functions;
    uint32_t function_count;
    uint32_t next_function;
    uint32_t *slots, slot_count, next_slot;
    uint32_t literal_begin, literal_count;
    uint32_t map_literal_begin,map_literal_count;
} SourceLibraryMap;
static void source_library_map_free(SourceLibraryMap *map) {
    xr_compile_resources_free(map->modules); xr_compile_resources_free(map->functions);
    xr_compile_resources_free(map->slots);
    *map = (SourceLibraryMap){0};
}
#include "xxir_source_library_slots.inc.c"
static bool source_library_map(SourceContext *ctx, const XrXirModule *library,
    uint32_t module, uint32_t first, uint32_t first_slot, SourceLibraryMap *output) {
    const XrXirDeclarations *d = library->declarations;
    if (!d || !d->module_count || !library->function_count ||
        ctx->graph->spec_count <= 0 || module >= (uint32_t)ctx->graph->spec_count ||
        first < (uint32_t)ctx->graph->spec_count || first > ctx->function_count ||
        !ctx->graph->specs || !source_owned_artifact(&ctx->graph->specs[module]) || first_slot>ctx->slot_count)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library identity reservation is invalid");
    if (d->literal_count > UINT32_MAX - ctx->literal_count)
        return source_fail(ctx,NULL,XR_XIR_BUDGET,"library literal inventory exhausted");
    SourceLibraryMap map = {0};
    map.history=ctx->graph->specs[module].representation==XR_MODULE_CHECKED_HISTORY ?
        ctx->graph->specs[module].history : NULL;
    map.unit = source_library_unit(ctx,library);
    if (!map.unit)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library declaration map is missing");
    map.module_count = d->module_count; map.function_count = library->function_count;
    map.literal_begin = ctx->literal_count; map.literal_count = d->literal_count;
    map.map_literal_begin=ctx->map_literal_count;map.map_literal_count=d->map_literal_count;
    map.modules = source_scratch(ctx,d->module_count,sizeof(*map.modules),false);
    map.functions = source_scratch(ctx,library->function_count,sizeof(*map.functions),false);
    if (!map.modules || !map.functions) goto failed;
    for (uint32_t m = 0; m < map.module_count; ++m) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto failed;
        map.modules[m] = UINT32_MAX;
    }
    const XrXirArtifact *artifact=source_owned_artifact(&ctx->graph->specs[module]);
    for (uint32_t m = 0; m < (uint32_t)ctx->graph->spec_count; ++m) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto failed;
        const XrModuleSpec *spec = &ctx->graph->specs[m];
        if (!source_owned_checked(spec) || source_owned_artifact(spec)!=artifact) continue;
        uint32_t source_module=source_owned_module(spec);
        if (source_module >= map.module_count || map.modules[source_module] != UINT32_MAX) {
            source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library module view is duplicated"); goto failed;
        }
        map.modules[source_module] = m;
    }
    uint32_t next = first;
    for (uint32_t f = 0; f < map.function_count; ++f) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto failed;
        uint32_t owner = d->functions[f].module;
        if (owner >= map.module_count) { source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library function owner is invalid"); goto failed; }
        uint32_t target = map.modules[owner];
        map.functions[f] = UINT32_MAX;
        if (target == UINT32_MAX) continue;
        if (f == d->modules[owner].initializer) map.functions[f] = target;
        else {
            if (next >= ctx->function_count) { source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library function inventory is inconsistent"); goto failed; }
            map.functions[f] = next++;
        }
    }
    if (!source_library_slot_map(ctx,library,&map,first_slot)) goto failed;
    map.next_function = next; *output = map; return true;
failed:
    source_library_map_free(&map); return false;
}

static bool source_library_instruction(SourceContext *ctx, const SourceLibraryMap *map,
    uint32_t function,const XrXirInstruction *original, XrXirInstruction *output) {
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    XrXirInstruction result = *original;
    if (!source_library_type(ctx,map->unit,original->type,&result.type)) return false;
    switch (result.op) {
    case XR_XIR_CALL: case XR_XIR_INVOKE:
    case XR_XIR_GO: case XR_XIR_SCOPED_GO: case XR_XIR_GO_MAIN: case XR_XIR_SCOPED_GO_MAIN:
    case XR_XIR_GO_BACKGROUND: case XR_XIR_GO_MAIN_BACKGROUND:
    case XR_XIR_GO_PINNED: case XR_XIR_SCOPED_GO_PINNED: case XR_XIR_GO_PINNED_BACKGROUND:
    case XR_XIR_FUNCTION_REF: case XR_XIR_CLASS_METHOD_REF: case XR_XIR_GENERATOR_NEW:
        if (result.immediate < 0 || (uint64_t)result.immediate >= map->function_count ||
            map->functions[(uint32_t)result.immediate] == UINT32_MAX)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library call identity is invalid");
        result.immediate = map->functions[(uint32_t)result.immediate];
        break;
    case XR_XIR_CALL_REQUIREMENT:
        if (!map->unit || !map->unit->library->types->interfaces ||
            result.targets[0]>=map->unit->library->types->interfaces->count)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library requirement declaration is not mapped");
        result.targets[0]=map->unit->interfaces[result.targets[0]];
        break;
    case XR_XIR_CALL_DEFAULT: case XR_XIR_INVOKE_DEFAULT: {
        uint32_t *default_owner = result.op == XR_XIR_INVOKE_DEFAULT ? result.args : result.targets;
        if (*default_owner >= map->function_count || map->functions[*default_owner] == UINT32_MAX)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library default owner identity is invalid");
        *default_owner = map->functions[*default_owner];
        break;
    }
    case XR_XIR_SLOT_LOAD: case XR_XIR_SLOT_INIT: case XR_XIR_SLOT_STORE:
    case XR_XIR_SLOT_PLACE: case XR_XIR_SLOT_GROUP_INIT:
        if (!source_library_slot_instruction(ctx,map,&result)) return false;
        break;
    case XR_XIR_CONST_STRING:
        if (result.immediate < 0 || (uint64_t)result.immediate >= map->literal_count)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library literal identity is invalid");
        if ((uint64_t)result.immediate > UINT32_MAX - map->literal_begin)
            return source_fail(ctx,NULL,XR_XIR_BUDGET,"library literal identity overflow");
        result.immediate += map->literal_begin;
        break;
    case XR_XIR_MAP_LITERAL:
        if(result.immediate<0 || (uint64_t)result.immediate>=map->map_literal_count ||
            (uint64_t)result.immediate>UINT32_MAX-map->map_literal_begin)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library Map provenance identity is invalid");
        result.immediate+=map->map_literal_begin;break;
    case XR_XIR_ERROR_IS: {
        XrXirType tested;
        if (original->immediate < 0 || (uint64_t)original->immediate > UINT32_MAX)
            return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "library error predicate has an invalid type");
        if (!source_library_type(ctx, map->unit, (XrXirType)original->immediate, &tested)) return false;
        result.immediate = tested;
        break;
    }
    case XR_XIR_TO_STRING: {
        XrXirStatus status = map->unit ?
            library_catalog_to_string(map->unit->library, function, original, ctx->request) : XR_XIR_BAD_STRUCTURE;
        if (status != XR_XIR_OK) return source_fail(ctx, NULL, status, "library text conversion body is not admitted");
        break;
    }
    case XR_XIR_PRINT: case XR_XIR_OUTPUT:
        if (!map->history)
            return source_fail(ctx,NULL,XR_XIR_BAD_STAGE,"program output requires a history owner");
        break;
    case XR_XIR_ASSERT_CONDITION: case XR_XIR_INVOKE_INDIRECT: case XR_XIR_INVOKE_JSON_PARSE:
    case XR_XIR_INVOKE_DISCARD:
        /* Values and invoke coordinates stay within the copied body. Literal
         * messages relocate through CONST_STRING; common checking owns effects. */
        break;
    default:
        if (!library_catalog_local_instruction(map->unit->library, &map->unit->library->functions[function], original))
            return source_fail(ctx,NULL,XR_XIR_BAD_STAGE,"library instruction remapping is not admitted");
        break;
    }
    *output = result;
    return true;
}

static bool source_library_bound_helper(SourceContext *ctx, const XrXirModule *library,
    uint32_t function, bool *bound) {
    *bound = false;
    if (!library->defaults) return true;
    for (uint32_t i = 0; i < library->defaults->count; ++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (library->defaults->records[i].function == function) {
            *bound = true;
            return true;
        }
    }
    return true;
}

static void *source_library_bytes(SourceContext *ctx, const void *input,
    uint32_t count, size_t size) {
    if (!count) return NULL;
    void *output = source_alloc(ctx, count, size);
    if (output && !source_copy_bytes(ctx, NULL, output, input, (size_t)count * size)) return NULL;
    return output;
}

/* Local binder ordinals remain local; each interface application and type ID
 * is deeply owned and remapped to the canonical receiver declarations. */
static bool source_library_generic(SourceContext *ctx, const XrXirModule *library, const SourceLibraryMap *map,
    uint32_t source, uint32_t target) {
    if (!library->generics) return true;
    const XrXirGeneric *original = &library->generics[source];
    XrXirGeneric *generic = &ctx->generics[target];
    generic->parameter_count = original->parameter_count;
    generic->argument_count = original->argument_count;
    if (!source_library_constraints(ctx,map->unit,original->constraints,
        original->parameter_count,&generic->constraints)) return false;
    generic->arguments = source_library_bytes(ctx,original->arguments,
        original->argument_count,sizeof(*original->arguments));
    generic->parameter_kinds = original->parameter_kinds ? source_library_bytes(ctx,
        original->parameter_kinds,original->parameter_count,sizeof(*original->parameter_kinds)) : NULL;
    if ((original->parameter_count && !generic->constraints) ||
        (original->argument_count && !generic->arguments) ||
        (original->parameter_kinds && !generic->parameter_kinds)) return false;
    for (uint32_t a=0; a<original->argument_count; ++a)
        if (!source_library_type(ctx,map->unit,original->arguments[a],&((XrXirType *)generic->arguments)[a])) return false;
    ctx->has_generics |= original->parameter_count != 0;
    ctx->bodies[target].type_parameter_count = original->parameter_count;
    return true;
}
/* Function identities move, but parameters, instructions and value IDs
 * remain local to the copied body. No evidence array borrows the catalog. */
static bool source_library_effect(SourceContext *ctx, const XrXirModule *library, const SourceLibraryMap *map,
    uint32_t source, uint32_t target) {
    const XrXirProvenance *evidence = library->provenance;
    if (!evidence) return true;
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (evidence->kind != XR_XIR_EVIDENCE_TEMPLATE)
        return source_fail(ctx,NULL,XR_XIR_BAD_STAGE,"library effect template is required");
    if (evidence->contract_count != library->function_count ||
        source >= evidence->contract_count || !evidence->contracts)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library effect owner is invalid");
    const XrXirFunctionEffectContract *original = &evidence->contracts[source];
    XrXirFunctionEffectContract *owned = source_alloc(ctx,1,sizeof(*owned));
    if (!owned || !source_copy_bytes(ctx,NULL,owned,original,sizeof(*owned))) return false;
    owned->parameters = source_library_bytes(ctx,original->parameters,
        original->parameter_count,sizeof(*original->parameters));
    owned->formula.terms = source_library_bytes(ctx,original->formula.terms,
        original->formula.term_count,sizeof(*original->formula.terms));
    owned->values = source_library_bytes(ctx,original->values,
        original->value_count,sizeof(*original->values));
    owned->bindings = source_library_bytes(ctx,original->bindings,
        original->binding_count,sizeof(*original->bindings));
    if ((original->parameter_count && !owned->parameters) ||
        (original->formula.term_count && !owned->formula.terms) ||
        (original->value_count && !owned->values) ||
        (original->binding_count && !owned->bindings)) return false;
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    for (uint32_t v=0; v<owned->value_count; ++v)
        if (!source_library_type(ctx,map->unit,original->values[v].declared_type,
            &((XrXirRootValueIdentity *)owned->values)[v].declared_type)) return false;
    ctx->bodies[target].library_effect = owned;
    if (evidence->lexical.function_count) {
        if (evidence->lexical.function_count != library->function_count || !evidence->lexical.functions)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library lexical owner is invalid");
        XirLexicalFunction lexical=evidence->lexical.functions[source];
        lexical.scopes=source_library_bytes(ctx,lexical.scopes,lexical.scope_count,sizeof(*lexical.scopes));
        lexical.bindings=source_library_bytes(ctx,lexical.bindings,lexical.binding_count,sizeof(*lexical.bindings));
        lexical.events=source_library_bytes(ctx,lexical.events,lexical.event_count,sizeof(*lexical.events));
        if ((lexical.scope_count && !lexical.scopes) || (lexical.binding_count && !lexical.bindings) ||
            (lexical.event_count && !lexical.events)) return false;
        for (uint32_t b=0;b<lexical.binding_count;++b) {
            XirLexicalBinding *binding=&((XirLexicalBinding *)lexical.bindings)[b];
            if (!source_library_type(ctx,map->unit,binding->logical,&binding->logical) ||
                !source_library_type(ctx,map->unit,binding->physical,&binding->physical)) return false;
            binding->key.function=target;
            binding->key.module=ctx->identities[target].module;
        }
        ctx->bodies[target].lexical=lexical;
    }
    return true;
}

static bool source_library_display_names(SourceContext *ctx,uint32_t declaration,
    const XrXirLiteral *original,const uint32_t *modes,uint32_t count) {
    if(!count||!original)return true;
    const char **names=source_alloc(ctx,count,sizeof(*names));
    uint32_t *owned_modes=source_alloc(ctx,count,sizeof(*owned_modes));
    if(!names||!owned_modes)return false;
    for(uint32_t p=0;p<count;++p) {
        if(!source_request_poll(ctx,NULL))return false;
        XrXirLiteral name=original[p];
        if(!name.length)continue;
        char *bytes=source_alloc(ctx,(size_t)name.length+1,1);
        if(!bytes||!source_copy_bytes(ctx,NULL,bytes,name.bytes,name.length))return false;
        bytes[name.length]=0;names[p]=bytes;
    }
    if(!source_copy_bytes(ctx,NULL,owned_modes,modes,(size_t)count*sizeof(*modes)))return false;
    XrXirSourceDeclaration *query=(XrXirSourceDeclaration *)&ctx->query.declarations[declaration-1];
    if(query->parameter_count!=count)return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"display parameter namespace arity diverged");
    query->parameter_names=names;query->parameter_modes=owned_modes;return true;
}
static bool source_library_function_query(SourceContext *ctx,uint32_t declaration) {
    if (!source_query_parameters(ctx,declaration)) return false;
    const XrXirFunction *function=&ctx->functions[ctx->function];
    source_library_query_type(ctx,declaration,function->result,declaration);
    source_library_query_type(ctx,declaration,function->error_type,declaration);
    XrXirSourceDeclaration *query=(XrXirSourceDeclaration *)&ctx->query.declarations[declaration-1];
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    query->checked_receiver_count=ctx->identities[ctx->function].method_kind==XR_XIR_READ_METHOD ? 1u : 0u;
    const XrXirLiteral *names=ctx->bodies[ctx->function].call_parameter_names;
    if(names) {
        uint32_t *modes=source_alloc(ctx,function->parameter_count,sizeof(*modes));if(!modes)return false;
        for(uint32_t p=0;p<function->parameter_count;++p)
            modes[p]=xr_xir_declared_parameter_mode(&ctx->types,function->parameters[p],
                function->consume_parameters,function->consume_parameter_count,p);
        if(!source_library_display_names(ctx,declaration,names,modes,function->parameter_count))return false;
    }
    XrXirSourceType *parameters=(XrXirSourceType *)ctx->query.declarations[declaration-1].parameters;
    for (uint32_t p=0; p<function->parameter_count; ++p) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        XrXirType shown=function->parameters[p];
        if (xr_xir_type_is_cell(&ctx->types,shown)) shown=xr_xir_cell_element(&ctx->types,shown);
        parameters[p].generic_owner=xr_xir_type_span(&ctx->types,shown) ? declaration : 0;
    }
    return true;
}
static bool source_library_function_ranges(SourceContext *ctx, const SourceLibraryMap *map,
    uint32_t original, uint32_t target, XrXirSourceRange *declaration) {
    const XirCheckedSourceRanges *source = &map->unit->artifact->source_ranges;
    uint32_t row = xir_checked_source_range_begin(source, original);
    if (row == source->count || source->rows[row].function != original) return true;

    uint32_t module = ctx->bodies[target].module;
    const XirCheckedSourceRange *first = &source->rows[row];
    if (!first->point) {
        *declaration = (XrXirSourceRange){module, (int)first->line, (int)first->column,
            (int)first->end_line, (int)first->end_column};
        ++row;
    }
    uint32_t count = ctx->functions[target].instruction_count;
    XrXirSourceDebugPoint *points = source_receive_alloc(ctx, count, sizeof(*points));
    if (!points) return false;
    uint32_t progress = 0;
    for (; row < source->count && source->rows[row].function == original; ++row) {
        const XirCheckedSourceRange *location = &source->rows[row];
        if (!source_receive_step(ctx, &progress)) return false;
        if (!location->point || location->point > count)
            return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "library diagnostic coordinate was not relocated");
        points[location->point - 1].range = (XrXirSourceRange){module, (int)location->line,
            (int)location->column, (int)location->end_line, (int)location->end_column};
    }
    ctx->bodies[target].debug_points = points;
    return true;
}


static bool source_library_function(SourceContext *ctx, const XrXirModule *library,
    const SourceLibraryMap *map, uint32_t index) {
    uint32_t target = map->functions[index];
    if (target == UINT32_MAX) return true;
    uint32_t original_module = library->declarations->functions[index].module;
    uint32_t module = map->modules[original_module];
    ctx->module = module;
    const XrXirFunction *original = &library->functions[index];
    XrXirFunction *function = &ctx->functions[target];
    *function = *original;
    char *name=source_library_owned_name(ctx,original->name,original->name_length);
    if (!name) return false;
    function->name = name;
    function->parameters = source_library_bytes(ctx, original->parameters,
        original->parameter_count, sizeof(*original->parameters));
    function->consume_parameters=source_library_bytes(ctx,original->consume_parameters,
        original->consume_parameter_count,sizeof(*original->consume_parameters));
    function->escaping_parameters=source_library_bytes(ctx,original->escaping_parameters,
        original->escaping_parameter_count,sizeof(*original->escaping_parameters));
    function->blocks = source_library_bytes(ctx, original->blocks,
        original->block_count, sizeof(*original->blocks));
    function->operands = source_library_bytes(ctx, original->operands,
        original->operand_count, sizeof(*original->operands));
    XrXirInstruction *instructions = original->instruction_count ? source_alloc(ctx, original->instruction_count, sizeof(*instructions)) : NULL;
    function->instructions = instructions;
    if ((original->parameter_count && !function->parameters) || (original->block_count && !function->blocks) ||
        (original->consume_parameter_count && !function->consume_parameters) ||
        (original->escaping_parameter_count && !function->escaping_parameters) ||
        (original->operand_count && !function->operands) || (original->instruction_count && !instructions)) return false;
    if (!source_library_type(ctx,map->unit,original->result,&function->result)) return false;
    if (!source_library_type(ctx,map->unit,original->error_type,&function->error_type)) return false;
    for (uint32_t p=0; p<original->parameter_count; ++p)
        if (!source_library_type(ctx,map->unit,original->parameters[p],&((XrXirType *)function->parameters)[p])) return false;
    for (uint32_t i = 0; i < original->instruction_count; ++i)
        if (!source_library_instruction(ctx, map, index,&original->instructions[i], &instructions[i])) return false;
    ctx->identities[target] = library->declarations->functions[index];
    ctx->identities[target].module = module;
    if (ctx->identities[target].capture_owner) {
        uint32_t owner=ctx->identities[target].capture_owner-1;
        if (owner>=map->function_count || map->functions[owner]==UINT32_MAX)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library capture owner is not mapped");
        ctx->identities[target].capture_owner=map->functions[owner]+1;
    }
    if (ctx->identities[target].nominal_owner) {
        uint32_t owner=ctx->identities[target].nominal_owner-1;
        if (!map->unit || !library->types || !library->types->nominals ||
            owner>=library->types->nominals->count)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library member owner is not mapped");
        ctx->identities[target].nominal_owner=map->unit->nominals[owner]+1;
    }
    ctx->bodies[target].module = module;
    ctx->bodies[target].checked_library = true;
    ctx->bodies[target].parameters = (XrXirType *)function->parameters;
    XrXirSourceRange declaration_range = {module,0,0,0,0};
    if (!source_library_function_ranges(ctx,map,index,target,&declaration_range)) return false;
    if (!source_parameter_names_import_function(ctx,library,index,target)) return false;
    if (!source_library_generic(ctx,library,map,index,target) ||
        !source_library_effect(ctx,library,map,index,target)) return false;
    bool helper;
    if (!source_library_bound_helper(ctx, library, index, &helper)) return false;
    if (helper || index == library->declarations->modules[original_module].initializer) return true;
    if (ctx->identities[target].nominal_owner &&
        (ctx->identities[target].method_kind==XR_XIR_CONSTRUCTOR ||
         ctx->identities[target].method_kind==XR_XIR_MATERIALIZER ||
         ctx->identities[target].method_kind==XR_XIR_CONSTRUCTOR_FIELDS ||
         ctx->identities[target].method_kind==XR_XIR_MEMBER_HELPER)) {
        uint32_t owner=ctx->identities[target].nominal_owner-1;
        ctx->bodies[target].declaration=ctx->nominal_sources[owner]->declaration;
        if (ctx->identities[target].method_kind==XR_XIR_CONSTRUCTOR) {
            if (source_hir_nominal_defaults(ctx,owner).constructor)
                return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library constructor identity is duplicated");
            if(!source_hir_nominal_bind(ctx,NULL,owner,target,XR_HIR_NOMINAL_EXPLICIT,UINT32_MAX))return false;
        }
        return true;
    }
    if (ctx->identities[target].nominal_owner &&
        (ctx->identities[target].method_kind==XR_XIR_READ_METHOD ||
         ctx->identities[target].method_kind==XR_XIR_STATIC_METHOD)) {
        uint32_t owner=ctx->identities[target].nominal_owner-1;
        SourceName *nominal=ctx->nominal_sources[owner];
        const XrXirNominalDeclaration *declaration=&ctx->nominals.declarations[owner];
        if (declaration->kind==XR_XIR_NOMINAL_ENUM) {
            bool is_static=ctx->identities[target].method_kind==XR_XIR_STATIC_METHOD;
            if ((!is_static && (source_text_same(ctx,NULL,name,"name") ||
                    source_text_same(ctx,NULL,name,"ordinal") || source_text_same(ctx,NULL,name,"toString"))) ||
                (is_static && source_text_same(ctx,NULL,name,"variants")))
                return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"library method conflicts with enum builtin member");
            for (uint32_t v=0; v<declaration->variant_count; ++v) {
                if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
                XrXirLiteral variant=declaration->variants[v].name;
                if (variant.length==original->name_length &&
                    source_span_same(ctx,NULL,variant.bytes,name,variant.length))
                    return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"library method conflicts with enum variant");
            }
        } else for (uint32_t field=0; field<declaration->field_count; ++field) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            XrXirLiteral field_name=declaration->fields[field].name;
            if (field_name.length==original->name_length &&
                source_span_same(ctx,NULL,field_name.bytes,name,field_name.length))
                return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"library field and method names must be distinct");
        }
        SourceName *method=add_name(ctx,&ctx->nominal_methods[owner],name,NULL);
        if (!method) return false;
        method->kind=SOURCE_FUNCTION;method->index=target;method->module=module;method->checked_library=true;
        ctx->function=target;
        if (!source_query_declare(ctx,method,XR_XIR_SOURCE_FUNCTION,nominal->declaration,
            declaration_range)) return false;
        ctx->bodies[target].declaration=method->declaration;
        ctx->bodies[target].generic_owner=ctx->generics[target].parameter_count ? method->declaration : 0;
        if (!source_library_function_query(ctx,method->declaration)) return false;
        XrXirSourceDeclaration *query=(XrXirSourceDeclaration *)&ctx->query.declarations[method->declaration-1];
        query->generic_parent=declaration->parameter_count ? nominal->declaration : 0;
        query->generic_parent_count=declaration->parameter_count;
        /* Source member access is represented by its owned function identity;
         * being public here never publishes a module-level function alias. */
        return true;
    }
    if (ctx->identities[target].nominal_owner || ctx->identities[target].cleanup_owner ||
        ctx->identities[target].method_kind != XR_XIR_NON_MEMBER)
        return source_fail(ctx,NULL,XR_XIR_BAD_STAGE,"library member cannot be installed as a top-level function");
    if (library->linkage_kind==XR_XIR_LIBRARY) {
        bool visible=false;
        if (!source_library_source_name(ctx,name,original->name_length,&visible)) return false;
        if (!visible) return true;
    }
    SourceName *symbol = add_module_name(ctx, module, name, NULL);
    if (!symbol) return false;
    symbol->kind = SOURCE_FUNCTION; symbol->index = target; symbol->module = module; ctx->function = target;
    if (!source_query_declare(ctx, symbol, XR_XIR_SOURCE_FUNCTION, 0,
        declaration_range)) return false;
    ctx->bodies[target].declaration = symbol->declaration;
    ctx->bodies[target].generic_owner = ctx->generics[target].parameter_count ? symbol->declaration : 0;
    if (!source_library_function_query(ctx,symbol->declaration)) return false;
    XrXirSourceDeclaration *query = (XrXirSourceDeclaration *)ctx->query.declarations;
    query[symbol->declaration - 1].exported = ctx->identities[target].exported;
    return true;
}

static bool source_library_literals(SourceContext *ctx, const XrXirModule *library,
    const SourceLibraryMap *map) {
    const XrXirDeclarations *declarations = library->declarations;
    for (uint32_t i = 0; i < map->literal_count; ++i) {
        const XrXirLiteral *original = &declarations->literals[i];
        if (original->length && !original->bytes)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library literal bytes are missing");
        char *bytes = original->length ? source_alloc(ctx, original->length, 1) : NULL;
        if (original->length && !bytes) return false;
        if (!source_copy_bytes(ctx,NULL,bytes,original->bytes,original->length)) return false;
        uint32_t id;
        if (!source_literal_append(ctx, NULL, bytes, original->length, &id)) return false;
        if (id != map->literal_begin + i)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library literal interval is inconsistent");
    }
    for(uint32_t n=0;n<map->map_literal_count;++n) {
        XrXirMapLiteral literal=declarations->map_literals[n];
        if(literal.module>=map->module_count || map->modules[literal.module]==UINT32_MAX)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library Map provenance module is not mapped");
        literal.module=map->modules[literal.module];uint32_t ordinal=0;
        if(!source_map_literal_append(ctx,NULL,&literal,&ordinal))return false;
        if(ordinal!=map->map_literal_begin+n)return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library Map provenance interval is inconsistent");
    }
    return true;
}

/* Bind after every selected function identity has been installed. The inputs
 * are already commonly verified, but no old function ordinal is published. */
static bool source_library_initializers(SourceContext *ctx, const XrXirModule *library,
    const SourceLibraryMap *map) {
    const XrXirNominalTable *table=library->types ? library->types->nominals : NULL;
    for (uint32_t n=0; table && n<table->count; ++n) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        uint32_t target=map->unit->nominals[n];
        XrXirStatus status=xr_hir_body_nominal_import_bind(ctx->typed_body,target,map->functions,map->function_count,ctx->request);
        if(!source_hir_nominal_status(ctx,NULL,status,"library construction helper mapping is inconsistent"))return false;
    }
    return true;
}

static bool source_library_implementations(SourceContext *ctx,const XrXirModule *library,
    const SourceLibraryMap *map) {
    const XrXirImplementationTable *input=library->declarations->implementations;
    if (!input) return true;
    if (!map->unit || map->unit->implementations.count)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library witness unit is missing or already installed");
    XrXirImplementation *records=source_alloc(ctx,input->count,sizeof(*records));
    if (!records) return false;
    for (uint32_t i=0; i<input->count; ++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        const XrXirImplementation *from=&input->records[i];
        if (!library->types->nominals || from->nominal_declaration>=library->types->nominals->count)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library implementation owner is not mapped");
        XrXirImplementation *to=&records[i];
        to->nominal_declaration=map->unit->nominals[from->nominal_declaration];
        const XrXirInterfaceApplication *application=NULL;
        if (!source_library_applications(ctx,map->unit,&from->interface,1,&application)) return false;
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        to->interface=*application;
        XrXirImplementationBinding *bindings=from->binding_count ?
            source_alloc(ctx,from->binding_count,sizeof(*bindings)) : NULL;
        if (from->binding_count && !bindings) return false;
        to->bindings=bindings;to->binding_count=from->binding_count;
        for (uint32_t b=0; b<from->binding_count; ++b) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            const XrXirImplementationBinding *binding=&from->bindings[b];
            if (binding->function>=map->function_count || map->functions[binding->function]==UINT32_MAX)
                return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library witness function is outside selected closure");
            if (!source_library_applications(ctx,map->unit,&binding->requirement,1,&application)) return false;
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            bindings[b].requirement=*application;
            bindings[b].member=binding->member;bindings[b].function=map->functions[binding->function];
        }
    }
    map->unit->implementations=(XrXirImplementationTable){records,input->count};
    return true;
}

static bool source_library_hashable(SourceContext *ctx,const XrXirModule *library,
    const SourceLibraryMap *map) {
    const XrXirDeclarations *d=library->declarations;
    if(!d->hashable_witness_count)return true;
    if(!map->unit || map->unit->hashable_witnesses)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Hashable library owner is already installed");
    XrXirHashableWitness *rows=source_alloc(ctx,d->hashable_witness_count,sizeof(*rows));
    if(!rows)return false;
    uint32_t count=0;
    for(uint32_t i=0;i<d->hashable_witness_count;++i) {
        if(ctx->diagnostic.status!=XR_XIR_OK)return false;
        const XrXirHashableWitness *r=&d->hashable_witnesses[i];
        if(r->equals_function>=map->function_count || r->hash_function>=map->function_count)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Hashable library function is invalid");
        if(map->functions[r->equals_function]==UINT32_MAX && map->functions[r->hash_function]==UINT32_MAX)continue;
        if(map->functions[r->equals_function]==UINT32_MAX || map->functions[r->hash_function]==UINT32_MAX)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Hashable methods are outside the selected closure");
        XrXirType type;
        if(!source_library_type(ctx,map->unit,r->nominal_type,&type))return false;
        rows[count++]=(XrXirHashableWitness){type,map->functions[r->equals_function],map->functions[r->hash_function]};
    }
    map->unit->hashable_witnesses=count?rows:NULL;map->unit->hashable_witness_count=count;
    return true;
}
#include "xxir_source_library_materialization.inc.c"
#include "xxir_source_library_comptime.inc.c"

static bool source_library_json_parse(SourceContext *ctx, const SourceLibraryMap *map) {
    SourceLibraryUnit *unit = map->unit;
    const XrXirJsonCodecSite *site = xir_json_codec_site(unit->construction);
    if (!site) return true;
    if (site->caller >= map->function_count || site->integer_reader >= map->function_count ||
        site->float_reader >= map->function_count || site->bool_reader >= map->function_count ||
        site->string_reader >= map->function_count || unit->has_json_parse)
        return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "library JSON scalar identity is invalid");
    uint32_t caller = map->functions[site->caller];
    if (caller == UINT32_MAX) return true;
    uint32_t integer_reader = map->functions[site->integer_reader];
    uint32_t float_reader = map->functions[site->float_reader];
    uint32_t bool_reader = map->functions[site->bool_reader];
    uint32_t string_reader = map->functions[site->string_reader];
    if (integer_reader == UINT32_MAX || float_reader == UINT32_MAX || bool_reader == UINT32_MAX ||
        string_reader == UINT32_MAX)
        return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "library JSON readers are outside the selected closure");
    XrXirJsonCodecSite mapped = {.caller=caller,.instruction=site->instruction,.integer_reader=integer_reader,
        .float_reader=float_reader,.bool_reader=bool_reader,.string_reader=string_reader};
    for (uint32_t i = 0; i < XR_XIR_JSON_SPECIAL_READER_COUNT; ++i) {
        uint32_t reader = site->special_readers[i];
        if (!reader) continue;
        if (reader > map->function_count)
            return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "library JSON specialized reader identity is invalid");
        uint32_t local = map->functions[reader - 1];
        if (local == UINT32_MAX)
            return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "library JSON specialized reader is outside the selected closure");
        mapped.special_readers[i] = local + 1;
    }
    unit->json_parse = mapped;
    unit->has_json_parse = true;
    return true;
}

static bool source_library_json_record_readers(SourceContext *ctx, const SourceLibraryMap *map) {
    uint32_t count;
    const XrXirJsonRecordReader *readers = xir_json_record_readers(map->unit->construction, &count);
    for (uint32_t i = 0; i < count; ++i) {
        if (!source_request_poll(ctx, NULL)) return false;
        const XrXirJsonRecordReader *row = &readers[i];
        if (row->function >= map->function_count || row->module >= map->module_count)
            return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "library JSON record reader identity is invalid");
        uint32_t function = map->functions[row->function], module = map->modules[row->module];
        if (function == UINT32_MAX) continue;
        if (module == UINT32_MAX)
            return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "library JSON record reader module is missing");
        XrXirType result;
        if (!source_library_type(ctx, map->unit, row->result, &result)) return false;
        SourceJsonRecordReader *reader = source_alloc(ctx, 1, sizeof(*reader));
        if (!reader) return false;
        *reader = (SourceJsonRecordReader){ctx->json_record_readers,result,module,function};
        ctx->json_record_readers = reader;
    }
    return true;
}

static bool source_library_copy(SourceContext *ctx, const XrXirModule *library,
    const SourceLibraryMap *map) {
    for (uint32_t m=0;m<map->module_count;++m) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (map->modules[m]==UINT32_MAX) continue;
        /* Only an actual Checked Program contributes a former root. Catalog
         * Libraries cannot carry the birth requirement at their own admission. */
        ctx->modules[map->modules[m]].storage=library->linkage_kind==XR_XIR_PROGRAM &&
            m==library->declarations->root_module ? XR_XIR_MODULE_BIRTH_STORAGE : library->declarations->modules[m].storage;
        uint32_t scope=library->declarations->modules[m].lexical_scope;
        if (!scope) continue;
        if (scope>map->module_count || map->modules[scope-1]==UINT32_MAX)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"lexical scope is outside the selected Checked closure");
        ctx->modules[map->modules[m]].lexical_scope=map->modules[scope-1]+1;
    }
    if (!source_library_slots(ctx,library,map) || !source_library_literals(ctx, library, map)) return false;
    for (uint32_t f = 0; f < library->function_count; ++f) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK) || !source_library_function(ctx, library, map, f)) return false;
    }
    if (!source_library_initializers(ctx,library,map) || !source_library_materializations(ctx,map) ||
        !source_library_comptime(ctx,map) || !source_library_json_parse(ctx,map) ||
        !source_library_json_record_readers(ctx,map) ||
        !source_library_borrow_returns(ctx,map) ||
        !source_library_implementations(ctx,library,map) || !source_library_hashable(ctx,library,map)) return false;
    if (!library->defaults) return true;
    for (uint32_t i = 0; i < library->defaults->count; ++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        const XrXirDefaultBinding *binding = &library->defaults->records[i];
        if (binding->owner >= map->function_count || binding->function >= map->function_count)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library default binding identity is invalid");
        if (map->functions[binding->owner] == UINT32_MAX) continue;
        if (map->functions[binding->function] == UINT32_MAX)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library default target is outside the selected closure");
        if (!source_default_binding_add(ctx, NULL, map->functions[binding->owner],
            binding->ordinal, map->functions[binding->function])) return false;
    }
    return true;
}

static bool source_library_install(SourceContext *ctx, uint32_t module, uint32_t *next_function, uint32_t *next_slot) {
    const XrXirModule *library=xr_xir_compile_artifact_module(source_owned_artifact(&ctx->graph->specs[module]));
    SourceLibraryMap map = {0};
    if (!source_library_map(ctx,library,module,*next_function,*next_slot,&map)) return false;
    bool ok = source_library_copy(ctx,library,&map);
    if (ok) { *next_function = map.next_function; *next_slot = map.next_slot; }
    source_library_map_free(&map);
    return ok;
}
