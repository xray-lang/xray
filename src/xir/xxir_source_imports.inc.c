/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_imports.inc.c - Checked import identities and lexical observations
 *
 * KEY CONCEPT:
 *   Resolution supplies module identity while parser facts supply spellings.
 *   Missing lexical bindings remain explicit rather than inferred from text.
 */
static XrNameSpan source_import_binding_span(const SourceContext *ctx,const SourceImportStmtForm *decl,int index) {
    if(decl->member_count) {
        const SourceImportMember member=source_import_member(ctx,decl->row,index);
        return member.alias?member.alias_span:member.name_span;
    }
    return decl->alias_span.line?decl->alias_span:decl->module_name_span;
}
static bool source_import_marker(SourceContext *ctx,uint32_t declaration,XrXirSourceRange range,XrXirSourceMarkerRole role) {
    XrXirSourceMarker *facts=source_query_append(ctx,ctx->syntax.markers,&ctx->syntax.marker_count,
        &ctx->syntax_marker_capacity,sizeof(*facts));
    if (!facts)
        return false;
    ctx->syntax.markers = facts;
    XrXirSourceMarker marker={range,declaration,role};
    return source_copy_bytes(ctx,NULL,&facts[ctx->syntax.marker_count-1],&marker,sizeof(marker));
}
static bool source_import_syntax(SourceContext *ctx,const SourceImportStmtForm *decl,int index,uint32_t declaration,XrXirSourceRange range) {
    if(decl->member_count) {
        return source_import_member(ctx,decl->row,index).alias||!range.line||
            source_import_marker(ctx,declaration,range,XR_XIR_SOURCE_MARKER_IMPORT_BINDING);
    }
    if(decl->alias_span.line)return true;
    if(range.line)return source_import_marker(ctx,declaration,range,XR_XIR_SOURCE_MARKER_IMPORT_BINDING);
    XrNameSpan end=decl->specifier_end;
    if(!end.line)return true;
    XrXirSourceRange insertion={ctx->module,end.line,end.column,end.line,end.column};
    return source_import_marker(ctx,declaration,insertion,XR_XIR_SOURCE_MARKER_IMPORT_IMPLICIT);
}
static bool source_import_module(SourceContext *ctx, SourceNode *node, const char *path, uint32_t *module) {
    XrModuleSpec *spec = &ctx->graph->specs[ctx->module];
    if (spec->host) {
        const int named = xr_module_graph_written_import(ctx->graph, (int)ctx->module, path);
        *module = (uint32_t)named;
        return named >= 0 || source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "a written module imports what it does not have");
    }
    XrModuleId id = {0}; char *error = NULL;
    XrModuleStatus resolved = xr_module_resolve_import(ctx->graph->resolver, spec, path, &id, &error);
    int target = -1;
    if (resolved == XR_MODULE_OK && id.canonical && id.logical_path)
        resolved = xr_compile_module_graph_find(ctx->graph, id.canonical, &target);
    if (target >= 0 && !source_resolved_identity(ctx, &ctx->graph->specs[target], &id)) target = -1;
    xr_compile_resources_free(error); xr_compile_module_id_cleanup(&id);
    if (target < 0) {
        ctx->query_ready = false;
        return resolved != XR_MODULE_OK ?
            source_module_fail(ctx, node, resolved, "import resolution failed") :
            source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "import does not resolve to the parsed graph");
    }
    *module=(uint32_t)target;
    return true;
}
/* HIR decides the binding once. Retain literal ordinals, never pointers
 * into a resizable literal or declaration vector. */
static bool source_type_binding(SourceContext *ctx,SourceNode *node,uint32_t from,
    const SourceName *target,uint32_t role,const char *name,const char *selector,
    uint32_t upstream,uint32_t *ordinal) {
    uint32_t family=target->kind==SOURCE_INTERFACE?XR_XIR_BIND_INTERFACE:XR_XIR_BIND_NOMINAL;
    XrXirTypeBindings *table=&ctx->type_bindings[family];
    XrXirTypeBinding row={ctx->module,from,target->module,target->index,role,0,0,upstream};
    if (table->count>=ctx->compile.limits.instructions)
        return source_fail(ctx,node,XR_XIR_BUDGET,"type binding limit exceeded");
    if (upstream>table->count)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"missing upstream type spelling");
    if (upstream) row.selector=table->rows[upstream-1].name;
    else if (!source_literal_append(ctx,node,selector,source_text_size(ctx,selector),&row.selector)) return false;
    if (name==selector) row.name=row.selector;
    else if (!source_literal_append(ctx,node,name,source_text_size(ctx,name),&row.name)) return false;
    XrXirTypeBinding *rows=source_query_append(ctx,table->rows,&table->count,
        &ctx->type_binding_capacity[family],sizeof(*rows));
    if (!rows) return false;
    table->rows=rows;
    rows[table->count-1]=row;
    if (ordinal) *ordinal=table->count;
    return true;
}
static bool source_select_reexport(SourceContext *ctx,SourceName *binding,const char *selector) {
    uint32_t upstream=0;
    SourceName *target=xr_hir_items_reexport(ctx->items,binding->module,selector,&upstream);
    if (!target) return true;
    return source_type_binding(ctx,binding->node,binding->module,target,
        binding->kind==SOURCE_MODULE?XR_XIR_TYPE_QUALIFY:XR_XIR_TYPE_SELECT,
        binding->name,selector,upstream,NULL);
}
static bool source_type_imports(SourceContext *ctx) {
    for (uint32_t m=0;m<ctx->module_count;++m) {
        if (!source_request_poll(ctx,NULL)) return false;
        ctx->module=m;
        for (SourceName *p=ctx->names[m];p;p=p->next) {
            if (!source_request_poll(ctx,p->node)) return false;
            if (p->kind!=SOURCE_IMPORT && p->kind!=SOURCE_MODULE) continue;
            if (p->module>=ctx->module_count)
                return source_fail(ctx,p->node,XR_XIR_BAD_STRUCTURE,"invalid import module");
            if (!ctx->reexports[p->module]) continue;
            if (p->kind==SOURCE_IMPORT) {
                if (!source_select_reexport(ctx,p,p->imported)) return false;
                continue;
            }
            for (SourceReexport *entry=ctx->reexports[p->module];entry;entry=entry->next) {
                SourceExportStmtForm decl = source_export_stmt_form(ctx, entry->node);
                for (int i=0;i<decl.reexport_count;++i) {
                    const SourceImportMember member=source_import_member(ctx,decl.row,i);
                    if (!source_request_poll(ctx,p->node) ||
                        !source_select_reexport(ctx,p,member.alias?member.alias:member.name)) return false;
                }
            }
        }
    }
    return true;
}
/* Topological order makes each alias a direct borrow of the canonical item,
 * even across multiple facades. No lexical names or graph edges are added. */
static bool source_bind_reexports(SourceContext *ctx) {
    if (!ctx->reexports) return true;
    uint32_t previous=ctx->module;
    if (ctx->graph->topo_count!=ctx->graph->spec_count || !ctx->graph->topo_order)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"missing re-export dependency order");
    for (int t=0;t<ctx->graph->topo_count;++t) {
        if (!source_request_poll(ctx,NULL)) return false;
        ctx->module=(uint32_t)ctx->graph->topo_order[t];
        if (ctx->module>=ctx->module_count)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"invalid re-export owner");
        for (SourceReexport *entry=ctx->reexports[ctx->module];entry;entry=entry->next) {
            SourceNode *node=entry->node;
            SourceExportStmtForm decl = source_export_stmt_form(ctx, node);
            uint32_t from;
            if (!source_import_module(ctx,node,decl.from_path,&from)) return false;
            XrXirDeclarations declarations={.modules=ctx->modules,.module_count=ctx->module_count};
            if (from>=ctx->module_count || from==ctx->module || !xr_xir_module_imports(&declarations,ctx->module,from))
                return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"re-export requires a direct source module");
            for (int i=0;i<decl.reexport_count;++i) {
                if (!source_request_poll(ctx,node)) return false;
                const SourceImportMember member=source_import_member(ctx,decl.row,i);
                const char *name=member.name;
                SourceName *target=find_name(ctx,ctx->names[from],name);
                uint32_t upstream=0,ordinal=0;
                const char *alias=member.alias;
                if (!target) target=xr_hir_items_reexport(ctx->items,from,name,&upstream);
                if (!target || (target->kind!=SOURCE_NOMINAL && target->kind!=SOURCE_INTERFACE) ||
                    !source_declaration_exported(ctx,target) || !target->hir_item ||
                    !source_type_binding(ctx,node,from,target,XR_XIR_TYPE_FORWARD,alias?alias:name,name,upstream,&ordinal) ||
                    !xr_hir_items_bind_reexport(ctx->items,entry->items[i],target->hir_item-1,ordinal))
                    return source_fail_named(ctx, node, XR_XIR_BAD_STRUCTURE,
                        "E0503: only a type that the other module exports can be exported again, and `%s` is not one", name);
            }
        }
    }
    if (!source_type_imports(ctx)) return false;
    ctx->module=previous;
    return true;
}
static bool declare_import(SourceContext *ctx, SourceNode *node) {
    SourceImportStmtForm decl = source_import_stmt_form(ctx, node);
    uint32_t target;
    if (!source_import_module(ctx,node,decl.module_name,&target)) return false;
    for (int i = 0; i < (decl.member_count ? decl.member_count : 1); ++i) {
        const SourceImportMember member = decl.member_count ? source_import_member(ctx, decl.row, i) : (SourceImportMember){0};
        const char *name = decl.member_count ? (member.alias ? member.alias : member.name) : decl.alias;
        if (member.gone) continue;
        SourceName *symbol = add_module_name(ctx, ctx->module, name, node);
        if (!symbol) return false;
        symbol->kind = decl.member_count ? SOURCE_IMPORT : SOURCE_MODULE;
        symbol->module = (uint32_t) target;
        symbol->imported = member.name;
        XrNameSpan span=source_import_binding_span(ctx,&decl,i);
        XrXirSourceRange range={ctx->module,0,0,0,0};
        if(span.line)range=source_query_name_span(ctx,span,name);
        if(ctx->diagnostic.status!=XR_XIR_OK)return false;
        if (!source_query_declare(ctx, symbol, decl.member_count ? XR_XIR_SOURCE_IMPORT : XR_XIR_SOURCE_MODULE,0,range)) return false;
        if(!source_import_syntax(ctx,&decl,i,symbol->declaration,range))return false;
    }
    return true;
}
static bool source_import_selectors(SourceContext *ctx,SourceName *binding) {
    SourceName *target=imported_declaration(ctx,binding,binding->imported);
    if(!target)return false;
    /* History imports retain the binding and its target. Their parser ranges
     * belong to the original generation, which already recorded the selector. */
    if (ctx->graph->specs[ctx->module].representation == XR_MODULE_CHECKED_HISTORY) return true;
    if (!binding->node || !source_is(binding->node, XR_HIR_NODE_IMPORT))
        return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "source import has no parser declaration");
    SourceImportStmtForm decl = source_import_stmt_form(ctx, binding->node);
    for(int i=0;i<decl.member_count;++i) {
        if(!((ctx)->diagnostic.status == XR_XIR_OK))return false;
        const SourceImportMember member=source_import_member(ctx,decl.row,i);
        const char *local=member.alias?member.alias:member.name;
        if(!source_text_same(ctx,binding->node,local,binding->name))continue;
        if(!member.name_span.line)return true;
        XrXirSourceRange range=source_query_name_span(ctx,member.name_span,member.name);
        return ctx->diagnostic.status==XR_XIR_OK&&
            source_query_target_reference(ctx,range,target->declaration,XR_XIR_SOURCE_IMPORT_SELECTOR);
    }
    return source_fail(ctx,binding->node,XR_XIR_BAD_STRUCTURE,"import binding has no parser member");
}
