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
            if (ctx->slots[slot].module!=m || name->checked_library || !name->node || (!name->hidden &&
                source_form(ctx, name->node)!=AST_VAR_DECL && source_form(ctx, name->node)!=AST_CONST_DECL &&
                source_form(ctx, name->node)!=AST_DESTRUCTURE_DECL))
                return source_fail(ctx,name->node,XR_XIR_BAD_STRUCTURE,"source slot has no declaration facts");
            uint32_t exported=!name->hidden && source_is_exported(ctx, name->node);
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
static XrXirStatus source_local_json_parse(SourceContext *ctx, XrXirConstruction *owned) {
    XrXirJsonCodecSite site = ctx->json_parse;
    if (site.caller >= ctx->function_count || site.instruction != UINT32_MAX)
        return XR_XIR_BAD_STRUCTURE;
    const XrXirFunction *body = &ctx->functions[site.caller];
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        if (!(i % 64) && !source_request_poll(ctx, NULL)) return ctx->diagnostic.status;
        if (body->instructions[i].op != XR_XIR_INVOKE_JSON_PARSE) continue;
        if (site.instruction != UINT32_MAX) return XR_XIR_BAD_STRUCTURE;
        site.instruction = i;
    }
    if (site.instruction == UINT32_MAX) return XR_XIR_BAD_STRUCTURE;
    return xir_json_codec_site_attach(owned, site);
}

static XrXirStatus source_json_record_readers_attach(SourceContext *ctx, XrXirConstruction *owned) {
    if (!ctx->json_record_readers) return XR_XIR_OK;
    XrXirJsonRecordReader *rows = source_alloc(ctx, ctx->function_count, sizeof(*rows));
    if (!rows) return ctx->diagnostic.status;
    for (const SourceJsonRecordReader *reader = ctx->json_record_readers; reader; reader = reader->next) {
        if (!source_request_poll(ctx, NULL)) return ctx->diagnostic.status;
        if (reader->function >= ctx->function_count) return XR_XIR_BAD_STRUCTURE;
        XrXirJsonRecordReader *row = &rows[reader->function];
        if (row->result && (row->module != reader->module || row->result != reader->result)) return XR_XIR_BAD_STRUCTURE;
        *row = (XrXirJsonRecordReader){reader->module,reader->function,reader->result};
    }
    uint32_t count = 0;
    for (uint32_t i = 0; i < ctx->function_count; ++i) {
        if (!(i % 64) && !source_request_poll(ctx, NULL)) return ctx->diagnostic.status;
        if (rows[i].result) rows[count++] = rows[i];
    }
    XrXirStatus status = xir_json_record_readers_attach(owned, rows, count, ctx->request);
    source_release_private(rows);
    return status;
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
    if (status == XR_XIR_OK && ctx->has_json_parse) status = source_local_json_parse(ctx, owned);
    for (const SourceLibraryUnit *unit = ctx->library_units; status == XR_XIR_OK && unit; unit = unit->next) {
        if (!source_request_poll(ctx, NULL)) {
            xr_xir_compile_construction_free(owned);
            return false;
        }
        if (unit->has_json_parse) status = xir_json_codec_site_attach(owned, unit->json_parse);
    }
    if (status == XR_XIR_OK) status = source_json_record_readers_attach(ctx, owned);
    if (status == XR_XIR_OK) ctx->construction = owned;
    else xr_xir_compile_construction_free(owned);
    return status==XR_XIR_OK || source_fail(ctx,NULL,status,"source construction ownership failed");
}
#include "xxir_source_quiescent_storage.inc.c"

#include "xxir_source_binding_readers.inc.c"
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
    bool method=source_form(ctx, node)==AST_METHOD_DECL,requirement=source_form(ctx, node)==AST_INTERFACE_METHOD;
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
    for(int m=0;m<declaration.method_count;++m) {
        SourceNode *method=declaration.methods[m];
        if(!source_request_poll(ctx,method))return false;
        if(!method||source_form(ctx, method)!=AST_METHOD_DECL)
            return source_fail(ctx,method,XR_XIR_BAD_STRUCTURE,"nominal method declaration is malformed");
        const char *name=source_method_decl_form(ctx, method).is_constructor?"init":source_method_decl_form(ctx, method).name;
        if(!name||!*name)return source_fail(ctx,method,XR_XIR_BAD_STRUCTURE,"method name is missing");
        uint32_t item=0;
        XrHirItemKind kind=source_method_decl_form(ctx, method).is_constructor?XR_HIR_ITEM_PARAMETER_SCOPE:XR_HIR_ITEM_METHOD;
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
        if(!method||source_form(ctx, method)!=AST_INTERFACE_METHOD)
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
    bool closure=source_form(walk->ctx, node)==AST_FUNCTION_EXPR||(source_form(walk->ctx, node)==AST_FUNCTION_DECL&&walk->depth);
    if(closure) {
        uint32_t item=0;
        /* Scope markers are keyed by AST identity and never enter a name namespace. */
        XrHirItemSpec spec={"$closure",walk->module,parent,source_origin(walk->ctx, node),source_span(walk->ctx, node).line,source_span(walk->ctx, node).column,
            source_form(walk->ctx, node)==AST_FUNCTION_DECL?XR_HIR_ITEM_NAMED_FUNCTION_SCOPE:XR_HIR_ITEM_PARAMETER_SCOPE};
        if(!source_item_reserve(ctx,node,spec,&item)||
            !source_parameter_items(ctx,walk->module,node,item+1))return false;
        walk->parent=item+1;
    } else if(source_form(walk->ctx, node)==AST_METHOD_DECL) {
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
    if (decl.is_reexport_all || ctx->interactive || ctx->linkage_kind!=XR_XIR_PROGRAM)
        return source_fail(ctx,node,XR_XIR_UNSUPPORTED,"only named re-exports in a source program are admitted");
    if (!decl.from_path || !*decl.from_path || decl.reexport_count<=0 || !decl.reexport_members)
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
        const ReexportMember *member=&decl.reexport_members[i];
        const char *name=member->alias?member->alias:member->name;
        if (!member->name || !*member->name || !name || !*name)
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"missing re-export name");
        XrHirItemSpec item={name,ctx->module,0,source_origin(ctx, node),source_span(ctx, node).line,source_span(ctx, node).column,XR_HIR_ITEM_REEXPORT};
        if (!source_item_reserve(ctx,node,item,&entry->items[i])) return false;
    }
    return true;
}
static bool source_items_prepare(SourceContext *ctx) {
    if(ctx->items)return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"module items already prepared");
    if(!source_item_resource(ctx,NULL,xr_hir_items_new(ctx->compile.resources,&ctx->items)))return false;
    uint32_t previous_module=ctx->module;
    for(uint32_t m=0;m<(uint32_t)ctx->graph->spec_count;++m) {
        ctx->module=m;
        if(!source_request_poll(ctx,NULL))return false;
        const XrModuleSpec *spec=&ctx->graph->specs[m];
        const uint8_t zero[32]={0};const uint8_t *revision=memcmp(spec->source_content_fingerprint.bytes,zero,32)?spec->source_content_fingerprint.bytes:NULL;
        if(!source_item_resource(ctx,NULL,xr_hir_items_source(ctx->items,m,spec->source_path,
            spec->source_text,spec->source_length,revision)))return false;
        SourceNode *ast=source_module_root(ctx, m);if(!ast||source_form(ctx, ast)!=AST_PROGRAM)continue;
        for(int i=0;i<source_program_form(ctx, ast).count;++i) {
            SourceNode *node=source_program_form(ctx, ast).statements[i];const char *name=NULL;uint32_t parent=0;
            if(!source_request_poll(ctx,node))return false;
            switch(source_form(ctx, node)) {
            case AST_FUNCTION_DECL:name=source_function_decl_form(ctx, node).name;break;
            case AST_VAR_DECL:case AST_CONST_DECL:name=source_var_decl_form(ctx, node).name;break;
            case AST_STRUCT_DECL:name=source_class_decl_form(ctx, node).name;break;
            case AST_CLASS_DECL:name=source_class_decl_form(ctx, node).name;break;
            case AST_ENUM_DECL:name=source_enum_decl_form(ctx, node).name;break;
            case AST_INTERFACE_DECL:name=source_interface_decl_form(ctx, node).name;break;
            default:break;
            }
            if(name&&*name) {
                uint32_t item=0;
                XrHirItemSpec item_spec={name,m,0,source_origin(ctx, node),source_span(ctx, node).line,source_span(ctx, node).column,XR_HIR_ITEM_DECLARATION};
                if(!source_item_reserve(ctx,node,item_spec,&item))return false;
                parent=item+1;
                if(source_form(ctx, node)==AST_FUNCTION_DECL&&!source_parameter_items(ctx,m,node,item+1))return false;
                if((source_form(ctx, node)==AST_STRUCT_DECL||source_form(ctx, node)==AST_CLASS_DECL||source_form(ctx, node)==AST_ENUM_DECL)&&
                    !source_nominal_parameter_items(ctx,m,node,item+1))return false;
                if(source_form(ctx, node)==AST_INTERFACE_DECL&&!source_interface_parameter_items(ctx,m,node,item+1))return false;
            }
            if(source_form(ctx, node)==AST_DESTRUCTURE_DECL) {
                SourceDestructurePlan plan={0};
                if(!source_destructure_pattern(ctx,node,&plan))return false;
                for(uint32_t f=0;f<plan.count;++f) {
                    const SourceDestructure *field=plan.fields[f].pattern;
                    XrHirItemSpec item_spec={source_destructure_form(ctx, field).as.identifier.name,m,0,source_origin(ctx, node),source_destructure_form(ctx, field).line,source_destructure_form(ctx, field).column,XR_HIR_ITEM_DECLARATION};
                    if(!source_item_reserve(ctx,node,item_spec,NULL))return false;
                }
            }
            if(source_form(ctx, node)==AST_EXPORT_STMT && !source_reexport_items(ctx,node))return false;
            if(source_form(ctx, node)==AST_IMPORT_STMT) {
                SourceImportStmtForm import = source_import_stmt_form(ctx, node);
                XrNameSpan binding=source_import_binding_span(&import,0);
                XrHirItemSpec item_spec={import.alias,m,0,source_origin(ctx, node),binding.line,binding.column,XR_HIR_ITEM_DECLARATION};
                if(!source_item_reserve(ctx,node,item_spec,NULL))return false;
                for(int p=0;p<import.member_count;++p) {
                    const SourceImportMember *member=&import.members[p];
                    XrNameSpan span=member->alias?member->alias_span:member->name_span;
                    item_spec=(XrHirItemSpec){member->alias?member->alias:member->name,m,0,source_origin(ctx, node),span.line,span.column,XR_HIR_ITEM_DECLARATION};
                    if(!source_item_reserve(ctx,node,item_spec,NULL))return false;
                }
            }
            SourceParameterItems walk={ctx,m,parent,0};
            if(!source_closure_parameter_items(node,&walk))return false;
        }
    }
    ctx->module=previous_module;
    return !xr_hir_items_errors(ctx->items)||source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"duplicate declaration name");
}
/* Source maps numeric parameter ordinals while its own AST is alive. */
typedef struct SourceSuspendExplanation {
    SourceContext *source;
    const XrXirModule *module;
    size_t used;
    uint32_t parameter_source;
    bool truncated;
} SourceSuspendExplanation;

static const char *source_suspend_parameter_name(SourceContext *ctx, uint32_t function, uint32_t parameter) {
    if (function >= ctx->function_count) return NULL;
    const SourceFunction *body = &ctx->bodies[function];
    if (parameter < body->root_capture_count && body->root_capture_names)
        return body->root_capture_names[parameter];
    SourceNode *node = body->node;
    SourceParameter *const *parameters = NULL;
    uint32_t count = 0;
    if (node && (source_form(ctx, node) == AST_FUNCTION_DECL || source_form(ctx, node) == AST_FUNCTION_EXPR)) {
        parameters = source_function_decl_form(ctx, node).params;
        count = (uint32_t)source_function_decl_form(ctx, node).param_count;
    } else if (node && source_form(ctx, node) == AST_METHOD_DECL) {
        parameters = source_method_decl_form(ctx, node).params;
        count = (uint32_t)source_method_decl_form(ctx, node).param_count;
    }
    uint32_t physical = ctx->functions[function].parameter_count;
    if (count > physical || parameter < physical - count || parameter - (physical - count) >= count) return NULL;
    return source_parameter_form(ctx, parameters[parameter - (physical - count)]).name;
}

static XrXirStatus source_suspend_explain_step(void *context, const XirSuspendCauseStep *step) {
    SourceSuspendExplanation *walk = context;
    SourceContext *ctx = walk->source;
    if (step->function >= walk->module->function_count) return XR_XIR_BAD_STRUCTURE;
    const XrXirFunction *body = &walk->module->functions[step->function];
    char *message = ctx->diagnostic.message;
    size_t capacity = sizeof(ctx->diagnostic.message);
    if (walk->truncated) return XR_XIR_OK;
    char segment[512];
    /* The parameter transition has already named the literal's creator. */
    if (walk->parameter_source == step->function && !step->parameter_dependency && !step->terminal) {
        walk->parameter_source = UINT32_MAX;
        return XR_XIR_OK;
    }
    int written;
    if (step->parameter_dependency && step->callee < walk->module->function_count) {
        const XrXirFunction *callee = &walk->module->functions[step->callee];
        const char *name = source_suspend_parameter_name(ctx, step->callee, step->parameter);
        written = snprintf(segment, sizeof(segment), "%.*s via %.*s parameter `%s`%s",
            (int)body->name_length, body->name, (int)callee->name_length, callee->name,
            name ? name : "capture", step->terminal ? " (unqualified callable)" : " -> ");
        walk->parameter_source = step->function;
    } else {
        const char *tail = step->terminal ? (step->suspending ?
            " (suspending operation)" : " (unqualified callable)") : " -> ";
        written = snprintf(segment, sizeof(segment), "%.*s%s",
            (int)body->name_length, body->name, tail);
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

static XrXirStatus source_suspend_has_parameter(void *context, const XirSuspendCauseStep *step) {
    bool *present = context;
    *present |= step->parameter_dependency;
    return XR_XIR_OK;
}

/* Names a packed class field identity (declaring class << 12 | ordinal). */
static bool source_field_name(const XrXirModule *module, uint32_t field, XrXirLiteral *owner,
    XrXirLiteral *name) {
    const XrXirNominalTable *table = module->types ? module->types->nominals : NULL;
    uint32_t declaration = field >> 12, ordinal = field & 0xfffu;
    if (!table || declaration >= table->count) return false;
    if (table->declarations) {
        const XrXirNominalDeclaration *d = &table->declarations[declaration];
        if (ordinal >= d->field_count || !d->fields) return false;
        *owner = d->name;
        *name = d->fields[ordinal].name;
        return true;
    }
    const XrXirNominalIdentity *d = table->identities ? &table->identities[declaration] : NULL;
    if (!d || ordinal >= d->field_count || !d->fields) return false;
    *owner = d->name;
    *name = d->fields[ordinal].name;
    return true;
}

static void source_field_borrow_explain(SourceContext *ctx, const XrXirModule *module,
    const XrXirEffects *effects, const XrXirDiagnostic *location) {
    XirModuleBorrowConflict conflict = {0};
    XrXirStatus status = xir_effects_module_borrow_site(&ctx->compile, effects, module,
        location->function, location->instruction, &conflict);
    if (status != XR_XIR_OK || conflict.field == UINT32_MAX) {
        source_fail(ctx, NULL, status != XR_XIR_OK ? status : XR_XIR_BAD_STRUCTURE,
            "invalid class field access cause");
        return;
    }
    XrXirLiteral owner = {0}, field = {0};
    char subject[160];
    if (source_field_name(module, conflict.field, &owner, &field))
        status = source_format(ctx, subject, sizeof(subject), "class field `%.*s.%.*s`",
            (int)owner.length, (const char *)owner.bytes, (int)field.length, (const char *)field.bytes) == XR_DIAG_OK ?
            XR_XIR_OK : XR_XIR_BUDGET;
    else
        status = source_format(ctx, subject, sizeof(subject), "a class field") == XR_DIAG_OK ? XR_XIR_OK : XR_XIR_BUDGET;
    const XrXirFunction *callee = conflict.callee < module->function_count ? &module->functions[conflict.callee] : NULL;
    const XrXirFunction *access = conflict.access_function < module->function_count ?
        &module->functions[conflict.access_function] : callee;
    const char *name = callee ? callee->name : "indirect callable";
    uint32_t length = callee ? callee->name_length : (uint32_t)strlen(name);
    char message[512];
    if (status == XR_XIR_OK && conflict.unknown)
        status = source_format(ctx, message, sizeof(message),
            "ref of %s is lent to `%.*s`, which may run unknown code that reaches it; "
            "the run-time identity check this needs is not supported yet",
            subject, (int)length, name) == XR_DIAG_OK ? XR_XIR_UNSUPPORTED : XR_XIR_BUDGET;
    else if (status == XR_XIR_OK)
        status = source_format(ctx, message, sizeof(message),
            "ref of %s may be reached through another path by `%.*s` via `%.*s` while it is lent; "
            "the run-time identity check this needs is not supported yet",
            subject, (int)length, name, access ? (int)access->name_length : (int)length,
            access ? access->name : name) == XR_DIAG_OK ? XR_XIR_UNSUPPORTED : XR_XIR_BUDGET;
    uint32_t f = location->function;
    ctx->module = ctx->bodies[f].module;
    source_fail(ctx, ctx->bodies[f].node, status, status == XR_XIR_UNSUPPORTED ? message : "class field access diagnostic exhausted");
    if (location->instruction < ctx->functions[f].instruction_count && ctx->bodies[f].debug_points) {
        XrXirSourceRange range = ctx->bodies[f].debug_points[location->instruction].range;
        if (range.line > 0) {
            ctx->diagnostic.module = range.module;
            ctx->diagnostic.line = range.line;
            ctx->diagnostic.column = range.column;
        }
    }
}

/* Names the calls from an unpinned GO target down to the pinned function
 * that needs a thread of its own, so the reader sees which call to move. */
static void source_pinned_explain(SourceContext *ctx, const XrXirModule *module,
    const XrXirEffects *effects, const XrXirDiagnostic *location) {
    const XrXirFunction *site = &module->functions[location->function];
    if (location->instruction >= site->instruction_count) return;
    uint64_t target = (uint64_t)site->instructions[location->instruction].immediate;
    if (target >= module->function_count) return;
    XrXirRootCauseTrace *trace = NULL;
    if (xr_xir_compile_root_cause_trace_copy(&ctx->compile, effects, (uint32_t)target, &trace) != XR_XIR_OK) return;
    uint32_t count = 0;
    const XrXirRootCauseStep *steps = xr_xir_root_cause_trace_steps(trace, XR_XIR_ROOT_CHAIN_PINNED, &count);
    char message[512];
    size_t used = 0;
    bool fits = steps && count &&
        source_format(ctx, message, sizeof(message), "GO target needs a pinned thread: ") == XR_DIAG_OK;
    if (fits) used = strlen(message);
    uint32_t previous = UINT32_MAX;
    for (uint32_t s = 0; fits && s < count; ++s) {
        uint32_t f = steps[s].function;
        if (f == previous) continue;
        if (f >= module->function_count) { fits = false; break; }
        const XrXirFunction *step = &module->functions[f];
        fits = source_format(ctx, message + used, sizeof(message) - used, "%s`%.*s`",
            previous == UINT32_MAX ? "" : " -> ", (int)step->name_length, step->name) == XR_DIAG_OK;
        if (fits) used += strlen(message + used);
        previous = f;
    }
    bool native = fits && steps[count - 1].cause == XR_XIR_ROOT_CAUSE_NATIVE;
    if (fits)
        fits = source_format(ctx, message + used, sizeof(message) - used, native ?
            " is a pinned foreign function; start the task with go(pinned)" :
            " calls a pinned callable; start the task with go(pinned)") == XR_DIAG_OK;
    xr_xir_compile_root_cause_trace_free(trace);
    if (!fits) return;
    ctx->module = ctx->bodies[location->function].module;
    source_fail(ctx, ctx->bodies[location->function].node, XR_XIR_BAD_TYPE, message);
}

/* Diagnostic text is copied before the immutable numeric owner is released. */
static void source_effect_explain(void *context, const XrXirModule *module,
    const XrXirEffects *effects, const XrXirDiagnostic *location) {
    SourceContext *ctx = context;
    if (ctx->diagnostic.status == XR_XIR_OK && location->reason == XR_XIR_DIAGNOSTIC_GO_PINNED_REQUIRED &&
        location->function < module->function_count) {
        source_pinned_explain(ctx, module, effects, location);
        return;
    }
    if (ctx->diagnostic.status == XR_XIR_OK && location->reason == XR_XIR_DIAGNOSTIC_FIELD_BORROW &&
        location->function < module->function_count) {
        source_field_borrow_explain(ctx, module, effects, location);
        return;
    }
    if (ctx->diagnostic.status == XR_XIR_OK &&
        (location->reason == XR_XIR_DIAGNOSTIC_MODULE_BORROW_ACCESS ||
            location->reason == XR_XIR_DIAGNOSTIC_MODULE_BORROW_UNKNOWN) &&
        location->function < module->function_count) {
        XirModuleBorrowConflict conflict = {0};
        XrXirStatus status = xir_effects_module_borrow_site(&ctx->compile, effects, module,
            location->function, location->instruction, &conflict);
        if (status == XR_XIR_OK && conflict.unknown_owner) {
            uint32_t f = location->function;
            ctx->module = ctx->bodies[f].module;
            source_fail(ctx, ctx->bodies[f].node, XR_XIR_BAD_TYPE,
                conflict.view == 1 ? "E0382: unresolved view owner cannot be proven disjoint from callee module write" :
                    "E0382: unresolved view owner cannot be proven disjoint from callee module access");
            if (location->instruction < ctx->functions[f].instruction_count && ctx->bodies[f].debug_points) {
                XrXirSourceRange range = ctx->bodies[f].debug_points[location->instruction].range;
                if (range.line > 0) {
                    ctx->diagnostic.module = range.module;
                    ctx->diagnostic.line = range.line;
                    ctx->diagnostic.column = range.column;
                }
            }
            return;
        }
        if (status != XR_XIR_OK || conflict.slot >= ctx->slot_count) {
            source_fail(ctx, NULL, status != XR_XIR_OK ? status : XR_XIR_BAD_STRUCTURE,
                "invalid module binding access cause");
            return;
        }
        const XrXirSlotFact *slot = &ctx->slot_facts[conflict.slot];
        char message[512];
        const XrXirFunction *callee = conflict.callee < module->function_count ?
            &module->functions[conflict.callee] : NULL;
        const XrXirFunction *access = conflict.access_function < module->function_count ?
            &module->functions[conflict.access_function] : callee;
        const char *name = callee ? callee->name : "indirect callable";
        uint32_t length = callee ? callee->name_length : (uint32_t)strlen(name);
        const char *loan = conflict.view == 1 ? "Slice" : conflict.view == 2 ? "MutSlice" : "ref";
        const char *kind = conflict.view == 1 ? "write" : "access";
        if (conflict.unknown)
            status = source_format(ctx, message, sizeof(message),
                "E0382: %s of module binding `%.*s` conflicts with unknown module %s by `%.*s`",
                loan, (int)slot->name_length, slot->name, kind, (int)length, name) == XR_DIAG_OK ?
                XR_XIR_BAD_TYPE : XR_XIR_BUDGET;
        else
            status = source_format(ctx, message, sizeof(message),
                "E0382: %s of module binding `%.*s` conflicts with %s by `%.*s` via `%.*s`",
                loan, (int)slot->name_length, slot->name, kind, (int)length, name,
                access ? (int)access->name_length : (int)length, access ? access->name : name) == XR_DIAG_OK ?
                    XR_XIR_BAD_TYPE : XR_XIR_BUDGET;
        uint32_t f = location->function;
        ctx->module = ctx->bodies[f].module;
        source_fail(ctx, ctx->bodies[f].node, status, status == XR_XIR_BAD_TYPE ? message : "module access diagnostic exhausted");
        if (location->instruction < ctx->functions[f].instruction_count && ctx->bodies[f].debug_points) {
            XrXirSourceRange range = ctx->bodies[f].debug_points[location->instruction].range;
            if (range.line > 0) {
                ctx->diagnostic.module = range.module;
                ctx->diagnostic.line = range.line;
                ctx->diagnostic.column = range.column;
            }
        }
        return;
    }
    bool cleanup = location->reason == XR_XIR_DIAGNOSTIC_CLEANUP_SUSPEND;
    if (ctx->diagnostic.status != XR_XIR_OK ||
        (location->reason != XR_XIR_DIAGNOSTIC_NO_SUSPEND && !cleanup) ||
        location->function >= module->function_count) return;
    uint32_t function = location->function, instruction = cleanup ? location->related - 1 : UINT32_MAX;
    if (cleanup) {
        bool parameter = false;
        XrXirStatus status = xir_effects_suspend_trace(effects, function, instruction, source_suspend_has_parameter, &parameter, ctx->request);
        if (status != XR_XIR_OK || !parameter) return;
    }
    ctx->module = ctx->bodies[function].module;
    source_fail(ctx, ctx->bodies[function].node, location->status, cleanup ?
        "E0392: defer may suspend or create a task. Reason " :
        "declared no_suspend function may suspend or call an unqualified callable. Reason ");
    uint32_t entered = cleanup ? location->instruction : location->related - 1;
    if (entered != UINT32_MAX && ctx->bodies[function].debug_points) {
        XrXirSourceRange range = ctx->bodies[function].debug_points[entered].range;
        if (range.line > 0) {
            ctx->diagnostic.module = range.module;
            ctx->diagnostic.line = range.line;
            ctx->diagnostic.column = range.column;
        }
    }
    SourceSuspendExplanation walk = {ctx, module, strlen(ctx->diagnostic.message), UINT32_MAX, false};
    XrXirStatus status = xir_effects_suspend_trace(effects, function, instruction, source_suspend_explain_step, &walk, ctx->request);
    if (status != XR_XIR_OK) {
        ctx->diagnostic.status = status;
        memcpy(ctx->diagnostic.message, "invalid numeric suspension cause", sizeof("invalid numeric suspension cause"));
    }
}

#include "xxir_source_escape.inc.c"
/* The source name of the variable a CELL_TAKE moves, from the lexical
 * bindings visible at that instruction; NULL when none names its Cell. */
static const char *source_moved_name(SourceContext *ctx, uint32_t function, uint32_t instruction) {
    const SourceFunction *body = &ctx->bodies[function];
    const XrXirInstruction *op = &ctx->functions[function].instructions[instruction];
    if (op->op != XR_XIR_CELL_TAKE || !body->debug_points) return NULL;
    uint32_t binding = body->debug_points[instruction].environment;
    for (uint32_t depth = 0; binding && binding <= body->debug_binding_count && depth < body->debug_binding_count; ++depth) {
        const XrXirSourceDebugBinding *entry = &body->debug_bindings[binding - 1];
        if (entry->value == op->args[0] && entry->declaration && entry->declaration <= ctx->query.declaration_count)
            return ctx->query.declarations[entry->declaration - 1].name;
        binding = entry->parent;
    }
    return NULL;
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
        (line > 0 ? source_format(ctx, buffer, size,
            "E0382: cannot move %s: a live closure capture still uses it at line %d", subject, line) :
         source_format(ctx, buffer, size, "E0382: cannot move %s: a live closure capture still uses it", subject));
    return status == XR_DIAG_OK ? buffer : NULL;
}

static void source_check_failure(SourceContext *ctx, XrXirDiagnostic location, XrXirStatus status) {
    if (source_type_check_failure(ctx, location, status)) return;
    char message[128] = {0}, related[192] = {0};
    const char *moved = location.reason == XR_XIR_DIAGNOSTIC_USE_AFTER_MOVE ||
        location.reason == XR_XIR_DIAGNOSTIC_MOVE_CAPTURED ?
        source_move_cause(ctx, location, related, sizeof(related)) : NULL;
    /* A whole-missing set of coordinates told a reader nothing, so name it
     * plainly and keep the status, which still identifies the check family. */
    bool located = location.function != UINT32_MAX || location.instruction != UINT32_MAX ||
        location.block != UINT32_MAX;
    if (status != XR_XIR_BUDGET && status != XR_XIR_OUT_OF_MEMORY &&
        (located ? source_format(ctx, message, sizeof(message),
            "constructed XIR failed checking at function %u block %u instruction %u (status %u)",
            location.function, location.block, location.instruction, (uint32_t) status) :
            source_format(ctx, message, sizeof(message),
                "constructed XIR failed checking without a recorded position (status %u)",
                (uint32_t) status)) != XR_DIAG_OK)
        status = XR_XIR_BUDGET;
    SourceNode *site = NULL;
    if (location.function < ctx->function_count) {
        site = ctx->bodies[location.function].node;
        ctx->module = ctx->bodies[location.function].module;
    }
    const char *cause = location.reason == XR_XIR_DIAGNOSTIC_GO_ROOT_REQUIRED ?
        "GO target requires the current instance root execution" :
        location.reason == XR_XIR_DIAGNOSTIC_GO_ROOT_UNRESOLVED ?
        "GO target lacks proof for worker execution" :
        location.reason == XR_XIR_DIAGNOSTIC_GO_PINNED_REQUIRED ?
        "GO target needs a pinned thread; start the task with go(pinned)" :
        location.reason == XR_XIR_DIAGNOSTIC_THREAD_SUSPEND ?
        "sys.Thread.spawn body may suspend; a thread runs its body to the end without suspending" :
        location.reason == XR_XIR_DIAGNOSTIC_PARALLEL_DIRECT ?
        "a parallel batch requires a direct call so its callback can be checked" :
        location.reason == XR_XIR_DIAGNOSTIC_PARALLEL_CALLBACK ?
        "a parallel batch requires a known callback declaration" :
        location.reason == XR_XIR_DIAGNOSTIC_PARALLEL_EFFECT ?
        "parallel callback must run on an ordinary worker without suspending, throwing or creating tasks" :
        location.reason == XR_XIR_DIAGNOSTIC_PARALLEL_CAPTURE ?
        "parallel callback captures must be immutable and Sendable" :
        location.reason == XR_XIR_DIAGNOSTIC_CALLABLE_CAPTURE ?
        "sendable function captures must be immutable and Sendable" :
        location.reason == XR_XIR_DIAGNOSTIC_PARALLEL_COMBINE ?
        "parallel.reduce combine requires a side-effect-free scalar function" :
        location.reason == XR_XIR_DIAGNOSTIC_CALLABLE_ROOT_BOUND ?
        "function body's root execution effect exceeds its declared callable bound" :
        location.reason == XR_XIR_DIAGNOSTIC_NO_SUSPEND_DISPATCH ?
        "dispatch may cross a package and requires a nosuspend method declaration" :
        location.reason == XR_XIR_DIAGNOSTIC_NO_SUSPEND ?
        "declared no_suspend function may suspend or call an unqualified callable" :
        location.reason == XR_XIR_DIAGNOSTIC_CLEANUP_SUSPEND ?
        "E0392: defer may suspend or create a task" :
        location.reason == XR_XIR_DIAGNOSTIC_USE_AFTER_MOVE && moved ? moved :
        location.reason == XR_XIR_DIAGNOSTIC_USE_AFTER_MOVE ?
        "E0396: value used after move, on at least one path" :
        location.reason == XR_XIR_DIAGNOSTIC_MOVE_TWICE ?
        "E0396: one call moves the same value twice" :
        location.reason == XR_XIR_DIAGNOSTIC_MOVE_CAPTURED && moved ? moved :
        location.reason == XR_XIR_DIAGNOSTIC_MOVE_CAPTURED ?
        "E0382: cannot move this variable: a live closure capture still uses it" :
        location.reason == XR_XIR_DIAGNOSTIC_UNINITIALIZED_READ ?
        "read requires storage initialized on every incoming path" :
        location.reason == XR_XIR_DIAGNOSTIC_READONLY_WRITE ?
        "write may overwrite already initialized const storage" :
        location.reason == XR_XIR_DIAGNOSTIC_TASK_SENDABLE ?
        "Task arguments and captures must satisfy Sendable" :
        location.reason == XR_XIR_DIAGNOSTIC_TASK_CELL_CAPTURE ?
        "Cell captures cannot cross a Task boundary" :
        location.reason == XR_XIR_DIAGNOSTIC_MODULE_BORROW_ACCESS ?
        "E0382: ref of module binding conflicts with callee module access" :
        location.reason == XR_XIR_DIAGNOSTIC_MODULE_BORROW_UNKNOWN ?
        "E0382: ref of module binding conflicts with an unknown callee" :
        location.reason == XR_XIR_DIAGNOSTIC_SHARED_LOAN_SUSPEND ?
        "borrow of shared storage may not cross a call or await that can suspend" :
        location.reason == XR_XIR_DIAGNOSTIC_VIEW_UNAVAILABLE ?
        "use of a mutable view requires a live exclusive loan on every incoming path" :
        location.reason == XR_XIR_DIAGNOSTIC_VIEW_BOUNDARY ?
        "this view type is not supported here yet: parameters, results and local views accept only "
        "Slice<i64>, Slice<u8>, Ptr<u8> and MutPtr<u8>, and local views also MutSlice<i64> and MutSlice<u8>" :
        location.reason == XR_XIR_DIAGNOSTIC_CAPTURED_ARRAY_VIEW ?
        "borrowing captured Array storage is not implemented yet" :
        location.reason == XR_XIR_DIAGNOSTIC_CAPTURED_ARRAY_TRANSPORT ?
        "callable transport of captured Array storage is not implemented yet" :
        location.reason == XR_XIR_DIAGNOSTIC_FIELD_BORROW ?
        "ref of a class field may be reached through another path while it is lent; "
        "the run-time identity check this needs is not supported yet" : message;
    source_fail(ctx, site, status, cause);
    bool task_transfer=location.reason==XR_XIR_DIAGNOSTIC_TASK_SENDABLE ||
        location.reason==XR_XIR_DIAGNOSTIC_TASK_CELL_CAPTURE;
    bool callable_location = location.reason == XR_XIR_DIAGNOSTIC_GO_ROOT_REQUIRED ||
        location.reason == XR_XIR_DIAGNOSTIC_GO_ROOT_UNRESOLVED ||
        location.reason == XR_XIR_DIAGNOSTIC_GO_PINNED_REQUIRED ||
        location.reason == XR_XIR_DIAGNOSTIC_THREAD_SUSPEND ||
        location.reason == XR_XIR_DIAGNOSTIC_PARALLEL_DIRECT ||
        location.reason == XR_XIR_DIAGNOSTIC_PARALLEL_CALLBACK ||
        location.reason == XR_XIR_DIAGNOSTIC_PARALLEL_EFFECT ||
        location.reason == XR_XIR_DIAGNOSTIC_PARALLEL_CAPTURE ||
        location.reason == XR_XIR_DIAGNOSTIC_PARALLEL_COMBINE ||
        location.reason == XR_XIR_DIAGNOSTIC_CALLABLE_CAPTURE ||
        location.reason == XR_XIR_DIAGNOSTIC_CALLABLE_ROOT_BOUND ||
        location.reason == XR_XIR_DIAGNOSTIC_SHARED_LOAN_SUSPEND ||
        location.reason == XR_XIR_DIAGNOSTIC_NO_SUSPEND_DISPATCH ||
        location.reason == XR_XIR_DIAGNOSTIC_CLEANUP_SUSPEND;
    bool view_location=location.reason==XR_XIR_DIAGNOSTIC_VIEW_UNAVAILABLE ||
        location.reason==XR_XIR_DIAGNOSTIC_USE_AFTER_MOVE || location.reason==XR_XIR_DIAGNOSTIC_MOVE_TWICE ||
        location.reason==XR_XIR_DIAGNOSTIC_MOVE_CAPTURED;
    if ((task_transfer || callable_location || view_location) &&
        location.function<ctx->function_count &&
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
    return (XrXirRootRefiner){.context=ctx,.update=source_root_refine,.explain=source_effect_explain,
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
    if (ctx->diagnostic.status==XR_XIR_OK) source_check_failure(ctx,location,status);
    return false;
}

static bool source_typed_body_finish(SourceContext *ctx) {
    XrXirStatus status=xr_xir_typed_body_finish(ctx->typed_body,ctx->request);
    if (status!=XR_XIR_OK) return source_fail(ctx,NULL,status,"typed body has an unconsumed or unprojected use");
    /* View normalization can replace the global query list. No temporary
     * reference to a region-local identity may cross that handoff. */
    if (ctx->pending_root_queries) {
        for (uint32_t f=0;f<ctx->pending_root_capacity;++f) {
            if (!(f%64) && !source_request_poll(ctx,NULL)) return false;
            if (ctx->pending_root_queries[f])
                return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"unsealed source query function");
        }
        source_release_private(ctx->pending_root_queries);
        ctx->pending_root_queries=NULL;
        ctx->pending_root_capacity=0;
    }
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
        uint32_t parent=ctx->nominals.declarations[d].parent;
        if(!parent)continue;
        SourceName *child=ctx->nominal_sources[d],*base=ctx->nominal_sources[parent-1];
        if(child->checked_library)continue;
        if(!source_request_poll(ctx,child->node))return false;
        XrXirTypedNominalDefaults own=source_hir_nominal_defaults(ctx,d);
        if(ctx->diagnostic.status!=XR_XIR_OK)return false;
        if(!own.constructor)
            return source_fail(ctx,child->node,XR_XIR_BAD_TYPE,"derived class has no available constructor");
        if(own.implicit_initializer && !source_class_stage_layout(ctx,child->node))
            return source_fail(ctx,child->node,XR_XIR_UNSUPPORTED,"derived initializer requires a supported public field transaction");
        if(!own.implicit_initializer && !ctx->bodies[own.constructor].constructor_stage)continue;
        bool implicit_base=false;
        if(!base->checked_library && !(needed && needed[parent-1])) {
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
    for(uint32_t f=begin;f<end;++f) {
        if(!source_request_poll(ctx,ctx->bodies[f].node))return false;
        if(ctx->functions[f].error_type!=XR_XIR_NEVER)
            return source_fail(ctx,ctx->bodies[f].node,XR_XIR_UNSUPPORTED,
                "implicit class field transaction requires non-throwing initialization");
    }
    return true;
}
static void source_construct(SourceContext *ctx, XrXirSourceResult *output) {
    if(!source_hir_body_begin(ctx))return;
    ctx->query_ready = true;
    ctx->declarations_building = true;
    bool declarations_ready = source_query_modules(ctx) && source_items_prepare(ctx) && collect_declarations(ctx);
    ctx->declarations_building = false;
    uint32_t first_implicit_stage,last_implicit_stage;
    if (declarations_ready && (!ctx->core_factory || source_core_contract(ctx)) &&
        source_implementations_bind(ctx) && source_generator_named_factories(ctx) &&
        source_class_implicit_stages(ctx,&first_implicit_stage,&last_implicit_stage) && build_bodies(ctx) &&
        source_class_implicit_stages_prepare(ctx,first_implicit_stage,last_implicit_stage) &&
        source_prepare_generic_record_readers(ctx) &&
        source_binding_readers(ctx) && source_history_graph_commit(ctx) &&
        source_instance_literals_finish(ctx) && source_materialization_finish(ctx) && source_check_record_alignments(ctx) &&
        source_class_carriers(ctx) && source_local_errors_finish(ctx) &&
        source_class_implicit_stages_check(ctx,first_implicit_stage,last_implicit_stage) &&
        source_parameter_names_finish(ctx) && source_typed_body_finish(ctx) && source_effect_prepare(ctx) && source_construction_ready(ctx) && source_semantic_prepare(ctx) && source_view_prepare(ctx) && source_borrow_calls(ctx)) {
        source_release_retired_arrays(ctx);
        if (!source_quiescent_storage(ctx)){xr_xir_typed_body_end(ctx->typed_body);return;}
        XrXirDeclarations declarations;
        XrXirModule built = source_module_view(ctx,&declarations);
        XrXirDiagnostic location = {0};
        XrXirRootRefiner refiner=source_semantic_refiner(ctx);
        XrXirStatus status = xr_xir_compile_check_refined_v2(&ctx->compile, &built, &ctx->target, ctx->construction, &refiner, ctx->request, &ctx->semantic_prepare, &output->checked, &location);
#if XR_XIR_PARANOID
        for (uint32_t f=0;status==XR_XIR_OK && f<ctx->function_count;++f) {
            if (!ctx->bodies[f].initialization_regions) continue;
            location.function=f;
            status=xr_xir_compile_initialization_check(&ctx->compile, &built, f, ctx->bodies[f].initialization_regions, &location);
        }
#endif
        if (status != XR_XIR_OK) {
            xr_xir_compile_artifact_free(output->checked); output->checked=NULL;
            source_check_failure(ctx, location, status);
        }
    }
    xr_xir_typed_body_end(ctx->typed_body);
}
