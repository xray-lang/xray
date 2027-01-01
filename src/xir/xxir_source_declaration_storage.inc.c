/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_declaration_storage.inc.c - One owned declaration inventory
 */
static bool source_declaration_storage(SourceContext *ctx,uint32_t nominals,uint32_t interfaces) {
    uint32_t count=ctx->module_count,capacity=ctx->function_capacity,slots=ctx->slot_count;
    ctx->slot_capacity=slots;
    ctx->functions = source_alloc(ctx, capacity, sizeof(*ctx->functions));
    ctx->bodies = source_alloc(ctx, capacity, sizeof(*ctx->bodies));
    ctx->identities = source_alloc(ctx, capacity, sizeof(*ctx->identities));
    ctx->generics = source_alloc(ctx, capacity, sizeof(*ctx->generics));
    ctx->modules = source_alloc(ctx, count, sizeof(*ctx->modules));
    ctx->names = source_alloc(ctx, count, sizeof(*ctx->names));
    ctx->slots = source_alloc(ctx, slots, sizeof(*ctx->slots));
    ctx->slot_facts=source_alloc(ctx,slots,sizeof(*ctx->slot_facts));
    ctx->slot_fact_present=source_alloc(ctx,slots,sizeof(*ctx->slot_fact_present));
    /* Body checking may materialize one closed view per interface. Reserve
     * their slots before any caller can borrow a declaration across a child. */
    if(interfaces>UINT32_MAX-nominals)return source_fail(ctx,NULL,XR_XIR_BUDGET,"interface view capacity exhausted");
    if(nominals)nominals+=interfaces;
    ctx->nominal_capacity=nominals;
    ctx->nominals.declarations = source_alloc(ctx, nominals, sizeof(*ctx->nominals.declarations));
    ctx->nominal_members = source_alloc(ctx, nominals, sizeof(*ctx->nominal_members));
    ctx->nominal_variants = source_alloc(ctx, nominals, sizeof(*ctx->nominal_variants));
    ctx->nominal_sources = source_alloc(ctx, nominals, sizeof(*ctx->nominal_sources));
    ctx->nominal_methods = source_alloc(ctx, nominals, sizeof(*ctx->nominal_methods));
    if (nominals) ctx->types.nominals = &ctx->nominals;
    ctx->interfaces.declarations = interfaces ? source_alloc(ctx,interfaces,sizeof(*ctx->interfaces.declarations)) : NULL;
    ctx->interface_sources = interfaces ? source_alloc(ctx,interfaces,sizeof(*ctx->interface_sources)) : NULL;
    ctx->interface_members = interfaces ? source_alloc(ctx,interfaces,sizeof(*ctx->interface_members)) : NULL;
    ctx->interface_member_declarations = interfaces ? source_alloc(ctx,interfaces,sizeof(*ctx->interface_member_declarations)) : NULL;
    if (interfaces) ctx->types.interfaces = &ctx->interfaces;
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    return true;
}

static bool source_declaration_modules(SourceContext *ctx) {
    uint32_t count=ctx->module_count;
    for (uint32_t m = 0; m < count; ++m) {
        XrModuleSpec *spec = &ctx->graph->specs[m];
        uint32_t *deps = source_alloc(ctx, (size_t) spec->dep_count, sizeof(*deps));
        if (!deps) return false;
        for (int i = 0; i < spec->dep_count; ++i) deps[i] = (uint32_t) spec->dep_indices[i];
        const char *name=spec->canonical;
        if(!name)return false;
        size_t length=source_text_size(ctx,name);
        if(length>UINT32_MAX)return source_fail(ctx,NULL,XR_XIR_BUDGET,"module declaration name size exhausted");
        ctx->modules[m] = (XrXirSourceModule) {name, (uint32_t)length, deps, (uint32_t) spec->dep_count, m, 0,XR_XIR_MODULE_FRESH_STORAGE};
        ctx->bodies[m].module = m;
        ctx->functions[m] = (XrXirFunction) {"$init", 5, NULL, 0, XR_XIR_UNIT, NULL, 0, NULL, 0, NULL, 0, XR_XIR_ERROR,0,NULL,0,NULL};
        ctx->identities[m].module = m;
    }
    return true;
}
static bool source_module_dependency(SourceContext *ctx,uint32_t from,uint32_t to) {
    XrXirSourceModule *module=&ctx->modules[from];
    if (!module->name) return true;
    for (uint32_t i=0;i<module->dependency_count;++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (module->dependencies[i]==to) return true;
    }
    if (module->dependency_count==UINT32_MAX)
        return source_fail(ctx,NULL,XR_XIR_BUDGET,"module dependency count exhausted");
    uint32_t *dependencies=source_alloc(ctx,(size_t)module->dependency_count+1,sizeof(*dependencies));
    if (!dependencies || !source_copy_bytes(ctx,NULL,dependencies,module->dependencies,module->dependency_count*sizeof(*dependencies))) return false;
    dependencies[module->dependency_count++]=to;module->dependencies=dependencies;return true;
}
/* What the compiler wrote for declarations of a module sees all of that module. */
static bool source_written_scopes(SourceContext *ctx) {
    for (int m = 0; m < ctx->graph->spec_count; ++m) {
        const int host = ctx->graph->specs[m].host;
        if (!host || source_owned_checked(&ctx->graph->specs[m])) continue;
        const uint32_t outer = ctx->modules[host - 1].lexical_scope;
        ctx->modules[m].lexical_scope = outer ? outer : (uint32_t)host;
    }
    return source_request_poll(ctx, NULL);
}
