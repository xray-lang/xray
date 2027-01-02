/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_construct.inc.c - Ordinary Built checking for every source origin
 */
/* Dense construction facts freeze before Built enters the common checker.
 * The producer's bookkeeping supplies bindings, not independent authority. */
#include "xxir_source_generator_methods.inc.c"
static bool source_mem_return_facts(SourceContext *ctx,XrXirBorrowReturns *output) {
    XrXirDeclarations declarations;XrXirModule module=source_module_view(ctx,&declarations);
    XrXirBorrowReturn *rows=source_alloc(ctx,ctx->function_count,sizeof(*rows));
    if (!rows) return false;
    uint32_t count=0;
    for (uint32_t f=0;f<ctx->function_count;++f) {
        if (!(f%64u) && !source_request_poll(ctx,NULL)) return false;
        XrXirBorrowReturn row={0};bool present=false;
        XrXirStatus status=xir_borrow_return_describe(&ctx->compile,&module,f,&row,&present,ctx->request);
        if (status!=XR_XIR_OK) return source_fail(ctx,ctx->bodies[f].node,status,"Buffer borrowed return has no complete receiver path");
        if (present) rows[count++]=row;
    }
    uint32_t expected=0,received=0;
    for (uint32_t i=0;i<count;++i) expected+=ctx->bodies[rows[i].function].checked_library;
    for (SourceLibraryUnit *unit=ctx->library_units;unit;unit=unit->next) {
        for (uint32_t i=0;i<unit->borrow_returns.count;++i) {
            if (!(i%64u) && !source_request_poll(ctx,NULL)) return false;
            const XrXirBorrowReturn *from=&unit->borrow_returns.rows[i];
            uint32_t lo=0,hi=count;
            while (lo<hi) {uint32_t mid=lo+(hi-lo)/2u;if (rows[mid].function<from->function) lo=mid+1u;else hi=mid;}
            if (lo==count || rows[lo].function!=from->function || rows[lo].receiver!=from->receiver ||
                rows[lo].nominal!=from->nominal || rows[lo].field!=from->field ||
                rows[lo].native_callable!=from->native_callable || !ctx->bodies[from->function].checked_library)
                return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"received receiver facts do not match the current body");
            ++received;
        }
    }
    if (expected!=received) return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"received receiver facts are incomplete");
    *output=(XrXirBorrowReturns){count?rows:NULL,count};return true;
}
/* Keep declaration ordinals until every typed use has been projected.
 * Only the checked initializer can distinguish a constant from a runtime
 * alias. Publish the remaining slots in order, including library state. */
static bool source_slots_finish(SourceContext *ctx) {
    uint32_t *map = ctx->slot_projection;
    if (!map) return true;
    uint32_t count = 0;
    for (uint32_t s = 0; s < ctx->slot_count; ++s) {
        if (!(s % 256) && !source_request_poll(ctx, NULL)) return false;
        if (map[s] == UINT32_MAX) continue;
        map[s] = count;
        ctx->slots[count] = ctx->slots[s];
        ctx->slot_fact_present[count] = ctx->slot_fact_present[s];
        if (ctx->slot_fact_present[s]) {
            ctx->slot_facts[count] = ctx->slot_facts[s];
            ctx->slot_facts[count].slot = count;
        }
        ++count;
    }
    for (uint32_t m = 0; m < (uint32_t)ctx->graph->spec_count; ++m) {
        for (SourceName *name = ctx->names[m]; name; name = name->next) {
            if (!source_request_poll(ctx, NULL)) return false;
            if (name->kind != SOURCE_SLOT && name->kind != SOURCE_UNIT_SLOT) continue;
            if (name->index >= ctx->slot_count || map[name->index] == UINT32_MAX)
                return source_fail(ctx, name->node, XR_XIR_BAD_STRUCTURE, "binding lost its slot");
            name->index = map[name->index];
        }
    }
    for (uint32_t f = 0; f < ctx->function_count; ++f) {
        const XrXirFunction *body = &ctx->functions[f];
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            if (!(i % 256) && !source_request_poll(ctx, NULL)) return false;
            XrXirInstruction *op = (XrXirInstruction *)body->instructions + i;
            if (op->op == XR_XIR_SLOT_PLACE && !source_slot_relocate(ctx, map, ctx->slot_count, op)) return false;
        }
    }
    ctx->slot_count = count;
    source_release_private(map);
    ctx->slot_projection = NULL;
    return true;
}

static bool source_slot_facts_prepare(SourceContext *ctx,XrXirSlotFacts *output) {
    if (ctx->slot_count>ctx->slot_capacity ||
        (ctx->slot_count && (!ctx->slots || !ctx->slot_facts || !ctx->slot_fact_present)))
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"source slot fact capacity is incomplete");
    uint32_t previous_module=ctx->module;
    /* Artifact modules include received Checked internals without a Source
     * namespace. Their facts were copied with the actual library slot map. */
    for (uint32_t m=0;m<(uint32_t)ctx->graph->spec_count;++m) {
        if (source_owned_checked(&ctx->graph->specs[m])) continue;
        ctx->module=m;
        for (const SourceName *name=ctx->names[m];name;name=name->next) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            if (name->kind!=SOURCE_SLOT && name->kind!=SOURCE_UNIT_SLOT) continue;
            uint32_t slot=name->index;
            if (slot>=ctx->slot_count)
                return source_fail(ctx,name->node,XR_XIR_BAD_STRUCTURE,"source slot name lost its actual coordinates");
            if (ctx->slot_fact_present[slot]) {
                if(!source_collection_key_copy(ctx,name->constant_key,&ctx->slot_facts[slot].constant_key))return false;
                continue;
            }
            if (ctx->slots[slot].module!=m || name->checked_library || !name->node ||
                (!source_is(name->node, XR_HIR_NODE_BIND) && !source_is_destructure_binding(name->node)))
                return source_fail(ctx,name->node,XR_XIR_BAD_STRUCTURE,"source slot has no declaration facts");
            uint32_t exported=source_is_exported(ctx, name->node);
            size_t length=source_text_size(ctx,name->name);
            if (ctx->diagnostic.status!=XR_XIR_OK ||
                !source_slot_fact(ctx,slot,name->name,(uint32_t)length,exported)) return false;
            if(!source_collection_key_copy(ctx,name->constant_key,&ctx->slot_facts[slot].constant_key))return false;
        }
    }
    ctx->module=previous_module;
    for (uint32_t s=0;s<ctx->slot_count;++s) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (!ctx->slot_fact_present[s] || ctx->slot_facts[s].slot!=s)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"source complete slot fact is absent");
    }
    *output=(XrXirSlotFacts){ctx->slot_count?ctx->slot_facts:NULL,ctx->slot_count};return true;
}
static bool source_construction_prepare(SourceContext *ctx) {
    if (ctx->construction)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"source construction owner was already published");
    uint32_t count=ctx->nominals.count;
    XrXirConstructionRow *rows=count ? source_alloc(ctx,count,sizeof(*rows)) : NULL;
    if (count && !rows) return false;
    for (uint32_t n=0; n<count; ++n) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        XrXirTypedNominalDefaults received=source_hir_nominal_defaults(ctx,n);
        if(ctx->diagnostic.status!=XR_XIR_OK)return false;
        rows[n].field_count=received.count;
        uint32_t *fields=received.count ? source_alloc(ctx,received.count,sizeof(*fields)) : NULL;
        if (received.count && !fields) return false;
        rows[n].field_initializers=fields;
        if (received.available) {
            uint32_t function=received.constructor;
            if (!function || function>=ctx->function_count)
                return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"source implicit construction target is missing");
            rows[n].default_initializer=function+1;
        }
        for (uint32_t f=0; f<received.count; ++f) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            uint32_t function=received.fields[f];
            if (function>=ctx->function_count)
                return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"source field construction target is invalid");
            fields[f]=function ? function+1 : 0;
        }
    }
    XrXirMaterializationBinding *bindings=NULL;uint32_t binding_count=0;
    if (!source_materialization_bindings(ctx,&bindings,&binding_count)) return false;
    XrXirComptimeTable comptime={0};
    if (!source_library_comptime_table(ctx,&comptime)) return false;
    XrXirSlotFacts slots={0};
    if (!source_slot_facts_prepare(ctx,&slots)) return false;
    XrXirBorrowReturns returns={0};
    if (!source_mem_return_facts(ctx,&returns)) return false;
    XrXirConstructionSpec input={rows,count,bindings,binding_count,&comptime,&returns};
    XrXirConstruction *owned = NULL;
    XrXirStatus status = xr_xir_compile_construction_new_v6(&ctx->compile, &ctx->types,
        &input, &slots, &owned, ctx->request);
    if (status == XR_XIR_OK) ctx->construction = owned;
    else xr_xir_compile_construction_free(owned);
    return status==XR_XIR_OK || source_fail(ctx,NULL,status,"source construction ownership failed");
}
#include "xxir_source_quiescent_storage.inc.c"

#include "xxir_source_view_prepare.inc.c"
static bool source_item_resource(SourceContext *ctx,SourceNode *node,XrCompileResourceStatus status) {
    if(status==XR_COMPILE_RESOURCE_OK)return true;
    return source_fail(ctx,node,status==XR_COMPILE_RESOURCE_MEMORY_LIMIT?XR_XIR_MEMORY_LIMIT:
        status==XR_COMPILE_RESOURCE_OUT_OF_MEMORY?XR_XIR_OUT_OF_MEMORY:
        status==XR_COMPILE_RESOURCE_OVERFLOW?XR_XIR_OVERFLOW:XR_XIR_BAD_STRUCTURE,
        "module item collection failed");
}
static bool source_item_reserve(SourceContext *ctx,SourceNode *node,XrHirItemSpec spec,uint32_t *out) {
    if(!spec.name||!*spec.name)return true;
    uint32_t ignored=0;
    return source_item_resource(ctx,node,xr_hir_items_reserve(ctx->items,&spec,out?out:&ignored));
}
static bool source_parameter_items(SourceContext *ctx,uint32_t module,SourceNode *node,uint32_t parent) {
    bool method=source_is_method(ctx, node),requirement=source_is_interface_method(ctx, node);
    int count=method?source_method_decl_form(ctx, node).param_count:
        requirement?source_interface_method_form(ctx, node).param_count:source_function_decl_form(ctx, node).param_count;
    SourceParameter **parameters=method?source_method_decl_form(ctx, node).params:
        requirement?source_interface_method_form(ctx, node).params:source_function_decl_form(ctx, node).params;
    if(count<0||count>65536||(count&&!parameters))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"function parameters are malformed");
    for(int p=0;p<count;++p) {
        if(!source_request_poll(ctx,node))return false;
        const SourceParameter *param=parameters[p];
        if(!param)return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"function parameter is missing");
        XrHirItemSpec spec={source_parameter_form(ctx, param).name,module,parent,source_origin(ctx, node),source_parameter_form(ctx, param).line,source_parameter_form(ctx, param).column,XR_HIR_ITEM_PARAMETER};
        if(!source_item_reserve(ctx,node,spec,NULL))return false;
    }
    return true;
}
static bool source_nominal_parameter_items(SourceContext *ctx,uint32_t module,SourceNode *node,uint32_t parent) {
    SourceNominalDeclaration declaration;
    if(!source_nominal_declaration(ctx,node,&declaration))return false;
    const char *reason = xr_hir_comparison_owner_refusal(source_definition(ctx, node),
        source_item_signature(ctx, node)->base != 0);
    if (reason) return source_fail(ctx, node, XR_XIR_BAD_TYPE, reason);
    for(int m=0;m<declaration.method_count;++m) {
        SourceNode *method=declaration.methods[m];
        if(!source_request_poll(ctx,method))return false;
        if(!method||!source_is_method(ctx, method))
            return source_fail(ctx,method,XR_XIR_BAD_STRUCTURE,"nominal method declaration is malformed");
        const XrHirDefinition *definition = source_definition(ctx, method);
        const bool constructor = definition->kind == XR_HIR_DEF_CONSTRUCTOR;
        const char *name = constructor ? "init" : source_definition_name(ctx, method);
        if(!name||!*name)return source_fail(ctx,method,XR_XIR_BAD_STRUCTURE,"method name is missing");
        uint32_t item=0;
        if (definition->operator_code) {
            reason = xr_hir_operator_refusal(definition);
            if (definition->operator_issue == XR_HIR_OPERATOR_WRONG_OWNER) {
                const SourceMethodDeclForm decl = source_method_decl_form(ctx, method);
                SourceTypeRef *type = decl.param_count ? source_parameter_form(ctx, decl.params[0]).type : NULL;
                const char *left = type && source_is_type_name(type) ? source_type_ref_form(ctx, type).name : NULL;
                char message[sizeof(ctx->diagnostic.message)];
                if (left && source_format(ctx, message, sizeof(message), "%s. The left operand is '%s'", reason, left) == XR_DIAG_OK)
                    return source_fail(ctx, method, XR_XIR_BAD_TYPE, message);
            }
            if (reason) return source_fail(ctx, method, XR_XIR_BAD_TYPE, reason);
        }
        XrHirItemKind kind = definition->operator_code || constructor ? XR_HIR_ITEM_PARAMETER_SCOPE : XR_HIR_ITEM_METHOD;
        XrHirItemSpec spec={name,module,parent,source_origin(ctx, method),source_span(ctx, method).line,source_span(ctx, method).column,kind};
        if(!source_item_reserve(ctx,method,spec,&item))return false;
    }
    return true;
}
static bool source_interface_parameter_items(SourceContext *ctx,uint32_t module,SourceNode *node,uint32_t parent) {
    SourceInterfaceDeclForm declaration = source_interface_decl_form(ctx, node);
    if(declaration.method_count<0||(declaration.method_count&&!declaration.methods))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"interface method declarations are malformed");
    for(int m=0;m<declaration.method_count;++m) {
        SourceNode *method=declaration.methods[m];
        if(!source_request_poll(ctx,method))return false;
        if(!method||!source_is_interface_method(ctx, method))
            return source_fail(ctx,method,XR_XIR_BAD_STRUCTURE,"interface method declaration is malformed");
        const char *name=source_interface_method_form(ctx, method).name;
        if(!name||!*name)return source_fail(ctx,method,XR_XIR_BAD_STRUCTURE,"interface method name is missing");
        uint32_t item=0;
        XrHirItemSpec spec={name,module,parent,source_origin(ctx, method),source_span(ctx, method).line,source_span(ctx, method).column,XR_HIR_ITEM_METHOD};
        if(!source_item_reserve(ctx,method,spec,&item)||!source_parameter_items(ctx,module,method,item+1))return false;
    }
    return true;
}
typedef struct SourceParameterItems {
    SourceContext *ctx;
    uint32_t module,parent,depth;
} SourceParameterItems;
static bool source_closure_parameter_items(SourceNode *node,void *pointer) {
    SourceParameterItems *walk=pointer;
    SourceContext *ctx=walk->ctx;
    if(!node)return true;
    if(!source_request_poll(ctx,node))return false;
    if(walk->depth==128)
        return source_fail(ctx,node,XR_XIR_BUDGET,"parameter scope depth exhausted");
    uint32_t parent=walk->parent;
    const int declares=source_item(ctx,node);
    if(walk->depth&&(declares==XR_HIR_DEF_STRUCT||declares==XR_HIR_DEF_CLASS||declares==XR_HIR_DEF_ENUM||
        declares==XR_HIR_DEF_INTERFACE||declares==XR_HIR_DEF_UNION))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"this declaration belongs at the top level of a module");
    bool closure=source_is(node, XR_HIR_NODE_CLOSURE)||(source_item(walk->ctx, node) == XR_HIR_DEF_FUNCTION&&walk->depth);
    if(closure) {
        uint32_t item=0;
        /* Scope markers are keyed by AST identity and never enter a name namespace. */
        XrHirItemSpec spec={"$closure",walk->module,parent,source_origin(walk->ctx, node),source_span(walk->ctx, node).line,source_span(walk->ctx, node).column,
            source_item(walk->ctx, node) == XR_HIR_DEF_FUNCTION?XR_HIR_ITEM_NAMED_FUNCTION_SCOPE:XR_HIR_ITEM_PARAMETER_SCOPE};
        if(!source_item_reserve(ctx,node,spec,&item)||
            !source_parameter_items(ctx,walk->module,node,item+1))return false;
        walk->parent=item+1;
    } else if(source_is_method(walk->ctx, node)) {
        uint32_t item=0;
        if(!xr_hir_items_find_scope(ctx->items,walk->module,source_origin(walk->ctx, node),&item))
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"method parameter scope was not reserved");
        if(!source_parameter_items(ctx,walk->module,node,item+1))return false;
        walk->parent=item+1;
    }
    ++walk->depth;
    bool ok=source_each_child(walk->ctx, node,source_closure_parameter_items,walk);
    --walk->depth;walk->parent=parent;
    return ok||source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"parameter scope syntax is unknown");
}
static bool source_reexport_items(SourceContext *ctx,SourceNode *node) {
    SourceExportStmtForm decl = source_export_stmt_form(ctx, node);
    if (decl.is_reexport_all || ctx->linkage_kind!=XR_XIR_PROGRAM)
        return source_fail(ctx,node,XR_XIR_UNSUPPORTED,"only `export { name } from` can export the names of another module");
    if (!decl.from_path || !*decl.from_path || decl.reexport_count<=0)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"invalid named re-export");
    if (!ctx->reexports) {
        ctx->reexports=source_alloc(ctx,(size_t)ctx->graph->spec_count,sizeof(*ctx->reexports));
        if (!ctx->reexports) return false;
    }
    SourceReexport *entry=source_alloc(ctx,1,sizeof(*entry));
    if (!entry) return false;
    entry->items=source_alloc(ctx,(size_t)decl.reexport_count,sizeof(*entry->items));
    if (!entry->items) return false;
    entry->node=node;
    entry->next=ctx->reexports[ctx->module];
    ctx->reexports[ctx->module]=entry;
    for (int i=0;i<decl.reexport_count;++i) {
        if (!source_request_poll(ctx,node)) return false;
        const SourceImportMember member=source_import_member(ctx,decl.row,i);
        const char *name=member.alias?member.alias:member.name;
        if (!member.name || !*member.name || !name || !*name)
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"missing re-export name");
        XrHirItemSpec item={name,ctx->module,0,source_origin(ctx, node),source_span(ctx, node).line,source_span(ctx, node).column,XR_HIR_ITEM_REEXPORT};
        if (!source_item_reserve(ctx,node,item,&entry->items[i])) return false;
    }
    return true;
}
/* A type outside the standard library cannot have the name of a type of the
 * language, not even through `import { Point as Array }`: a type annotation,
 * a construction and a static member would not agree on which one is meant. */
static bool source_type_names_own(SourceContext *ctx) {
    const XrHirTreeView *view = &ctx->tree->view;
    /* The declarations that the compiler itself writes are those of the language. */
    for (uint32_t d = 0; !ctx->core_factory && d < view->definition_count; ++d) {
        const XrHirDefinition *row = &view->definitions[d];
        if (row->module >= view->module_count) continue;
        const XrModuleSpec *spec = &ctx->graph->specs[row->module];
        if (spec->authority.kind == XR_MODULE_IDENTITY_STDLIB || spec->host) continue;
        const bool renamed = row->kind == XR_HIR_DEF_IMPORT && row->flags & XR_HIR_DEF_RENAMED && row->target;
        switch (renamed ? view->definitions[row->target - 1].kind : row->kind) {
        case XR_HIR_DEF_CLASS: case XR_HIR_DEF_STRUCT: case XR_HIR_DEF_UNION: case XR_HIR_DEF_ENUM:
        case XR_HIR_DEF_INTERFACE: case XR_HIR_DEF_ALIAS: break;
        default: continue;
        }
        if (!source_request_poll(ctx, NULL)) return false;
        const char *name = view->bytes + view->texts[row->name - 1].offset;
        const XrHirDefId built_in = xr_hir_tree_find(ctx->tree->tree, 0, name, source_text_size(ctx, name));
        const uint32_t kind = built_in ? view->definitions[built_in - 1].kind : XR_HIR_DEF_NONE;
        if (kind != XR_HIR_DEF_BUILTIN_TYPE && kind != XR_HIR_DEF_BUILTIN_NAMESPACE && !source_prelude_declares(ctx, name)) continue;
        char message[256];
        ctx->module = row->module;
        return source_fail_at(ctx, (int)row->range.line, (int)row->range.column, XR_XIR_BAD_STRUCTURE,
            source_format(ctx, message, sizeof(message), "E0350: `%.80s` is the name of a built-in type; choose another name",
                name) == XR_DIAG_OK ? message : "E0350: this is the name of a built-in type; choose another name");
    }
    return true;
}
static bool source_items_prepare(SourceContext *ctx) {
    if(ctx->items)return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"module items already prepared");
    if(!source_type_names_own(ctx))return false;
    if(!source_item_resource(ctx,NULL,xr_hir_items_new(ctx->compile.resources,&ctx->items)))return false;
    uint32_t previous_module=ctx->module;
    for(uint32_t m=0;m<(uint32_t)ctx->graph->spec_count;++m) {
        ctx->module=m;
        if(!source_request_poll(ctx,NULL))return false;
        const XrModuleSpec *spec=&ctx->graph->specs[m];
        const uint8_t zero[32]={0};const uint8_t *revision=memcmp(spec->source_content_fingerprint.bytes,zero,32)?spec->source_content_fingerprint.bytes:NULL;
        if(!source_item_resource(ctx,NULL,xr_hir_items_source(ctx->items,m,spec->source_path,
            spec->source_text,spec->source_length,revision)))return false;
        SourceNode *ast=source_module_root(ctx, m);if(!ast||!source_is(ast, XR_HIR_NODE_MODULE))continue;
        for(int i=0;i<source_program_form(ctx, ast).count;++i) {
            SourceNode *node=source_program_form(ctx, ast).statements[i];const char *name=NULL;uint32_t parent=0;
            if(!source_request_poll(ctx,node))return false;
            if(source_item(ctx, node)!=XR_HIR_DEF_ALIAS&&source_item(ctx, node)!=XR_HIR_DEF_UNION)
                name=source_declared_name(ctx,node);
            if(name&&*name) {
                uint32_t item=0;
                XrHirItemSpec item_spec={name,m,0,source_origin(ctx, node),source_span(ctx, node).line,source_span(ctx, node).column,XR_HIR_ITEM_DECLARATION};
                if(!source_item_reserve(ctx,node,item_spec,&item))return false;
                parent=item+1;
                if(source_item(ctx, node) == XR_HIR_DEF_FUNCTION&&!source_parameter_items(ctx,m,node,item+1))return false;
                if((source_item(ctx, node) == XR_HIR_DEF_STRUCT||source_item(ctx, node) == XR_HIR_DEF_CLASS||source_item(ctx, node) == XR_HIR_DEF_ENUM)&&
                    !source_nominal_parameter_items(ctx,m,node,item+1))return false;
                if(source_item(ctx, node) == XR_HIR_DEF_INTERFACE&&!source_interface_parameter_items(ctx,m,node,item+1))return false;
            }
            if(source_is_destructure_binding(node)) {
                SourceDestructurePlan plan={0};
                if(!source_destructure_pattern(ctx,node,&plan))return false;
                for(uint32_t f=0;f<plan.count;++f) {
                    const SourceDestructure *field=plan.fields[f].pattern;
                    XrHirItemSpec item_spec={source_destructure_form(ctx, field).as.identifier.name,m,0,source_origin(ctx, node),source_destructure_form(ctx, field).line,source_destructure_form(ctx, field).column,XR_HIR_ITEM_DECLARATION};
                    if(!source_item_reserve(ctx,node,item_spec,NULL))return false;
                }
            }
            if(source_is(node, XR_HIR_NODE_EXPORT) && !source_reexport_items(ctx,node))return false;
            if(source_is(node, XR_HIR_NODE_IMPORT)) {
                SourceImportStmtForm import = source_import_stmt_form(ctx, node);
                XrNameSpan binding=source_import_binding_span(ctx,&import,0);
                XrHirItemSpec item_spec={import.alias,m,0,source_origin(ctx, node),binding.line,binding.column,XR_HIR_ITEM_DECLARATION};
                if(!source_item_reserve(ctx,node,item_spec,NULL))return false;
                for(int p=0;p<import.member_count;++p) {
                    const SourceImportMember member=source_import_member(ctx,import.row,p);
                    XrNameSpan span=member.alias?member.alias_span:member.name_span;
                    item_spec=(XrHirItemSpec){member.alias?member.alias:member.name,m,0,source_origin(ctx, node),span.line,span.column,XR_HIR_ITEM_DECLARATION};
                    if(!source_item_reserve(ctx,node,item_spec,NULL))return false;
                }
            }
            SourceParameterItems walk={ctx,m,parent,0};
            if(!source_closure_parameter_items(node,&walk))return false;
        }
    }
    ctx->module=previous_module;
    return !xr_hir_items_errors(ctx->items)||source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"E0302: this name is declared twice");
}
/* Source maps numeric parameter ordinals while its own AST is alive. */
typedef struct SourceSuspendExplanation {
    SourceContext *source;
    const XrXirModule *module;
    char *text; /* Ends with what has been said so far. */
    size_t used, capacity;
    uint32_t parameter_source;
    bool truncated;
    uint32_t function; /* The one that the report stands in. */
} SourceSuspendExplanation;

static const char *source_physical_name(SourceContext *ctx, uint32_t function, uint32_t parameter) {
    if (function >= ctx->function_count) return NULL;
    const SourceFunction *body = &ctx->bodies[function];
    if (parameter < body->capture_count && body->capture_names)
        return body->capture_names[parameter];
    SourceNode *node = body->node;
    SourceParameter *const *parameters = NULL;
    uint32_t count = 0;
    if (node && (source_item(ctx, node) == XR_HIR_DEF_FUNCTION || source_is(node, XR_HIR_NODE_CLOSURE))) {
        parameters = source_function_decl_form(ctx, node).params;
        count = (uint32_t)source_function_decl_form(ctx, node).param_count;
    } else if (node && source_is_method(ctx, node)) {
        parameters = source_method_decl_form(ctx, node).params;
        count = (uint32_t)source_method_decl_form(ctx, node).param_count;
    }
    uint32_t physical = ctx->functions[function].parameter_count;
    if (node && !parameter && physical == count + 1 && source_is_method(ctx, node)) return "this";
    if (count > physical || parameter < physical - count || parameter - (physical - count) >= count) return NULL;
    return source_parameter_form(ctx, parameters[parameter - (physical - count)]).name;
}

/* What a report calls a function: its quoted name, or the line of code that has none. */
typedef struct SourceFunctionLabel {
    char text[160];
    bool written; /* The user wrote this function. */
} SourceFunctionLabel;
/* A partial name must still end on a UTF-8 boundary and close its quote. */
static void source_shorten_label(SourceFunctionLabel *label, size_t capacity) {
    XR_DCHECK(capacity >= sizeof("`...`") && capacity <= sizeof(label->text), "Invalid label capacity");
    size_t end = capacity - sizeof("...`");
    while (end && ((unsigned char)label->text[end] & 0xc0u) == 0x80u) --end;
    memcpy(label->text + end, "...`", sizeof("...`"));
}
static SourceFunctionLabel source_function_label(const SourceContext *ctx, uint32_t function) {
    SourceFunctionLabel label = {"a function value", false};
    if (function >= ctx->function_count) return label;
    const XrXirFunction *body = &ctx->functions[function];
    SourceNode *node = ctx->bodies[function].node;
    const int line = node ? source_span(ctx, node).line : 0;
    /* The body of a generator has a name of its own, which nobody wrote. */
    const char *written = !node ? NULL : source_item(ctx, node) == XR_HIR_DEF_FUNCTION ? source_function_decl_form(ctx, node).name :
        source_is_method(ctx, node) ? source_method_decl_form(ctx, node).name : NULL;
    int size = 0;
    /* A constructor is called by the name of its type. */
    const XrXirFunctionIdentity *identity = &ctx->identities[function];
    const XrXirLiteral *type = identity->method_kind == XR_XIR_CONSTRUCTOR && identity->nominal_owner &&
        identity->nominal_owner <= ctx->nominals.count ?
        &ctx->nominals.declarations[identity->nominal_owner - 1].name : NULL;
    if (type)
        size = snprintf(label.text, sizeof(label.text), "`%.*s`", (int)type->length, type->bytes);
    else if (body->name_length && body->name[0] != '$')
        size = snprintf(label.text, sizeof(label.text), "`%.*s`", (int)body->name_length, body->name);
    else if (written && *written)
        size = snprintf(label.text, sizeof(label.text), "`%s`", written);
    else if (line > 0)
        snprintf(label.text, sizeof(label.text), "the closure at line %d", line);
    label.written = size || line > 0;
    if (size >= (int)sizeof(label.text)) source_shorten_label(&label, sizeof(label.text));
    return label;
}
/* Whether MODULE belongs to the program, so that its author can change it. An
 * installed package does not; the package of the entry does. */
static bool source_own_module(const SourceContext *ctx, uint32_t module) {
    const XrModuleGraph *graph = ctx->graph;
    if (module >= (uint32_t)graph->spec_count) return false;
    const XrModuleSpec *spec = &graph->specs[module];
    if (spec->kind == XR_MOD_STDLIB || spec->host || !spec->source_path) return false;
    if (spec->kind != XR_MOD_PACKAGE || (int)module == graph->entry_index) return true;
    if (graph->entry_index < 0 || graph->entry_index >= graph->spec_count) return false;
    const char *own = graph->specs[graph->entry_index].authority.namespace_id, *name = spec->authority.namespace_id;
    return own && name && !strcmp(own, name);
}

#include "xxir_source_generic_growth.inc.c"
/* The end of the text about what takes memory. WHERE holds " at line N" or nothing. */
static void source_memory_tail(char *text, size_t size, XirMemoryCause cause, const char *where) {
    static const char *const does[] = {
        [XIR_MEMORY_STRING] = "makes a string", [XIR_MEMORY_CONTAINER] = "makes or grows a container",
        [XIR_MEMORY_OBJECT] = "makes an object", [XIR_MEMORY_ERROR] = "turns an error into an `Error`",
        [XIR_MEMORY_ITERATOR] = "makes or runs an iterator", [XIR_MEMORY_TASK] = "uses a task or a channel",
        [XIR_MEMORY_REPLACED] = "records an error while a `defer` runs",
        [XIR_MEMORY_COPY] = "copies a container", [XIR_MEMORY_WRITE] = "writes to a container, which may copy it first",
        [XIR_MEMORY_KEY] = "looks up a key that may allocate", [XIR_MEMORY_CLOSURE] = "makes a function value that keeps what it captures",
        [XIR_MEMORY_SLICE] = "takes a slice of a fixed array",
        [XIR_MEMORY_FUNCTION] = "calls a stored function value", [XIR_MEMORY_INTERFACE] = "calls a method of an interface",
        [XIR_MEMORY_NATIVE] = "may allocate", [XIR_MEMORY_FOREIGN] = "is a C function"};
    (void)snprintf(text, size, ", which %s%s", does[cause], where);
}

static XrXirStatus source_suspend_explain_step(void *context, const XirSuspendCauseStep *step) {
    SourceSuspendExplanation *walk = context;
    SourceContext *ctx = walk->source;
    if (step->function >= walk->module->function_count) return XR_XIR_BAD_STRUCTURE;
    const SourceFunctionLabel body = source_function_label(ctx, step->function);
    char *message = walk->text;
    const size_t capacity = walk->capacity;
    if (walk->truncated) return XR_XIR_OK;
    /* A function that only the compiler put between two others tells nothing. */
    if (!body.written && !step->terminal && !step->parameter_dependency) return XR_XIR_OK;
    char segment[512];
    /* The parameter transition has already named the literal's creator. */
    if (walk->parameter_source == step->function && !step->parameter_dependency && !step->terminal) {
        walk->parameter_source = UINT32_MAX;
        return XR_XIR_OK;
    }
    int written;
    static const char *const causes[] = {
        [XIR_WAIT_OPERATION] = ", which may suspend", [XIR_WAIT_FUNCTION] = ", which calls a `suspend fn`",
        [XIR_WAIT_ITERATOR] = ", which takes from an iterator that may suspend"};
    char memory[128], where[32] = "";
    if (step->memory) {
        const SourceFunction *end = &ctx->bodies[step->function];
        const int line = step->function != walk->function && step->instruction < ctx->functions[step->function].instruction_count &&
            end->debug_points && source_own_module(ctx, end->module) ? end->debug_points[step->instruction].range.line : 0;
        if (line > 0) (void)snprintf(where, sizeof(where), " at line %d", line);
        source_memory_tail(memory, sizeof(memory), step->memory, where);
    }
    const char *tail = !step->terminal ? " -> " : step->memory ? memory :
        step->parameter_dependency ? ", which calls a function value that may suspend" : causes[step->cause];
    if (step->parameter_dependency && step->callee < walk->module->function_count) {
        const SourceFunctionLabel callee = source_function_label(ctx, step->callee);
        const char *name = source_physical_name(ctx, step->callee, step->parameter);
        written = snprintf(segment, sizeof(segment), "%s -> %s%s%s of %s%s", body.text, name ? "parameter `" : "a captured value",
            name ? name : "", name ? "`" : "", callee.text, tail);
        walk->parameter_source = step->function;
    } else {
        written = snprintf(segment, sizeof(segment), "%s%s", body.text, tail);
        walk->parameter_source = UINT32_MAX;
    }
    if (walk->used + 4 > capacity) return XR_XIR_BAD_STRUCTURE;
    if (written < 0 || (size_t)written >= sizeof(segment) ||
        (size_t)written > capacity - walk->used - 4) {
        memcpy(message + walk->used, "...", 4);
        walk->truncated = true;
    } else {
        memcpy(message + walk->used, segment, (size_t)written + 1);
        walk->used += (size_t)written;
    }
    return XR_XIR_OK;
}

/* The parameter that the function value of FAILURE is passed for, or NULL. Its
 * type stands in the callee, so the callee is what the user has to know. */
static const char *source_sync_taker(SourceContext *ctx, const XirSyncFailure *failure, uint32_t *callee) {
    const XrXirFunction *body = failure->function < ctx->function_count ? &ctx->functions[failure->function] : NULL;
    if (!body || failure->instruction >= body->instruction_count) return NULL;
    uint32_t value = body->parameter_count + failure->instruction;
    for (uint32_t i = failure->instruction + 1; i < body->instruction_count; ++i) {
        const XrXirInstruction *call = &body->instructions[i];
        if ((call->op == XR_XIR_COPY || call->op == XR_XIR_FUNCTION_WEAKEN || xr_xir_op_same_function(&ctx->types, call)) &&
            call->args[0] == value)
            value = body->parameter_count + i;
        if ((call->op != XR_XIR_CALL && call->op != XR_XIR_INVOKE) || call->immediate < 0 ||
            (uint64_t)call->immediate >= ctx->function_count) continue;
        for (uint32_t a = 0; a < call->args[1]; ++a)
            if (body->operands[call->args[0] + a] == value) {
                *callee = (uint32_t)call->immediate;
                return source_physical_name(ctx, *callee, a);
            }
    }
    return NULL;
}

/* A range without an end holds everything after its start. */
static bool source_range_holds(const XrXirSourceRange *range, uint32_t module, int line, int column) {
    return module == range->module && line > 0 &&
        (line > range->line || (line == range->line && column >= range->column)) &&
        (!range->end_line || line < range->end_line || (line == range->end_line && column < range->end_column));
}

/* Whether DEFINITION, which a name in the tree leads to, is the function VALUE. A
 * library was compiled without its text, and then the name has to tell. */
static bool source_names_function(const SourceContext *ctx, XrHirDefId definition, const SourceFunction *value) {
    const XrHirTreeView *view = &ctx->tree->view;
    for (uint32_t step = 0; definition && view->definitions[definition - 1].target && step < 64; ++step)
        definition = view->definitions[definition - 1].target;
    if (!definition || !value->declaration) return false;
    const XrHirDefinition *row = &view->definitions[definition - 1];
    if (value->node) return row == source_definition(ctx, value->node);
    const XrXirSourceDeclaration *declaration = &ctx->query.declarations[value->declaration - 1];
    const char *name = source_tree_text(ctx, row->name);
    return row->module == declaration->range.module && name && !strcmp(name, declaration->name);
}
/* Where a name or a member of the statement at PLACE stands for VALUE, or PLACE. */
static XrXirSourceRange source_function_name_range(const SourceContext *ctx, const SourceFunction *value, XrXirSourceRange place) {
    const XrHirTreeView *view = &ctx->tree->view;
    const XrHirModule none = {0}, *module = place.module < view->module_count ? &view->modules[place.module] : &none;
    for (uint32_t i = 0; i < module->node_count; ++i) {
        const XrHirNode *node = &view->nodes[module->first_node - 1 + i];
        const XrHirSpan *at = &view->spans[module->first_node - 1 + i];
        const XrHirDefId definition = node->kind == XR_HIR_NODE_REFERENCE ? node->data :
            node->kind == XR_HIR_NODE_FIELD && node->member ? view->members[node->member - 1].target : 0;
        if (definition && source_range_holds(&place, place.module, (int)at->line, (int)at->column) &&
            source_names_function(ctx, definition, value))
            return (XrXirSourceRange){place.module, (int)at->line, (int)at->column, (int)at->end_line, (int)at->end_column};
    }
    return place;
}

/* The place of INSTRUCTION inside its statement: what a call calls, or the name
 * or the closure that makes a function value. */
static XrXirSourceRange source_instruction_position(SourceContext *ctx, uint32_t function, uint32_t instruction) {
    const XrXirSourceDebugPoint *point = &ctx->bodies[function].debug_points[instruction];
    const XrXirInstruction *op = &ctx->functions[function].instructions[instruction];
    XrXirSourceRange found = point->range;
    if (point->call_line > 0) {
        found.line = point->call_line;
        found.column = point->call_column;
        return found;
    }
    if (op->op != XR_XIR_FUNCTION_REF || op->immediate < 0 || (uint64_t)op->immediate >= ctx->function_count) return found;
    const SourceFunction *value = &ctx->bodies[op->immediate];
    const SourceSpan written = value->node ? source_span(ctx, value->node) : (SourceSpan){0};
    if (source_range_holds(&point->range, value->module, written.line, written.column)) {
        found.line = written.line;
        found.column = written.column;
        return found;
    }
    return source_function_name_range(ctx, value, found);
}

/* What a function that may wait or allocate breaks. The caller of this adds why,
 * so a text ends with a colon if FAILURE has a cause of its own. */
static const char *source_sync_message(SourceContext *ctx, const XirSyncFailure *failure, uint32_t promises,
    char *text, size_t size) {
    const char *end = failure->cause == UINT32_MAX ? "" : ": ";
    const SourceFunctionLabel own = source_function_label(ctx, failure->function);
    const SourceFunctionLabel callee = source_function_label(ctx, failure->callee);
    const uint32_t described = failure->kind == XIR_SYNC_ARGUMENT || (failure->memory && failure->kind == XIR_SYNC_VALUE) ?
        failure->callee : failure->function;
    const char *parameter = failure->parameter == UINT32_MAX || described >= ctx->function_count ? NULL :
        source_physical_name(ctx, described, failure->parameter);
    const char *name = parameter ? parameter : "a callback";
    const XrXirInterfaceTable *interfaces = ctx->types.interfaces;
    const XrXirInterfaceDeclaration *interface = interfaces && failure->interface < interfaces->count ?
        &interfaces->declarations[failure->interface] : NULL;
    /* A program cannot add a word to a declaration of a library. */
    const bool changeable = failure->kind == XIR_SYNC_OVERRIDE ?
        failure->callee < ctx->function_count && source_own_module(ctx, ctx->bodies[failure->callee].module) :
        interface && source_own_module(ctx, ctx->interface_sources[failure->interface]->module);
    const char *advice = changeable ? "Write `suspend fn` there, or remove the wait" : "Remove the wait";
    /* A wait allocates. FUNCTION may have promised no more than never to allocate. */
    const bool allocates = failure->memory || (!(promises & XR_XIR_FUNCTION_NO_SUSPEND) && (promises & XR_XIR_FUNCTION_NO_ALLOC) &&
        (failure->kind == XIR_SYNC_PROMISE || failure->kind == XIR_SYNC_OVERRIDE_PARAMETER ||
            failure->kind == XIR_SYNC_IMPLEMENTATION_PARAMETER));
    const char *code = allocates ? "E0339" : "E0385", *never = allocates ? "allocates" : "suspends";
    int line = 0;
    if (failure->kind == XIR_SYNC_ARGUMENT && described < ctx->function_count &&
        failure->origin < ctx->functions[described].instruction_count && ctx->bodies[described].debug_points)
        line = ctx->bodies[described].debug_points[failure->origin].range.line;
    XrDiagStatus status = XR_DIAG_OK;
    switch (failure->kind) {
    case XIR_SYNC_VALUE: {
        if (failure->memory) {
            status = source_format(ctx, text, size, "E0339: %s needs a function that never allocates for `%s`. "
                "Only a call that names it can keep to that, so it cannot be a function value here", callee.text, name);
            break;
        }
        uint32_t taker = UINT32_MAX;
        const char *taken = source_sync_taker(ctx, failure, &taker);
        status = taken ? source_format(ctx, text, size, "E0385: `%s` of %s takes a function that never suspends%s", taken,
                source_function_label(ctx, taker).text, end) :
            source_format(ctx, text, size,
                "E0385: a `fn` in this place must never suspend. Write `suspend fn` in the type, or remove the wait%s", end);
        break;
    }
    case XIR_SYNC_ARGUMENT:
        status = line > 0 ? source_format(ctx, text, size,
                "%s: %s needs a function that never %s for `%s`, see line %d there%s", code, callee.text, never, name, line, end) :
            parameter ? source_format(ctx, text, size,
                "%s: `%s` of %s takes a function that never %s%s", code, name, callee.text, never, end) :
            source_format(ctx, text, size, "%s: this call takes a function that never %s%s", code, never, end);
        break;
    case XIR_SYNC_OVERRIDE:
        status = parameter ? source_format(ctx, text, size,
                "E0385: this override suspends if `%s` does, and the method that it overrides never suspends", name) :
            failure->cause == UINT32_MAX ? source_format(ctx, text, size,
                "E0385: the method that %s overrides never suspends. %s", own.text,
                changeable ? "Write `suspend fn` there first" : "Remove `suspend` here") :
            source_format(ctx, text, size,
                "E0385: the method that %s overrides never suspends. %s%s", own.text, advice, end);
        break;
    case XIR_SYNC_OVERRIDE_PARAMETER:
        status = source_format(ctx, text, size,
            "%s: this override needs a function that never %s for `%s`, and the method that it overrides takes any", code, never, name);
        break;
    case XIR_SYNC_IMPLEMENTATION:
        status = parameter ? source_format(ctx, text, size,
                "E0385: this method suspends if `%s` does, so write `suspend fn` before its name in the interface", name) :
            source_format(ctx, text, size,
                "E0385: the interface `%.*s` says that %s never suspends. %s%s",
                interface ? (int)interface->name.length : 1, interface ? interface->name.bytes : "?", own.text, advice, end);
        break;
    case XIR_SYNC_IMPLEMENTATION_PARAMETER:
        status = allocates ? source_format(ctx, text, size,
                "E0339: this method needs a function that never allocates for `%s`, and the interface takes any", name) :
            source_format(ctx, text, size,
                "E0385: this method needs a function that never suspends for `%s`, and the interface takes a `suspend fn`", name);
        break;
    default:
        status = allocates ? source_format(ctx, text, size,
                failure->memory ? "E0339: %s must never allocate%s" : "E0339: %s must never allocate, and so never suspend%s",
                own.text, end) :
            source_operator_body(ctx, failure->function) ?
            source_format(ctx, text, size, "E0212: an operator cannot suspend%s", end) :
            source_format(ctx, text, size, "E0385: %s must never suspend%s", own.text, end);
        break;
    }
    return status == XR_DIAG_OK ? text : allocates ?
        "E0339: a function that may allocate stands where a call must never allocate" :
        "E0385: a function that may suspend stands where a call must never suspend";
}

static XrXirStatus source_suspend_has_parameter(void *context, const XirSuspendCauseStep *step) {
    bool *present = context;
    *present |= step->parameter_dependency;
    return XR_XIR_OK;
}

/* The source name of the variable VALUE, from the lexical bindings visible at
 * INSTRUCTION; NULL when none names it. */
static const char *source_variable_name(SourceContext *ctx, uint32_t function, uint32_t instruction, uint32_t value) {
    const SourceFunction *body = &ctx->bodies[function];
    if (!body->debug_points || instruction >= ctx->functions[function].instruction_count) return NULL;
    uint32_t binding = body->debug_points[instruction].environment;
    const char *name = NULL;
    /* A name given `ref` stands for the same binding as the name around it that owns it. */
    for (uint32_t depth = 0; binding && binding <= body->debug_binding_count && depth < body->debug_binding_count; ++depth) {
        const XrXirSourceDebugBinding *entry = &body->debug_bindings[binding - 1];
        if (entry->value == value && entry->declaration && entry->declaration <= ctx->query.declaration_count)
            name = ctx->query.declarations[entry->declaration - 1].name;
        binding = entry->parent;
    }
    return name;
}

/* Refuses the body of LOCATION at its instruction. */
static void source_fail_location(SourceContext *ctx, const XrXirDiagnostic *location, XrXirStatus status,
    const char *message) {
    const uint32_t f = location->function;
    ctx->module = ctx->bodies[f].module;
    source_fail(ctx, ctx->bodies[f].node, status, message);
    if (location->instruction >= ctx->functions[f].instruction_count || !ctx->bodies[f].debug_points) return;
    const XrXirSourceRange range = ctx->bodies[f].debug_points[location->instruction].range;
    if (range.line <= 0) return;
    ctx->diagnostic.module = range.module;
    ctx->diagnostic.line = range.line;
    ctx->diagnostic.column = range.column;
}

#include "xxir_source_loan_report.inc.c"

/* Diagnostic text is copied before the immutable numeric owner is released. */
static void source_effect_explain(void *context, const XrXirModule *module,
    const XrXirEffects *effects, const XrXirDiagnostic *location) {
    SourceContext *ctx = context;
    if (ctx->diagnostic.status == XR_XIR_OK && location->function < module->function_count &&
        (location->reason == XR_XIR_DIAGNOSTIC_FIELD_BORROW ||
            location->reason == XR_XIR_DIAGNOSTIC_MODULE_BORROW_ACCESS ||
            location->reason == XR_XIR_DIAGNOSTIC_MODULE_BORROW_UNKNOWN)) {
        source_borrow_explain(ctx, module, effects, location);
        return;
    }
    if (ctx->diagnostic.status == XR_XIR_OK && location->function < module->function_count &&
        location->reason == XR_XIR_DIAGNOSTIC_CALLBACK_PATH) {
        source_callback_path_explain(ctx, module, effects, location);
        return;
    }
    const bool cleanup = location->reason == XR_XIR_DIAGNOSTIC_CLEANUP_SUSPEND;
    const bool thread = location->reason == XR_XIR_DIAGNOSTIC_THREAD_SUSPEND;
    if (ctx->diagnostic.status != XR_XIR_OK ||
        (location->reason != XR_XIR_DIAGNOSTIC_NO_SUSPEND && location->reason != XR_XIR_DIAGNOSTIC_NO_ALLOC && !cleanup && !thread) ||
        location->function >= module->function_count) return;
    uint32_t function = location->function, instruction = cleanup ? location->related - 1 : UINT32_MAX;
    XirSyncFailure failure = {.kind = XIR_SYNC_KEPT};
    if (!cleanup && !thread && xir_effects_sync_failure(effects, &failure) != XR_XIR_OK) return;
    if (cleanup) {
        bool parameter = false;
        XrXirStatus status = xir_effects_suspend_trace(effects, function, instruction, source_suspend_has_parameter, &parameter, ctx->request);
        if (status != XR_XIR_OK || !parameter) return;
    }
    ctx->module = ctx->bodies[function].module;
    char message[512];
    source_fail(ctx, ctx->bodies[function].node, location->status, cleanup ?
        "E0392: a deferred call must not suspend or start a task: " :
        thread ? "E0385: the body of a thread must not suspend: " :
        source_sync_message(ctx, &failure, module->declarations->functions[function].promises, message, sizeof(message)));
    /* What waits inside a cleanup is found at the entry of the cleanup. */
    uint32_t entered = failure.kind == XIR_SYNC_PROMISE && location->related ? location->related - 1 : location->instruction;
    if (entered < ctx->functions[function].instruction_count && ctx->bodies[function].debug_points) {
        XrXirSourceRange range = failure.kind == XIR_SYNC_VALUE || failure.kind == XIR_SYNC_ARGUMENT ?
            source_instruction_position(ctx, function, entered) : ctx->bodies[function].debug_points[entered].range;
        if (range.line > 0) {
            ctx->diagnostic.module = range.module;
            ctx->diagnostic.line = range.line;
            ctx->diagnostic.column = range.column;
        }
    }
    SourceSuspendExplanation walk = {ctx, module, ctx->diagnostic.message, strlen(ctx->diagnostic.message),
        sizeof(ctx->diagnostic.message), UINT32_MAX, false, function};
    if (thread) function = (uint32_t)ctx->functions[function].instructions[location->instruction].immediate;
    XrXirStatus status = failure.kind != XIR_SYNC_KEPT ?
        xir_effects_sync_trace(effects, source_suspend_explain_step, &walk, ctx->request) :
        xir_effects_suspend_trace(effects, function, instruction, source_suspend_explain_step, &walk, ctx->request);
    if (status != XR_XIR_OK) {
        ctx->diagnostic.status = status;
        memcpy(ctx->diagnostic.message, "invalid numeric suspension cause", sizeof("invalid numeric suspension cause"));
    }
}

#include "xxir_source_wait_report.inc.c"
#include "xxir_source_escape.inc.c"
/* Why a loop over a receiver, or a call with one inside, would wait for this function itself. */
static const char *source_drain_cause(SourceContext *ctx, const XrXirDiagnostic *location, char *text, size_t size) {
    const XrXirFunction *function = &ctx->functions[location->function];
    const char *name = source_variable_name(ctx, location->function, location->instruction,
        function->parameter_count + location->related - 1u);
    const char *what = function->instructions[location->instruction].op == XR_XIR_CHANNEL_RECV ? "loop only ends" : "call only returns";
    XrDiagStatus status = name ? source_format(ctx, text, size, "E0340: this %s when the channel is closed, and `%s` still keeps it "
        "open here; give the last sender away with `move`, or close it first", what, name) :
        source_format(ctx, text, size, "E0340: this %s when the channel is closed, and this function still has a sender of it; "
            "give the last one away with `move`, or close it first", what);
    return status == XR_DIAG_OK ? text : NULL;
}

/* The binding of the script that an instruction moves out of its slot, or NULL. */
static const SourceName *source_moved_slot(SourceContext *ctx, uint32_t function, uint32_t instruction) {
    const XrXirFunction *body = &ctx->functions[function];
    const XrXirInstruction *op = &body->instructions[instruction];
    if (op->op != XR_XIR_PLACE_TAKE || xr_xir_place_kind(body, op->args[0]) != XR_XIR_PLACE_SLOT) return NULL;
    const int64_t slot = body->instructions[op->args[0] - body->parameter_count].immediate;
    const SourceName *name = ctx->names[ctx->graph->entry_index];
    while (name && (name->kind != SOURCE_SLOT || name->index != slot)) name = name->next;
    return name;
}

/* The source name of the variable that an instruction moves. */
static const char *source_moved_name(SourceContext *ctx, uint32_t function, uint32_t instruction) {
    const XrXirInstruction *op = &ctx->functions[function].instructions[instruction];
    const SourceName *slot = source_moved_slot(ctx, function, instruction);
    return slot ? slot->name : op->op == XR_XIR_PLACE_TAKE || op->op == XR_XIR_VALUE_TAKE ?
        source_variable_name(ctx, function, instruction, op->args[0]) : NULL;
}

/* The refusal of a move because something that runs behind it uses the value:
 * a closure, or a function of the script that `call` runs. */
static XrDiagStatus source_move_used(SourceContext *ctx, uint32_t function, uint32_t move, uint32_t call, int line,
    const char *subject, char *buffer, size_t size) {
    const SourceName *slot = move < ctx->functions[function].instruction_count ? source_moved_slot(ctx, function, move) : NULL;
    const XrXirInstruction *op = slot && call ? &ctx->functions[function].instructions[call - 1] : NULL;
    const bool defaulted = op && (op->op == XR_XIR_CALL_DEFAULT || op->op == XR_XIR_INVOKE_DEFAULT);
    const XrHirId used = op && xr_xir_op_references_function(op->op) ? source_capture_function(ctx, ctx->bodies[op->immediate].node) : 0;
    char way[256] = "", at[32] = "";
    if (used && !source_capture_way(ctx, used, slot->node->row.data, way, sizeof(way))) return XR_DIAG_RESOURCE;
    if (line > 0) snprintf(at, sizeof(at), " at line %d", line);
    return source_format(ctx, buffer, size, defaulted ? "E0382: cannot move %s: the default value of a parameter still uses it%s%s" :
        used ? "E0382: cannot move %s: a function that still uses it runs%s%s" :
        "E0382: cannot move %s: a live closure capture still uses it%s%s", subject, at, way);
}

/* A move-flow cause. The diagnostic names the variable when the moving
 * instruction is known, and the line of the instruction the reason relates. */
static const char *source_move_cause(SourceContext *ctx, XrXirDiagnostic location, char *buffer, size_t size) {
    uint32_t move = location.instruction, other = location.related;
    if (location.function >= ctx->function_count) return NULL;
    uint32_t count = ctx->functions[location.function].instruction_count;
    const SourceFunction *body = &ctx->bodies[location.function];
    if (location.reason == XR_XIR_DIAGNOSTIC_USE_AFTER_MOVE) { move = other ? other - 1 : UINT32_MAX; other = location.related; }
    const char *name = move < count ? source_moved_name(ctx, location.function, move) : NULL;
    int line = other && other <= count && body->debug_points ? body->debug_points[other - 1].range.line : 0;
    char subject[96] = "this variable";
    if (name && source_format(ctx, subject, sizeof(subject), "'%s'", name) != XR_DIAG_OK) return NULL;
    XrDiagStatus status =
        location.reason == XR_XIR_DIAGNOSTIC_USE_AFTER_MOVE ?
            (line > 0 ? source_format(ctx, buffer, size,
                "E0396: %s used after move, on at least one path (moved at line %d)", name ? subject : "value", line) :
             source_format(ctx, buffer, size, "E0396: %s used after move, on at least one path", name ? subject : "value")) :
        location.reason == XR_XIR_DIAGNOSTIC_MOVE_LENT ?
            (line > 0 ? source_format(ctx, buffer, size,
                "E0382: cannot move %s: a ref to it is still used at line %d", subject, line) :
             source_format(ctx, buffer, size, "E0382: cannot move %s: a ref to it is still used", subject)) :
        source_move_used(ctx, location.function, move, other <= count ? other : 0, line, subject, buffer, size);
    return status == XR_DIAG_OK ? buffer : NULL;
}

/* Whether TYPE names, at any depth, a type that its own module keeps from USER. */
static bool source_type_hidden(SourceContext *ctx, XrXirType id, uint32_t user, uint32_t depth) {
    const XrXirTypeNode *type = depth ? xr_xir_type_node(&ctx->types, id) : NULL;
    if (!type) return false;
    const XrXirNominalType *named = &type->nominal;
    if (type->kind == XR_XIR_TYPE_NOMINAL && named->declaration < ctx->nominals.count) {
        const XrXirNominalDeclaration *declaration = &ctx->nominals.declarations[named->declaration];
        XrXirDeclarations declarations;
        (void)source_module_view(ctx, &declarations);
        for (uint32_t m = 0; m < ctx->module_count && !declaration->exported; ++m)
            if (ctx->modules[m].name_length == declaration->module.length &&
                !memcmp(ctx->modules[m].name, declaration->module.bytes, declaration->module.length))
                return !xr_xir_module_same_scope(&declarations, user, m);
    }
    bool hidden = source_type_hidden(ctx, type->element, user, depth - 1) ||
        source_type_hidden(ctx, type->result, user, depth - 1);
    for (uint32_t a = 0; !hidden && type->kind == XR_XIR_TYPE_NOMINAL && a < named->argument_count; ++a)
        hidden = source_type_hidden(ctx, named->arguments[a], user, depth - 1);
    for (uint32_t p = 0; !hidden && type->parameters && p < type->parameter_count; ++p)
        hidden = source_type_hidden(ctx, type->parameters[p].type, user, depth - 1);
    return hidden;
}
/* Whether an instruction gives a value whose type its own module keeps. */
static bool source_type_kept(SourceContext *ctx, const XrXirDiagnostic *location) {
    return location->function < ctx->function_count &&
        location->instruction < ctx->functions[location->function].instruction_count &&
        source_type_hidden(ctx, ctx->functions[location->function].instructions[location->instruction].type,
            ctx->bodies[location->function].module, 8);
}
static XrXirOp source_check_operation(const SourceContext *ctx, XrXirDiagnostic location) {
    return location.function < ctx->function_count &&
        location.instruction < ctx->functions[location.function].instruction_count ?
        ctx->functions[location.function].instructions[location.instruction].op : XR_XIR_INVALID;
}
/* What an instruction asks for that the checker states only as a bad type. */
static const char *source_check_cause(SourceContext *ctx, XrXirDiagnostic location, XrXirStatus status) {
    const XrXirOp operation = source_check_operation(ctx, location);
    if (status == XR_XIR_BUDGET) return "the program is too large to check";
    if (status == XR_XIR_UNRESOLVED) return "what this runs is not known well enough to check the borrows around it";
    if (status == XR_XIR_BAD_VALUE && operation == XR_XIR_RETURN)
        return "E0383: this view borrows from a value that ends with the function";
    const char *refused = status == XR_XIR_BAD_VALUE ? source_view_use_refused(ctx, &location) : NULL;
    if (refused) return refused;
    if (status == XR_XIR_BAD_VALUE && location.instruction != UINT32_MAX) return SOURCE_LOAN_CONFLICT;
    if (status == XR_XIR_BAD_TYPE && source_type_kept(ctx, &location))
        return "the type of this value is not exported from its declaring module";
    return operation == XR_XIR_ATOMIC_LOAD ? "an atomic load cannot use an ordering that releases" :
        operation == XR_XIR_ATOMIC_STORE ? "an atomic store cannot use an ordering that acquires" :
        operation == XR_XIR_ENUM_NEW ? "this TaskResult does not list the error that it is given" :
        "the compiler does not accept this code and cannot say why yet";
}
/* Says why a check failed, unless the check has explained it already. */
static void source_check_failure(SourceContext *ctx, XrXirDiagnostic location, XrXirStatus status) {
    if (ctx->diagnostic.status != XR_XIR_OK) return;
    if (source_type_check_failure(ctx, location, status)) return;
    if (status == XR_XIR_BUDGET && source_growth_explain(ctx)) return;
    char related[192] = {0};
    const char *moved = location.reason == XR_XIR_DIAGNOSTIC_USE_AFTER_MOVE ||
        location.reason == XR_XIR_DIAGNOSTIC_MOVE_CAPTURED || location.reason == XR_XIR_DIAGNOSTIC_MOVE_LENT ?
        source_move_cause(ctx, location, related, sizeof(related)) : NULL;
    char borrowed[512];
    const char *lent = location.reason == XR_XIR_DIAGNOSTIC_LOAN_IN_USE || location.reason == XR_XIR_DIAGNOSTIC_SHARED_LOAN_SUSPEND ?
        source_loan_cause(ctx, &location, borrowed, sizeof(borrowed)) :
        location.reason == XR_XIR_DIAGNOSTIC_VIEW_OTHER_SOURCE ?
        source_other_source_cause(ctx, &location, borrowed, sizeof(borrowed)) :
        location.reason == XR_XIR_DIAGNOSTIC_DRAIN_HOLDS_SENDER ?
        source_drain_cause(ctx, &location, borrowed, sizeof(borrowed)) : NULL;
    SourceNode *site = NULL;
    if (location.function < ctx->function_count) {
        site = ctx->bodies[location.function].node;
        ctx->module = ctx->bodies[location.function].module;
    }
    const char *cause = location.reason == XR_XIR_DIAGNOSTIC_THREAD_SUSPEND ?
        "E0385: the body of a thread must not suspend" :
        location.reason == XR_XIR_DIAGNOSTIC_REDUCE_DIRECT ?
        "parallel.reduce is called directly, so that its combine function can be checked" :
        location.reason == XR_XIR_DIAGNOSTIC_REDUCE_UNKNOWN ?
        "parallel.reduce must know its combine function; pass a function by name or write a closure here" :
        location.reason == XR_XIR_DIAGNOSTIC_CALLABLE_CAPTURE ?
        "E0358: sendable function captures must be immutable and Sendable" :
        location.reason == XR_XIR_DIAGNOSTIC_REDUCE_COMBINE ?
        "parallel.reduce combine requires a side-effect-free scalar function" :
        location.reason == XR_XIR_DIAGNOSTIC_NO_SUSPEND ?
        source_operator_body(ctx, location.function) ? "E0212: an operator cannot suspend or call a function that may suspend" :
        "E0385: a function that may suspend stands where a call must never suspend" :
        location.reason == XR_XIR_DIAGNOSTIC_CLEANUP_SUSPEND ?
        "E0392: a deferred call must not suspend or start a task" :
        location.reason == XR_XIR_DIAGNOSTIC_USE_AFTER_MOVE && moved ? moved :
        location.reason == XR_XIR_DIAGNOSTIC_USE_AFTER_MOVE ?
        "E0396: value used after move, on at least one path" :
        location.reason == XR_XIR_DIAGNOSTIC_MOVE_TWICE ?
        "E0396: one call moves the same value twice" :
        (location.reason == XR_XIR_DIAGNOSTIC_MOVE_CAPTURED || location.reason == XR_XIR_DIAGNOSTIC_MOVE_LENT) && moved ?
        moved :
        location.reason == XR_XIR_DIAGNOSTIC_MOVE_CAPTURED ?
        "E0382: cannot move this variable: a live closure capture still uses it" :
        location.reason == XR_XIR_DIAGNOSTIC_MOVE_LENT ?
        "E0382: cannot move this variable: a ref to it is still used" :
        location.reason == XR_XIR_DIAGNOSTIC_UNINITIALIZED_READ ?
        "E0372: this variable may be read before it has a value" :
        location.reason == XR_XIR_DIAGNOSTIC_READONLY_WRITE ?
        "write may overwrite already initialized const storage" :
        location.reason == XR_XIR_DIAGNOSTIC_TASK_SENDABLE ?
        "Task arguments and captures must satisfy Sendable" :
        location.reason == XR_XIR_DIAGNOSTIC_TASK_CELL_CAPTURE ?
        "E0363: a task cannot capture a `var`; pass its value as an argument" :
        location.reason == XR_XIR_DIAGNOSTIC_MODULE_BORROW_ACCESS ?
        "E0382: the ref to a module variable conflicts with a call that uses it too" :
        location.reason == XR_XIR_DIAGNOSTIC_MODULE_BORROW_UNKNOWN ?
        "E0382: the ref to a module variable conflicts with a call that may use it too" :
        lent ? lent :
        location.reason == XR_XIR_DIAGNOSTIC_SHARED_LOAN_SUSPEND ?
        "E0382: this may wait while shared data is borrowed, and another task could change it meanwhile" :
        location.reason == XR_XIR_DIAGNOSTIC_VIEW_UNAVAILABLE ?
        "this mutable view may already have been given away on a path that leads here" :
        location.reason == XR_XIR_DIAGNOSTIC_VIEW_MULTIPLE_SOURCES ?
        "E0384: this result has more than one possible source, so keep only one view, pointer or ref parameter" :
        location.reason == XR_XIR_DIAGNOSTIC_VIEW_NO_SOURCE ?
        "E0384: this view has no input to borrow from, so pass the data as a view or a ref parameter" :
        location.reason == XR_XIR_DIAGNOSTIC_POINTER_SOURCE ?
        "E0384: a returned pointer cannot borrow from this parameter, so use a pointer parameter as its source" :
        location.reason == XR_XIR_DIAGNOSTIC_MOVE_VIEW_PARAMETER ?
        "E0397: a view only borrows its data, so remove `move` from the parameter" :
        location.reason == XR_XIR_DIAGNOSTIC_VIEW_BOUNDARY ?
        "this view type is not supported here yet: parameters, results and local views accept only "
        "Slice<i64>, Slice<u8>, Ptr<u8> and MutPtr<u8>, and local views also MutSlice<i64> and MutSlice<u8>" :
        location.reason == XR_XIR_DIAGNOSTIC_FIELD_BORROW ?
        "E0382: the view or ref of a class field conflicts with a call that may use the same field" :
        source_check_cause(ctx, location, status);
    source_fail(ctx, site, status, cause);
    if (status == XR_XIR_UNRESOLVED && location.reason == XR_XIR_DIAGNOSTIC_NONE &&
        source_check_operation(ctx, location) == XR_XIR_RANGE_BORROW && source_mistake_lost_ref_call(ctx, site))
        source_mistake_doubt(ctx);
    if (location.function<ctx->function_count &&
        location.instruction<ctx->functions[location.function].instruction_count &&
        ctx->bodies[location.function].debug_points) {
        XrXirSourceRange range=ctx->bodies[location.function].debug_points[location.instruction].range;
        if (range.line>0) {
            ctx->diagnostic.module=range.module;ctx->diagnostic.line=range.line;ctx->diagnostic.column=range.column;
        }
    }
}

static XrXirStatus source_semantic_begin(void *context, const XrXirEffects *effects) {
    SourceContext *ctx = context;
    XrXirStatus status = source_effect_bindings_prepare(ctx, effects);
    if (status == XR_XIR_OK && !source_escape_prepare(ctx)) status = ctx->diagnostic.status;
    return status;
}

static XrXirRootRefiner source_semantic_refiner(SourceContext *ctx) {
    return (XrXirRootRefiner){.context=ctx,.explain=source_effect_explain,
        .begin=source_semantic_begin,.observe=source_escape_observe,.points=source_escape_points,
        .prepare=source_escape_finish,.admit=source_view_admit};
}

static bool source_semantic_prepare(SourceContext *ctx) {
    XrXirDeclarations declarations;
    XrXirModule module=source_module_view(ctx,&declarations);
    XrXirDiagnostic location={XR_XIR_OK,UINT32_MAX,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0};
    XirEffectInput input={&module,ctx->construction,ctx->request};
    XrXirStatus status=xir_compile_structure_verify_input(&ctx->compile,input,&location);
    for (uint32_t f=0;status==XR_XIR_OK && f<ctx->function_count;++f)
        if (ctx->bodies[f].initialization_regions)
            status=xr_xir_compile_initialization_check(&ctx->compile,&module,f,
                ctx->bodies[f].initialization_regions,&location);
    if (status==XR_XIR_OK) {
        XrXirRootRefiner refiner=source_semantic_refiner(ctx);
        location=(XrXirDiagnostic){XR_XIR_OK,UINT32_MAX,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0};
        status=xir_effects_prepare_verified_input(&ctx->compile,input,&refiner,&ctx->semantic_prepare,&location);
    }
    if (status==XR_XIR_OK) return true;
    source_check_failure(ctx,location,status);
    return false;
}

static bool source_typed_body_finish(SourceContext *ctx) {
    XrXirStatus status=xr_xir_typed_body_finish(ctx->typed_body,ctx->request);
    if (status!=XR_XIR_OK) return source_fail(ctx,NULL,status,"typed body has an unconsumed or unprojected use");
    return true;
}

/* Ordinary and closure IDs are settled. Implicit derived constructors
 * and the implicit parents of staged children each need one private
 * companion, including intermediate classes in either declaration order. */
static bool source_class_implicit_stages(SourceContext *ctx,uint32_t *begin,uint32_t *end) {
    *begin=*end=ctx->function_count;
    uint8_t *needed=NULL;
    uint32_t count=0;
    for(uint32_t d=0;d<ctx->nominals.count;++d) {
        if(!(d%64) && !source_request_poll(ctx,NULL))return false;
        const XrXirNominalDeclaration *type = &ctx->nominals.declarations[d];
        uint32_t parent = type->parent;
        bool is_open = type->kind == XR_XIR_NOMINAL_CLASS && (type->flags & XR_XIR_NOMINAL_OPEN);
        if (!parent && !is_open) continue;
        SourceName *child = ctx->nominal_sources[d];
        SourceName *base = parent ? ctx->nominal_sources[parent - 1] : NULL;
        if(child->checked_library)continue;
        if(!source_request_poll(ctx,child->node))return false;
        XrXirTypedNominalDefaults own=source_hir_nominal_defaults(ctx,d);
        if(ctx->diagnostic.status!=XR_XIR_OK)return false;
        if (!own.constructor && is_open) {
            ctx->module = child->module;
            return source_class_open_refused(ctx, child->node,
                "a field has no default value and the class has no constructor");
        }
        if(!own.constructor)
            return source_fail(ctx,child->node,XR_XIR_BAD_TYPE,"this class cannot be constructed: a field has no default value and no constructor gives it one");
        /* A library must also supply a stage to future subclasses. In a
         * program the actual child, if any, requests its parent's stage. */
        if (!parent && ctx->linkage_kind != XR_XIR_LIBRARY) continue;
        if(!own.implicit_initializer && !ctx->bodies[own.constructor].constructor_stage)continue;
        bool implicit_base=false;
        if(base && !base->checked_library && !(needed && needed[parent-1])) {
            implicit_base=source_hir_nominal_defaults(ctx,parent-1).implicit_initializer!=0;
            if(ctx->diagnostic.status!=XR_XIR_OK)return false;
        }
        if(!own.implicit_initializer && !implicit_base)continue;
        if(!needed) {
            needed=source_alloc(ctx,ctx->nominals.count,sizeof(*needed));
            if(!needed)return false;
        }
        if(own.implicit_initializer && !needed[d]) {needed[d]=1;++count;}
        if(implicit_base) {needed[parent-1]=1;++count;}
    }
    if(!count)return ctx->diagnostic.status==XR_XIR_OK;
    uint32_t limit=ctx->compile.limits.functions;
    if(ctx->function_count>limit || count>limit-ctx->function_count)
        return source_fail(ctx,NULL,XR_XIR_BUDGET,"implicit class field helper inventory exhausted");
    uint32_t additional=limit-ctx->function_capacity;
    if(additional>count)additional=count;
    if(!source_materialization_storage(ctx,ctx->function_capacity+additional))return false;
    for(uint32_t d=0;d<ctx->nominals.count;++d) {
        if(!(d%64) && !source_request_poll(ctx,NULL))return false;
        if(!needed[d])continue;
        SourceName *owner=ctx->nominal_sources[d];
        uint32_t constructor=source_hir_nominal_defaults(ctx,d).implicit_initializer;
        if(!source_request_poll(ctx,owner->node) || !constructor)return false;
        uint32_t helper=ctx->function_count++;
        if(!source_class_stage_declare(ctx,owner,constructor,helper,true))return false;
    }
    source_release_private(needed);
    *end=ctx->function_count;return true;
}
static bool source_class_implicit_stages_prepare(SourceContext *ctx,uint32_t begin,uint32_t end) {
    for(uint32_t f=begin;f<end;++f)
        if(!source_initialization_prepare(ctx,f))return false;
    return true;
}
/* Resolve the generated initializer graph before applying the existing
 * non-throwing class transaction boundary, including unused declarations. */
static bool source_class_implicit_stages_check(SourceContext *ctx,uint32_t begin,uint32_t end) {
    /* Even without a subclass the promise must hold. Check the inferred
     * initializer after local errors settle, without synthesizing a stage. */
    for (uint32_t d = 0; d < ctx->nominals.count; ++d) {
        const XrXirNominalDeclaration *type = &ctx->nominals.declarations[d];
        if (type->kind != XR_XIR_NOMINAL_CLASS || !(type->flags & XR_XIR_NOMINAL_OPEN)) continue;
        SourceName *owner = ctx->nominal_sources[d];
        if (owner->checked_library) continue;
        if (!source_request_poll(ctx, owner->node)) return false;
        uint32_t initializer = source_hir_nominal_defaults(ctx, d).implicit_initializer;
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
        if (initializer && ctx->functions[initializer].error_type != XR_XIR_NEVER) {
            ctx->module = owner->module;
            return source_class_open_refused(ctx, owner->node, "a field default of a base class cannot throw yet");
        }
    }
    for(uint32_t f=begin;f<end;++f) {
        if(!source_request_poll(ctx,ctx->bodies[f].node))return false;
        if (ctx->functions[f].error_type == XR_XIR_NEVER) continue;
        SourceNode *node = ctx->bodies[f].node;
        ctx->module = ctx->bodies[f].module;
        if (source_definition(ctx, node)->flags & XR_HIR_DEF_OPEN)
            return source_class_open_refused(ctx, node, "a field default of a base class cannot throw yet");
        return source_fail(ctx, node, XR_XIR_UNSUPPORTED,
            "E0350: a field default of a class that extends or is extended cannot throw yet");
    }
    return true;
}
static void source_construct(SourceContext *ctx, XrXirSourceResult *output) {
    if(!source_hir_body_begin(ctx))return;
    ctx->query_ready = true;
    ctx->declarations_building = true;
    bool declarations_ready = source_query_modules(ctx) && source_items_prepare(ctx) && collect_declarations(ctx);
    ctx->declarations_building = false;
    /* No function is being built until the first body begins. What a check of
     * the declarations refuses is not about the one that was read last. */
    ctx->module = ctx->function = (uint32_t)ctx->graph->entry_index;
    uint32_t first_implicit_stage,last_implicit_stage;
    if (declarations_ready && (!ctx->core_factory || source_core_contract(ctx)) &&
        source_implementations_bind(ctx) && source_derived_comparison_fields(ctx) && source_generator_named_factories(ctx) &&
        source_class_witnesses(ctx) && source_class_implicit_stages(ctx,&first_implicit_stage,&last_implicit_stage) &&
        build_bodies(ctx) &&
        source_class_implicit_stages_prepare(ctx,first_implicit_stage,last_implicit_stage) &&
        source_materialization_finish(ctx) && source_check_record_alignments(ctx) &&
        source_applied_fields_all(ctx) && source_class_carriers(ctx) && source_local_errors_finish(ctx) &&
        source_class_implicit_stages_check(ctx,first_implicit_stage,last_implicit_stage) &&
        source_parameter_names_finish(ctx) && source_typed_body_finish(ctx) && source_slots_finish(ctx) &&
        source_effect_prepare(ctx) && source_construction_ready(ctx) && source_semantic_prepare(ctx) && source_view_prepare(ctx)) {
        source_release_retired_arrays(ctx);
        if (!source_quiescent_storage(ctx)){xr_xir_typed_body_end(ctx->typed_body);return;}
        XrXirDeclarations declarations;
        XrXirModule built = source_module_view(ctx,&declarations);
        /* The refinement names its own place and leaves this one empty. */
        XrXirDiagnostic location={XR_XIR_OK,UINT32_MAX,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0};
        XrXirRootRefiner refiner=source_semantic_refiner(ctx);
        XrXirStatus status = xr_xir_compile_check_refined_v2(&ctx->compile, &built, &ctx->target, ctx->construction, &refiner, ctx->request, &ctx->semantic_prepare, &output->checked, &location);
#if XR_XIR_PARANOID
        for (uint32_t f=0;status==XR_XIR_OK && f<ctx->function_count;++f) {
            if (!ctx->bodies[f].initialization_regions) continue;
            location.function=f;
            status=xr_xir_compile_initialization_check(&ctx->compile, &built, f, ctx->bodies[f].initialization_regions, &location);
        }
#endif
        if (status == XR_XIR_OK) status = source_report_waits(ctx, &built, output->checked->checked_effects);
        if (status != XR_XIR_OK) {
            xr_xir_compile_artifact_free(output->checked); output->checked=NULL;
            source_check_failure(ctx, location, status);
        }
    }
    xr_xir_typed_body_end(ctx->typed_body);
}
