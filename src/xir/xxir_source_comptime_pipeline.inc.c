/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_comptime_pipeline.inc.c - Checked thunk execution and fresh Source receiving
 *
 * KEY CONCEPT:
 *   Both actual Source constructions use the original finite ledger. Only the
 *   final independent Built checking and query publication become output.
 */
/* The literal that the compiler wrote this module for, whose value the module
 * exports. Moves the context to the module of the literal. */
static SourceNode *source_literal_place(SourceContext *ctx) {
    const XrHirTreeView *view=&ctx->tree->view;
    if (!ctx->graph->specs[ctx->module].host) return NULL;
    for (uint32_t m=0;m<view->module_count;++m) {
        const XrHirModule *module=&view->modules[m];
        for (uint32_t i=0;i<module->node_count;++i) {
            const XrHirNode *node=&view->nodes[module->first_node-1+i];
            if (node->kind!=XR_HIR_NODE_REGEX) continue;
            const XrHirDefId made=view->literals[node->data-1].made;
            if (!made || view->definitions[made-1].module!=ctx->module) continue;
            ctx->module=m;return (SourceNode *)node;
        }
    }
    return NULL;
}
/* Where a byte of the pattern stands in the file. A literal over several lines
 * leaves out what the lines have in front, and the rest of a line is as written. */
static void source_literal_position(SourceContext *ctx,const SourceNode *literal,size_t offset,int *line,int *column) {
    const XrModuleSpec *spec=&ctx->graph->specs[ctx->module];
    const char *pattern=source_tree_text(ctx,ctx->tree->view.literals[literal->row.data-1].text);
    const SourceSpan at=source_span(ctx,literal);
    *line=at.line;*column=at.column;
    if (!spec->source_text || !pattern || offset>strlen(pattern)) return;
    const char *text=spec->source_text,*end=text+spec->source_length;
    for (int n=1;n<at.line && text;++n) {text=memchr(text,'\n',(size_t)(end-text));if (text) ++text;}
    if (!text || end-text<at.column+2) return;
    const char *open=text+at.column+1,*body=open;
    while (body<end && *body=='"') ++body;
    if (body==end || (*body!='\n' && *body!='\r')) {*column+=(int)(2+(body-open)+(ptrdiff_t)offset);return;}
    const char *begin=pattern;
    for (const char *p=pattern;p<pattern+offset;++p) if (*p=='\n') {begin=p+1;++*line;}
    text=body;
    for (int n=at.line;n<=*line && text;++n) {text=memchr(text,'\n',(size_t)(end-text));if (text) ++text;}
    ++*line;
    const char *stop=text?memchr(text,'\n',(size_t)(end-text)):NULL;
    if (!stop) return;
    if (stop>text && stop[-1]=='\r') --stop;
    const ptrdiff_t kept=(ptrdiff_t)strcspn(begin,"\n");
    *column=(int)(stop-text>kept?stop-text-kept:0)+(int)(pattern+offset-begin)+1;
}
/* A text that starts with a section sign tells why the literal is not valid. */
static bool source_literal_refused(SourceContext *ctx,const XrXirValue *value) {
    const char *text;size_t length;
    if (!xr_xir_string_view(value,&text,&length) || length<3 || memcmp(text,"\xc2\xa7",2)) return false;
    SourceNode *literal=source_literal_place(ctx);
    if (!literal) return false;
    size_t offset=0,at=2;int line,column;
    for (;at<length && text[at]!=':';++at) offset=offset*10+(size_t)(text[at]-'0');
    source_literal_position(ctx,literal,offset,&line,&column);
    char message[sizeof(ctx->diagnostic.message)];
    snprintf(message,sizeof(message),"this regular expression is not valid: %.*s",(int)(length-at-1),text+at+1);
    source_fail_at(ctx,line,column,XR_XIR_BAD_TYPE,message);
    return true;
}
static bool source_comptime_failure(SourceContext *ctx,SourceNode *node,XrXirCtfeStatus status) {
    SourceNode *literal=source_literal_place(ctx);
    if (literal && status==XR_XIR_CTFE_STEP_LIMIT)
        return source_fail(ctx,literal,XR_XIR_BUDGET,"this regular expression takes too long to compile");
    XrXirStatus mapped=status==XR_XIR_CTFE_OUT_OF_MEMORY?XR_XIR_OUT_OF_MEMORY:
        status==XR_XIR_CTFE_MEMORY_LIMIT?XR_XIR_MEMORY_LIMIT:
        status==XR_XIR_CTFE_OVERFLOW?XR_XIR_OVERFLOW:
        status==XR_XIR_CTFE_CANCELLED?XR_XIR_CANCELLED:
        status==XR_XIR_CTFE_DEADLINE?XR_XIR_DEADLINE:
        status==XR_XIR_CTFE_CLOCK_FAILURE?XR_XIR_CLOCK_FAILURE:
        status==XR_XIR_CTFE_COMPLEXITY_LIMIT || status==XR_XIR_CTFE_STEP_LIMIT || status==XR_XIR_CTFE_DEPTH_LIMIT ||
        status==XR_XIR_CTFE_FRAME_LIMIT || status==XR_XIR_CTFE_OUTPUT_LIMIT?XR_XIR_BUDGET:
        status==XR_XIR_CTFE_BAD_ARTIFACT || status==XR_XIR_CTFE_IDENTITY?XR_XIR_BAD_STRUCTURE:XR_XIR_BAD_TYPE;
    const char *message=status==XR_XIR_CTFE_STEP_LIMIT?"comptime step limit exceeded":
        status==XR_XIR_CTFE_OUTPUT_LIMIT?"comptime logical output limit exceeded":
        status==XR_XIR_CTFE_PROFILE?"comptime target profile is unsupported":
        status==XR_XIR_CTFE_DEPTH_LIMIT?"comptime call depth exceeded":
        status==XR_XIR_CTFE_FRAME_LIMIT?"comptime whole-stack frame limit exceeded":
        status==XR_XIR_CTFE_OUT_OF_MEMORY?"comptime allocation failed":
        status==XR_XIR_CTFE_COMPLEXITY_LIMIT?"comptime local complexity limit exceeded":
        status==XR_XIR_CTFE_MEMORY_LIMIT?"comptime held-memory limit exceeded":
        status==XR_XIR_CTFE_OVERFLOW?"comptime storage size overflow":
        status==XR_XIR_CTFE_CANCELLED?"comptime compilation cancelled":
        status==XR_XIR_CTFE_DEADLINE?"comptime compilation deadline exceeded":
        status==XR_XIR_CTFE_CLOCK_FAILURE?"comptime deadline clock failed":
        status==XR_XIR_CTFE_DIVIDE_BY_ZERO?"comptime division by zero":
        status==XR_XIR_CTFE_NUMERIC_RANGE?"a compile-time value is out of the range of its type":
        status==XR_XIR_CTFE_NULL_UNWRAP?"comptime null unwrap":
        status==XR_XIR_CTFE_BOUNDS?"comptime index out of bounds":
        status==XR_XIR_CTFE_UNCAUGHT_ERROR?"comptime uncaught error":
        status==XR_XIR_CTFE_ASSERTION_FAILURE?"comptime assertion failed":
        status==XR_XIR_CTFE_TRY_ASSERT_FAILURE?"comptime forced try raised panic":
        status==XR_XIR_CTFE_MATCH_FAILURE?"comptime non-exhaustive match":
        status==XR_XIR_CTFE_BAD_ARTIFACT || status==XR_XIR_CTFE_IDENTITY || status==XR_XIR_CTFE_BAD_ARGUMENT?
            "internal compiler error: the program that `comptime` runs is not well formed":
        "`comptime` cannot run this: it only computes from values known while compiling";
    source_fail(ctx,node,mapped,message);
    if (status==XR_XIR_CTFE_MATCH_FAILURE) source_mistake_doubt(ctx);
    return false;
}
static bool source_comptime_helper(SourceContext *ctx,const XrXirArtifact *closed,
    const SourceComptimeSite *site,uint32_t *output) {
    const XrXirModule *module=xr_xir_compile_artifact_module(closed);
    const XrXirFunction *original=&ctx->functions[site->helper];uint32_t found=UINT32_MAX;
    const XrXirFunctionIdentity *identity=&ctx->identities[site->helper];
    for (uint32_t f=0;f<module->function_count;++f) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        const XrXirFunction *body=&module->functions[f];
        if (module->declarations->functions[f].module!=site->module || body->name_length!=original->name_length ||
            !source_span_same(ctx,site->syntax,body->name,original->name,body->name_length)) continue;
        if (found!=UINT32_MAX || body->parameter_count ||
            module->declarations->functions[f].nominal_owner!=identity->nominal_owner ||
            module->declarations->functions[f].method_kind!=identity->method_kind)
            return source_fail(ctx,site->syntax,XR_XIR_BAD_STRUCTURE,"comptime helper changed its actual identity or signature");
        if (!source_comptime_type_matches(ctx,site->syntax,module->types,body->result,original->result)) return false;
        found=f;
    }
    if (found==UINT32_MAX) return source_fail(ctx,site->syntax,XR_XIR_BAD_STRUCTURE,"comptime helper is absent after specialization");
    *output=found;return true;
}
static bool source_program_seal(SourceContext *ctx,const XrXirArtifact *source,XrXirArtifact **output);
static bool source_program_complete(SourceContext *ctx,const XrXirArtifact *source,XrXirArtifact **output);
static bool source_program_query_types(SourceContext *ctx,const XrXirArtifact *checked);
static bool source_comptime_evaluate_library(SourceContext *ctx,const XrXirArtifact *checked);
static bool source_comptime_store(SourceContext *ctx,const XrXirModule *module,
    SourceComptimeSite *site,uint32_t function,XrXirValue *value) {
    XrXirType result=module->functions[function].result;
    XrXirCtfeStatus shaped=xr_xir_compile_ctfe_type_admit(&ctx->compile,module->types,result);
    if (shaped!=XR_XIR_CTFE_OK) return source_comptime_failure(ctx,site->syntax,shaped);
    if (source_literal_refused(ctx,value)) return false;
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    const XrXirTypeNode *tuple=xr_xir_tuple_signature(module->types,result);
    site->result_arity=tuple?tuple->parameter_count:(xr_xir_type_is_nullable(module->types,result) ||
        xr_xir_type_is_array(module->types,result) || xr_xir_type_is_fixed_array(module->types,result) ||
        xr_xir_type_is_struct(module->types,result) ||
        xr_xir_type_is_enum(module->types,result))?1:0;
    if (!source_comptime_result_value(ctx,site->syntax,value,site->result_arity))
        return source_fail(ctx,site->syntax,ctx->diagnostic.status==XR_XIR_OK?XR_XIR_BAD_STRUCTURE:ctx->diagnostic.status,
            "comptime returned a noncanonical value");
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    /* Field selection during type checking must agree with the original
     * lexical helper in the completely checked program. */
    SourceEarlyInteger *fact = source_integer_fact(ctx, site->syntax);
    if (fact && (fact->result.type != (XrXirType)value->type || fact->result.value != value->payload))
        return source_fail(ctx, site->syntax, XR_XIR_BAD_TYPE, "static integer changed in its declaration context");
    site->value=*value;*value=(XrXirValue){0};return true;
}
/* Select helpers in the complete specialized module before admitting the
 * physical frames needed by the batch. Each root keeps its own execution limits. */
static bool source_comptime_batch(SourceContext *ctx,XrXirArtifact **closed,
    const XrXirTarget *target,uint32_t count) {
    XrXirStatus status=XR_XIR_OK;bool ok=false;
    XrXirArtifact *lowered=NULL;
    XirCtfeFrameScope scope={0};
    uint32_t *functions=xir_compile_calloc(&ctx->compile,count,sizeof(*functions),&status);
    SourceComptimeSite **sites=NULL;XrXirValue *values=NULL;uint64_t *steps=NULL;
    if (functions) sites=xir_compile_calloc(&ctx->compile,count,sizeof(*sites),&status);
    if (sites) values=xir_compile_calloc(&ctx->compile,count,sizeof(*values),&status);
    if (values) steps=xir_compile_calloc(&ctx->compile,count,sizeof(*steps),&status);
    if (!functions || !sites || !values || !steps) {
        source_fail(ctx,NULL,status,"comptime batch storage allocation failed");goto done;
    }
    uint32_t selected=0;
    for (SourceComptimeSite *site=ctx->comptime_sites;site;site=site->next) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
        if (ctx->generics[site->helper].parameter_count) continue;
        ctx->module=site->module;uint32_t function=UINT32_MAX;
        if (selected==count) { source_fail(ctx,site->syntax,XR_XIR_BAD_STRUCTURE,"comptime batch inventory grew");goto done; }
        if (!source_comptime_helper(ctx,*closed,site,&function) ||
            !((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
        steps[selected]=ctx->graph->specs[site->module].host?XR_XIR_CTFE_LITERAL_STEPS:XR_XIR_CTFE_MAX_STEPS;
        functions[selected]=function;sites[selected++]=site;
    }
    if (selected!=count) { source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"comptime batch inventory is incomplete");goto done; }
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
    ctx->module=sites[0]->module;
    scope=(XirCtfeFrameScope){.roots=functions,.count=count};
    status=xir_ctfe_lower_take(closed,target,&scope,ctx->request,&lowered,NULL);
    if (status!=XR_XIR_OK) {
        source_fail(ctx,sites[0]->syntax,status,"comptime thunk pipeline failed complete receiving");
        goto done;
    }
    XirCtfeBatchRequest request={.artifact=lowered,.functions=functions,.count=count,.target=*target,
        .limits={XR_XIR_CTFE_MAX_STEPS,XR_XIR_CTFE_MAX_FRAME_BYTES,XR_XIR_CTFE_MAX_OUTPUT_BYTES},
        .call_depth=XR_XIR_CTFE_MAX_CALL_DEPTH,.steps=steps};
    /* Lowering already owns the canonical Checked packet and its digest. */
    memcpy(request.checked_identity,lowered->checked_identity,sizeof(request.checked_identity));
    uint32_t failed=UINT32_MAX;
    XrXirCtfeStatus evaluated=xir_ctfe_scoped_batch_at(&request,&scope,ctx->request,values,&failed);
    if (evaluated!=XR_XIR_CTFE_OK) {
        if (failed!=UINT32_MAX && failed>=count) source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"comptime failure ordinal is outside its inventory");
        else {
            SourceComptimeSite *site=sites[failed==UINT32_MAX?0:failed];ctx->module=site->module;
            source_comptime_failure(ctx,site->syntax,evaluated);
        }
        goto done;
    }
    for (uint32_t i=0;i<count;++i) {
        ctx->module=sites[i]->module;
        if (!((ctx)->diagnostic.status == XR_XIR_OK) ||
            !source_comptime_store(ctx,&lowered->module,sites[i],functions[i],&values[i])) goto done;
    }
    ok=true;
done:
    for (uint32_t i=0;values && i<count;++i) xr_xir_value_drop(&values[i]);
    xr_xir_compile_artifact_free(lowered);
    xr_compile_resources_free(scope.reachable);
    xr_compile_resources_free(steps);xr_compile_resources_free(values);xr_compile_resources_free(sites);xr_compile_resources_free(functions);
    return ok;
}
static bool source_comptime_evaluate(SourceContext *ctx,const XrXirArtifact *checked,bool defer_generic) {
    uint32_t expected=0;
    for (const SourceComptimeSite *site=ctx->comptime_sites;site;site=site->next) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (ctx->generics[site->helper].parameter_count && !defer_generic) {
            ctx->module=site->module;
            return source_fail(ctx,site->syntax,XR_XIR_BAD_TYPE,"comptime requires per-instance Source result binding");
        }
        if (!ctx->generics[site->helper].parameter_count) ++expected;
    }
    if (!expected) return true;
    if (ctx->linkage_kind==XR_XIR_LIBRARY) return source_comptime_evaluate_library(ctx,checked);
    SourceNode *entry=ctx->comptime_sites ? ctx->comptime_sites->syntax : NULL;
    if (ctx->comptime_sites) ctx->module=ctx->comptime_sites->module;
    XrXirArtifact *closed=NULL;
    /* Whole-program specialization remains independent of the physical CTFE scope. */
    XrXirStatus status=xr_xir_compile_specialize(checked,&closed,NULL,ctx->request);
    if (status!=XR_XIR_OK) source_fail(ctx,entry,status,"comptime thunk pipeline failed complete receiving");
    else source_comptime_batch(ctx,&closed,&ctx->target,expected);
    xr_xir_compile_artifact_free(closed);
    return ctx->diagnostic.status==XR_XIR_OK;
}
/* This destructor owns declaration/recipe data, never the borrowed input graph
 * or immutable manifest rows held by the original synchronous Source owner. */
static void source_comptime_values_free(SourceContext *ctx) {
    for (SourceComptimeSite *site=ctx->comptime_sites;site;site=site->next) xr_xir_value_drop(&site->value);
    for (SourceMaterialization *site=ctx->materializations;site;site=site->next) xr_xir_value_drop(&site->value);
}
static void source_comptime_context_free(SourceContext *ctx,SourceContext *parent) {
    if(ctx->diagnostic.status!=XR_XIR_OK && parent && !parent->report && !xr_hir_items_has_report(parent->items)) {
        parent->report=ctx->report?ctx->report:xr_hir_items_take_report(ctx->items);ctx->report=NULL;
    }
    xr_frontend_report_free(ctx->report);ctx->report=NULL;
    xr_hir_items_free(ctx->items);ctx->items=NULL;
    source_comptime_values_free(ctx);
    xr_xir_typed_body_free(ctx->typed_body);ctx->typed_body=NULL;
    xr_xir_compile_effects_free(ctx->semantic_prepare);ctx->semantic_prepare=NULL;
    xr_xir_escape_builder_free(ctx->escape_builder);ctx->escape_builder=NULL;
    source_release_retired_arrays(ctx);
    xr_xir_compile_construction_free(ctx->construction);
    while (ctx->memory) { SourceMemory *next=ctx->memory->next;xr_compile_resources_free(ctx->memory);ctx->memory=next; }
}
static void source_comptime_inherit_module_owners(SourceContext *replay, const SourceContext *source) {
    if (replay->graph == source->graph) replay->early_integers = source->early_integers;
    /* These ordinals refer to the same authenticated module graph. */
    replay->prelude_module = source->prelude_module;
    replay->prelude_functions = source->prelude_functions;
    replay->core_factory = source->core_factory;
    replay->json_types_module = source->json_types_module;
    replay->regex_module = source->regex_module;
}

#include "xxir_source_comptime_library.inc.c"
/* A program whose results are all plain values that checking did not ask for
 * keeps its one construction: each evaluated function gives its value and
 * nothing around it changes. */
static bool source_comptime_settles(const SourceContext *ctx) {
    if (ctx->linkage_kind != XR_XIR_PROGRAM || ctx->interactive || ctx->comptime_demanded) return false;
    for (const SourceComptimeSite *site=ctx->comptime_sites;site;site=site->next)
        if (site->result_arity || !xir_settled_type(ctx->functions[site->helper].result)) return false;
    return true;
}
/* The body keeps its declaration and the position that returned the value.
 * Handlers, throws and bindings belonged to the evaluated code. */
static bool source_comptime_settle_positions(SourceContext *ctx,const XrXirArtifact *checked,uint32_t function) {
    SourceFunction *body=&ctx->bodies[function];
    uint32_t before=ctx->functions[function].instruction_count;
    ctx->functions[function]=checked->module.functions[function];
    uint32_t count=ctx->functions[function].instruction_count;
    if (body->debug_points && before) {
        XrXirSourceDebugPoint *points=source_alloc(ctx,count,sizeof(*points));
        if (!points) return false;
        for (uint32_t i=0;i<count;++i) {
            points[i]=body->debug_points[before-1];
            points[i].environment=0;
        }
        body->debug_points=points;
    }
    body->debug_bindings=NULL;body->debug_binding_count=0;
    body->debug_throws=NULL;body->throw_count=0;
    body->debug_handlers=NULL;body->handler_count=0;
    body->debug_routes=NULL;body->route_count=0;
    return true;
}
static bool source_comptime_settle(SourceContext *ctx,XrXirArtifact *checked) {
    for (const SourceComptimeSite *site=ctx->comptime_sites;site;site=site->next) {
        XirSettledValue value={.function=site->helper,.type=(XrXirType)site->value.type,.bits=site->value.payload};
        if (value.type==XR_XIR_STRING && !xr_xir_string_view(&site->value,&value.bytes,&value.length))
            return source_fail(ctx,site->syntax,XR_XIR_BAD_STRUCTURE,"comptime string is invalid");
        XrXirStatus status=xir_artifact_settle(checked,&value);
        if (status!=XR_XIR_OK) return source_fail(ctx,site->syntax,status,"comptime result does not fit its function");
        if (!source_comptime_settle_positions(ctx,checked,site->helper)) return false;
    }
    return true;
}
static void source_program_comptime_receive(SourceContext *ctx,XrXirSourceResult *output);
static void source_comptime_receive(SourceContext *ctx,XrXirSourceResult *output) {
    if (ctx->diagnostic.status!=XR_XIR_OK) return;
    if (!output->checked) { source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"comptime has no checked Source input");return; }
    if (ctx->linkage_kind==XR_XIR_PROGRAM && output->checked->construction->comptime.site_count) {
        source_program_comptime_receive(ctx,output);return;
    }
    if (!ctx->comptime_count) return;
    for (const SourceComptimeSite *site=ctx->comptime_sites;ctx->linkage_kind==XR_XIR_PROGRAM && site;site=site->next) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) { xr_xir_compile_source_result_free(output);source_comptime_values_free(ctx);return; }
        if (ctx->generics[site->helper].parameter_count) { source_program_comptime_receive(ctx,output);return; }
    }
    if (!source_comptime_evaluate(ctx,output->checked,ctx->linkage_kind==XR_XIR_LIBRARY)) { xr_xir_compile_source_result_free(output);source_comptime_values_free(ctx);return; }
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) { xr_xir_compile_source_result_free(output);source_comptime_values_free(ctx);return; }
    if (source_comptime_settles(ctx)) {
        if (!source_comptime_settle(ctx,output->checked)) xr_xir_compile_source_result_free(output);
        source_comptime_values_free(ctx);return;
    }
    SourceContext received={0};received.request=ctx->request;received.compile=ctx->compile;received.target=ctx->target;received.graph=ctx->graph;received.tree=ctx->tree;received.linkage_kind=ctx->linkage_kind;
    received.call_observations=ctx->call_observations;
    received.semantic_output=ctx->semantic_output;
    received.binding_readers=ctx->binding_readers;
    received.interactive=ctx->interactive;received.type_query=ctx->type_query;received.repl_tail=ctx->repl_tail;
    received.history_input=ctx->history_input;received.self_unit=ctx->self_unit;
    source_comptime_inherit_module_owners(&received, ctx);
    received.remaining_blocks=ctx->remaining_blocks;received.remaining_instructions=ctx->remaining_instructions;
    received.comptime_input=ctx->comptime_sites;
    /* Both Source owners stay live for this synchronous receiving pass. */
    received.comptime_input_types=&ctx->types;
    received.materialization_begin=ctx->function_count;
    XrXirSourceResult result={0};source_construct(&received,&result);
    if (received.diagnostic.status==XR_XIR_OK &&
        (received.comptime_count!=ctx->comptime_count || received.comptime_matched!=ctx->comptime_count))
        source_fail(&received,NULL,XR_XIR_BAD_STRUCTURE,"final Source comptime occurrence coverage changed");
    if (received.diagnostic.status==XR_XIR_OK && ctx->linkage_kind==XR_XIR_LIBRARY) {
        XrXirArtifact *sealed=NULL;
        if (source_program_seal(&received,result.checked,&sealed)) {
            xr_xir_compile_artifact_free(result.checked);result.checked=sealed;
            source_program_query_types(&received,result.checked);
        }
    }
    if (received.diagnostic.status==XR_XIR_OK) source_query_publish(&received,&result);
    xr_xir_compile_source_result_free(output);
    if (received.diagnostic.status==XR_XIR_OK) *output=result;
    else { xr_xir_compile_source_result_free(&result);ctx->diagnostic=received.diagnostic;ctx->module=received.module; }
    source_comptime_context_free(&received,ctx);source_comptime_values_free(ctx);
}
