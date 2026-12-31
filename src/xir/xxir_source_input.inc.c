/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_input.inc.c - One file, text and overlay Source input kernel
 *
 * KEY CONCEPT:
 *   Input selection precedes the same checked construction and owned publication.
 */
#include "xxir_source_ast_owner.h"
#include "xxir_module_interface.h"

XR_FUNC XirInterfaceNominal xir_source_interface_nominal(const SourceContext *ctx, uint32_t declaration) {
    const SourceName *owner = declaration < ctx->nominals.count ? ctx->nominal_sources[declaration] : NULL;
    if (!owner || owner->checked_library || !owner->node || source_made(owner->node) ||
        (source_item(ctx, owner->node) != XR_HIR_DEF_ENUM && source_item(ctx, owner->node) != XR_HIR_DEF_STRUCT))
        return (XirInterfaceNominal){.module = UINT32_MAX};
    const XrHirSignature *signature = source_item_signature(ctx, owner->node);
    /* Source admits exactly one attribute on a derived struct. Other
     * attributes need their own rules before they can enter a signature. */
    const XrHirDefinition *definition = source_definition(ctx, owner->node);
    const uint32_t attributes = definition->kind == XR_HIR_DEF_STRUCT &&
        (definition->flags & XR_HIR_DEF_DERIVES_JSON) ? 1u : 0u;
    return (XirInterfaceNominal){owner->module, owner->type,
        !signature->interfaces && !signature->type_parameter_count && !signature->base &&
            signature->attribute_count == attributes,
        &owner->node->row};
}

XR_FUNC bool xir_source_interface_binders(const SourceContext *ctx, uint32_t function, uint32_t count) {
    if (function >= ctx->function_count) return false;
    const SourceFunction *body = &ctx->bodies[function];
    return !body->checked_library && body->node && !source_made(body->node) &&
        source_item(ctx, body->node) == XR_HIR_DEF_FUNCTION && body->type_parameter_count == count &&
        source_item_signature(ctx, body->node)->type_parameter_count == count;
}

XR_FUNC const XrHirNode *xir_source_interface_field(const SourceContext *ctx, uint32_t declaration, uint32_t function) {
    const SourceName *owner = declaration < ctx->nominals.count ? ctx->nominal_sources[declaration] : NULL;
    if (!owner || owner->checked_library || !owner->node || function >= ctx->function_count ||
        source_item(ctx, owner->node) != XR_HIR_DEF_STRUCT) return NULL;
    const SourceFunction *body = &ctx->bodies[function];
    if (body->checked_library || body->module != owner->module || body->type_owner != owner->node || !body->infer_initializer ||
        body->default_expression || !body->node || source_made(body->node) ||
        source_item(ctx, body->node) != XR_HIR_DEF_FIELD || !source_only(ctx, body->node)) return NULL;
    return &body->node->row;
}

XR_FUNC bool xir_source_interface_argument(const SourceContext *ctx, uint32_t function,
    uint32_t position, const XrXirDefaultBinding *binding, bool *binds_callback) {
    if (function >= ctx->function_count) return false;
    const SourceFunction *owner = &ctx->bodies[function];
    if (owner->checked_library || !owner->node || owner->node->row.count < 2 ||
        position >= owner->node->row.count - 2) return false;
    const SourceNode *parameter = source_child(ctx, owner->node, position + 2);
    if (!parameter) return false;
    const SourceNode *expression = source_child(ctx, parameter, 0);
    if (binding) {
        if (!expression || binding->function >= ctx->function_count ||
            binding->ordinal >= ctx->functions[function].parameter_count) return false;
        const SourceFunction *helper = &ctx->bodies[binding->function];
        if (helper->checked_library || !helper->infer_initializer || helper->node != owner->node ||
            helper->default_expression != expression) return false;
    } else if (expression) return false;
    *binds_callback = binding && source_default_callback(ctx, function, binding->ordinal);
    return true;
}

typedef struct SourceInputCapture {
    struct AstNode *ast;
    uint32_t module;
    SourceSemanticEnvironment *semantic;
} SourceInputCapture;
typedef struct SourceInstanceOperation {
    const XirSourceInstanceRequest *request;
    uint32_t *providers;
} SourceInstanceOperation;
typedef struct SourceComptimeInstancesOperation {
    const XirSourceComptimeRequest *request;
    XirSourceComptimeInstances *output;
} SourceComptimeInstancesOperation;
typedef struct SourceModuleInterfaceCapture {
    const char *const *canonical;
    size_t module_count;
    XirModuleInputs single, *inputs;
    bool dependencies;
    XrXirStatus status;
} SourceModuleInterfaceCapture;
typedef struct SourceInput {
    bool supplied;
    bool call_observations;
    bool validation_only;
    const XrNativePackagePlan *native_package;
    const XrXirWaitListener *waits;
    XrXirSourceText text;
    const XrModuleOverlayInput *overlays;
    size_t overlay_count;
    bool prelude_factory;
    SourceInputCapture *capture;
    struct AstNode *ast;
    const XrXirSourceAstOwner *ast_owner;
    bool ast_input;
    bool binding_readers;
    bool interactive, type_query;
    const char *module_scope;
    const SourceHistoryUnit *history, *self;
    const size_t *included;
    size_t included_count;
    const SourceInstanceOperation *instances;
    const SourceComptimeInstancesOperation *comptime_instances;
    SourceModuleInterfaceCapture *module_interface;
    XrFingerprint *entry_sha256;
} SourceInput;

static void source_entry_sha256(SourceContext *ctx, XrFingerprint *output) {
    const XrModuleSpec *entry = &ctx->graph->specs[ctx->graph->entry_index];
    if (!entry->source_text) {
        source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "entry source bytes are unavailable");
        return;
    }
    XrSHA256Context hash;
    xr_sha256_init(&hash);
    for (size_t offset = 0; offset < entry->source_length;) {
        if (!source_request_poll(ctx, NULL)) return;
        size_t count = entry->source_length - offset;
        if (count > 4096) count = 4096;
        xr_sha256_update(&hash, (const uint8_t *)entry->source_text + offset, count);
        offset += count;
    }
    xr_sha256_final(&hash, output->bytes);
}
static void source_input_nul(SourceContext *ctx,const char *path,size_t line,size_t column,XrXirSourceFailure *failure) {
    if(line>INT_MAX || column>INT_MAX) {
        source_fail(ctx,NULL,XR_XIR_BUDGET,"source location is not representable");return;
    }
    char *owned_path=NULL;
    if(failure && path) {
        size_t length=0;if(!source_text_length(ctx,NULL,path,&length))return;
        XrXirStatus status=XR_XIR_OK;
        owned_path=xir_compile_copy(&ctx->compile,path,length+1,&status);
        if(!owned_path){source_fail(ctx,NULL,status,"source failure path copy failed");return;}
    }
    source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"source text contains an embedded NUL");
    ctx->diagnostic.line=(int)line;ctx->diagnostic.column=(int)column;
    if(failure)*failure=(XrXirSourceFailure){.path=owned_path,.origin=XR_XIR_SOURCE_DIAGNOSTIC_INPUT};
}
static const XrModuleSourceDiagnostic *source_syntax_failure(const SourceContext *ctx) {
    return ctx->graph && ctx->graph->source_diagnostic_count ? ctx->graph->source_diagnostics : NULL;
}
static bool source_graph_fail(SourceContext *ctx,XrModuleStatus status,const char *message) {
    const XrModuleSourceDiagnostic *parse=source_syntax_failure(ctx);
    source_module_fail(ctx,NULL,status,parse&&parse->message[0]?parse->message:message);
    if(parse) {
        ctx->diagnostic.module=parse->module;ctx->diagnostic.line=parse->line;ctx->diagnostic.column=parse->column;
    }
    return false;
}
/* The parser goes on after a mistake by itself, so one reading has them all. */
static void source_syntax_collect(SourceContext *ctx) {
    XrXirSourceDiagnostic last=ctx->diagnostic;
    for(uint32_t i=0;ctx->mistakes && ctx->graph && i<ctx->graph->source_diagnostic_count;++i) {
        const XrModuleSourceDiagnostic *row=&ctx->graph->source_diagnostics[i];
        XrXirSourceFailure single={.has_utf16_position=row->has_utf16_position,
            .utf16_line=row->utf16_position.line,.utf16_column=row->utf16_position.column};
        ctx->diagnostic.module=row->module;ctx->diagnostic.line=row->line;ctx->diagnostic.column=row->column;
        _Static_assert(sizeof(row->message)==sizeof(ctx->diagnostic.message),"one length for every message");
        memcpy(ctx->diagnostic.message,row->message,sizeof(row->message));
        if(!source_mistake_record(ctx,ctx->mistakes,&single)) return;
    }
    ctx->diagnostic=last;
}
static bool source_include_corpus(SourceContext *ctx, SourceInput input, char **error) {
    for (size_t i = 0; i < input.included_count; ++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (input.included[i] >= input.overlay_count)
            return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "source corpus index is invalid");
        const XrModuleOverlayInput *source = &input.overlays[input.included[i]];
        char *canonical = NULL, *logical = NULL;
        const XrModuleOverlayEntry *owned = NULL;
        XrModuleStatus status = xr_compile_module_identity_from_source(ctx->compile.resources,
            &source->authority, source->source_path, &canonical, &logical);
        if (status == XR_MODULE_OK) status = xr_compile_module_overlay_lookup(
            ctx->graph->resolver->overlay, canonical, &source->authority, &owned);
        if (status == XR_MODULE_OK && !owned) status = XR_MODULE_INVALID;
        if (status == XR_MODULE_OK) status = xr_compile_module_graph_include_logical_source(
            ctx->graph, &source->authority, logical, source->source_path, owned->source.text, error);
        xr_compile_resources_free(canonical); xr_compile_resources_free(logical);
        if (status != XR_MODULE_OK)
            return source_graph_fail(ctx,status,"source corpus inclusion failed");
    }
    return true;
}
/* One construction of the program, up to its first failure or, with `mistakes`,
 * past the ones that it can go on after. */
static XrXirStatus source_check_once(const XrXirSourceRequest *request, SourceInput input, SourceMistakes *mistakes,
    XrXirSourceResult *output, XrXirSourceDiagnostic *diagnostic, XrXirSourceFailure *failure) {
    const SourceInstanceOperation *instances=input.instances;
    const SourceComptimeInstancesOperation *comptime_instances=input.comptime_instances;
    const bool supplied = input.supplied;
    const char *logical_path = input.text.logical_path, *text = input.text.text;
    const size_t length = input.text.length, overlay_count = input.overlay_count;
    const XrModuleOverlayInput *overlays = input.overlays;
    SourceContext ctx = {0};
    XrXirSourceResult result = {0};
    XrModuleResolver *resolver = NULL;
    char *error = NULL;
    bool semantic_started = false;
    if (!request || !xir_compile_context_valid(request->context) || !request->session ||
        (!supplied && !input.ast_input && !request->entry_path) || !request->authority ||
        (supplied && !text) || !output || output->checked || output->snapshot ||
        (input.ast_input && (!input.ast || overlays || overlay_count ||
            (input.capture && (!input.ast_owner || input.ast_owner->input.program!=input.ast ||
                input.ast_owner->resources!=request->context->resources)))) ||
        (input.binding_readers && (!input.capture || request->linkage_kind!=XR_XIR_PROGRAM)) ||
        (input.included_count && (!input.included || !overlays)) ||
        !xr_xir_compile_source_failure_empty(failure)) {
        source_fail(&ctx, NULL, XR_XIR_BAD_STRUCTURE, "source request is incomplete"); goto done;
    }
    if (!xr_xir_target_is_host(&request->target)) {
        source_fail(&ctx, NULL, XR_XIR_UNSUPPORTED, "unsupported source compilation target");
        goto done;
    }
    ctx.target = request->target;
    ctx.waits = input.waits;
    ctx.native_package = input.native_package;
    ctx.compile = *request->context;
    ctx.mistakes = mistakes;
    ctx.request = xr_compile_session_request(request->session);
    if (!source_request_poll(&ctx, NULL)) goto done;
    ctx.semantic_output=input.capture ? &input.capture->semantic : NULL;
    ctx.binding_readers=input.binding_readers;
    ctx.call_observations=input.call_observations;
    ctx.interactive=input.interactive;ctx.type_query=input.type_query;ctx.module_scope=input.module_scope;
    ctx.history_input=input.history;ctx.self_unit=input.self;
    ctx.remaining_blocks = ctx.compile.limits.blocks;
    ctx.remaining_instructions = ctx.compile.limits.instructions;
    XrOsIoPolicy policy = xr_compile_io_policy(ctx.compile.resources);
    if (xr_compile_session_resources(request->session) != ctx.compile.resources ||
        (request->lockfile && !xr_lockfile_uses_policy(request->lockfile, &policy)) ||
        (request->libraries && xr_xir_compile_library_catalog_context(request->libraries)->resources != ctx.compile.resources)) {
        source_fail(&ctx, NULL, XR_XIR_BAD_STRUCTURE, "source request has a foreign resource owner"); goto done;
    }
    XrXirStatus resource_status = xir_compile_resource_status(xr_compile_session_resource_status(request->session));
    if (resource_status != XR_XIR_OK) {
        source_fail(&ctx, NULL, resource_status, "source session resources are unavailable"); goto done;
    }
    if (request->linkage_kind != XR_XIR_PROGRAM &&
        (input.validation_only || request->linkage_kind != XR_XIR_LIBRARY)) {
        source_fail(&ctx,NULL,XR_XIR_BAD_STRUCTURE,"source linkage kind is invalid"); goto done;
    }
    ctx.linkage_kind = request->linkage_kind;
    XrModuleResolverConfig config = {request->stdlib_path, request->lockfile, request->libraries};
    XrModuleStatus module_status = xr_compile_module_resolver_new(ctx.compile.resources, &config, &resolver);
    if (module_status == XR_MODULE_OK && (overlays || overlay_count))
        module_status = xr_compile_module_resolver_set_overlay(resolver, overlays, overlay_count);
    if (module_status == XR_MODULE_OK)
        module_status = xr_compile_module_graph_new(ctx.compile.resources, request->session, resolver, &ctx.graph);
    if (module_status != XR_MODULE_OK) {
        source_module_fail(&ctx, NULL, module_status, "module graph allocation failed"); goto done;
    }
    if (supplied) {
        if (length == SIZE_MAX) {
            source_fail(&ctx, NULL, XR_XIR_BUDGET, "source text size exhausted"); goto done;
        }
        char *terminated = source_alloc(&ctx, length + 1, 1);
        if (!terminated) goto done;
        size_t line=1,line_start=0;
        for (size_t i = 0; i < length; ++i) {
            if (!(i % 4096) && !source_request_poll(&ctx, NULL)) goto done;
            if (!text[i]) {
                source_input_nul(&ctx,request->entry_path,line,i-line_start+1,failure);goto done;
            }
            if(text[i]=='\n'){++line;line_start=i+1;}
        }
        if (!source_copy_bytes(&ctx, NULL, terminated, text, length)) goto done;
        if (input.ast_input) {
            XrModuleSourceAstInput syntax = {request->authority, logical_path,
                request->entry_path, terminated, input.ast};
            module_status = xr_compile_module_graph_build_ast(ctx.graph, &syntax, &error);
        } else {
            module_status = xr_compile_module_graph_build_logical_source(ctx.graph,
                request->authority, logical_path, request->entry_path, terminated, &error);
        }
        source_release_private(terminated);
    } else if (input.ast_input) {
        XrModuleSourceAstInput syntax = {request->authority,logical_path,request->entry_path,NULL,input.ast};
        module_status = xr_compile_module_graph_build_ast(ctx.graph,&syntax,&error);
    } else if (resolver->overlay) {
        char *canonical = NULL, *logical = NULL; const XrModuleOverlayEntry *entry = NULL;
        module_status = xr_compile_module_identity_from_source(ctx.compile.resources,
            request->authority, request->entry_path, &canonical, &logical);
        if (module_status == XR_MODULE_OK) module_status = xr_compile_module_overlay_lookup(
            resolver->overlay, canonical, request->authority, &entry);
        if (module_status == XR_MODULE_OK) module_status = entry ?
            xr_compile_module_graph_build_logical_source(ctx.graph, request->authority, logical,
                request->entry_path, entry->source.text, &error) :
            xr_compile_module_graph_build(ctx.graph, request->entry_path, request->authority, &error);
        xr_compile_resources_free(canonical); xr_compile_resources_free(logical);
    } else {
        module_status = xr_compile_module_graph_build(ctx.graph, request->entry_path, request->authority, &error);
    }
    if (module_status != XR_MODULE_OK) {
        source_graph_fail(&ctx,module_status,error?error:"module graph build failed");goto done;
    }
    if (!source_include_corpus(&ctx, input, &error)) goto done;
    if (input.prelude_factory) ctx.prelude_module=(uint32_t)ctx.graph->entry_index+1;
    if (!source_history_input(&ctx)) goto done;
    if (!source_library_open(&ctx)) goto done;
    module_status = xr_compile_module_graph_topological_sort(ctx.graph);
    if (module_status != XR_MODULE_OK) {
        source_module_fail(&ctx, NULL, module_status, ctx.graph->cycle_desc ? ctx.graph->cycle_desc : "module graph ordering failed"); goto done;
    }
    if (ctx.graph->has_cycle || ctx.graph->entry_index < 0) {
        source_fail(&ctx, NULL, XR_XIR_BAD_STRUCTURE, error ? error : "module graph is not an acyclic source closure"); goto done;
    }
    if(!source_repl_select_tail(&ctx))goto done;
    if (!source_request_poll(&ctx, NULL)) goto done;
    semantic_started = true;
    source_construct(&ctx, &result);
    if (!source_request_poll(&ctx, NULL)) goto done;
    if (comptime_instances) source_comptime_instances_prepare(&ctx,result.checked,comptime_instances->request,comptime_instances->output);
    else {
        source_comptime_receive(&ctx, &result);
        if (instances) source_instance_receive(&ctx,&result,instances->request,instances->providers);
        if (ctx.diagnostic.status == XR_XIR_OK) source_check_instance_alignments(&ctx, result.checked);
    }
done:
    source_mistake_last(&ctx);
    /* A comptime receiver has already copied the complete final query from its
     * own construction. The original context publishes only its own result. */
    if (input.validation_only) {
        if (ctx.diagnostic.status == XR_XIR_OK && (!ctx.query_ready || !result.checked))
            source_fail(&ctx, NULL, XR_XIR_BAD_STRUCTURE, "source validation has no complete checked result");
    } else if (!comptime_instances && !result.snapshot) {
        source_query_publish(&ctx, &result);
    }
    XrFingerprint entry_sha256 = {0};
    if (input.entry_sha256 && ctx.diagnostic.status == XR_XIR_OK)
        source_entry_sha256(&ctx, &entry_sha256);
    if (input.module_interface && ctx.diagnostic.status == XR_XIR_OK) {
        SourceModuleInterfaceCapture *capture = input.module_interface;
        size_t count = capture->module_count;
        if (ctx.graph && ctx.graph->spec_count > 0 && count <= (size_t)ctx.graph->spec_count && result.checked) {
            capture->status = XR_XIR_OK;
            capture->inputs = count == 1 ? &capture->single :
                xir_compile_calloc(&result.checked->context, count, sizeof(*capture->inputs), &capture->status);
            if (capture->inputs)
                capture->status = xir_module_interface_project(ctx.graph, &ctx.tree->view, &ctx, result.checked,
                    capture->canonical, count, capture->dependencies, capture->inputs);
        }
    }
    const XrModuleSourceDiagnostic *parse=source_syntax_failure(&ctx);
    if (failure && (semantic_started||parse) && ctx.diagnostic.status != XR_XIR_OK &&
        ctx.diagnostic.line > 0 && ctx.graph &&
        ctx.diagnostic.module < (uint32_t)ctx.graph->spec_count) {
        XrModuleSpec *module = &ctx.graph->specs[ctx.diagnostic.module];
        XrXirSourceFailure owned={.path=module->source_path};
        if(parse) {
            source_syntax_collect(&ctx);
            owned.origin=parse->origin==XR_MODULE_DIAGNOSTIC_INPUT?XR_XIR_SOURCE_DIAGNOSTIC_INPUT:XR_XIR_SOURCE_DIAGNOSTIC_PARSE;owned.has_utf16_position=parse->has_utf16_position;
            if(parse->has_utf16_position){owned.utf16_line=parse->utf16_position.line;owned.utf16_column=parse->utf16_position.column;}
        }
        *failure=owned;
        module->source_path = NULL;
    }
    if (ctx.diagnostic.status == XR_XIR_OK && input.capture) {
        if (!input.capture->semantic) source_fail(&ctx,NULL,XR_XIR_BAD_STRUCTURE,"final Source semantic environment is missing");
        else {
            input.capture->module=(uint32_t)ctx.graph->entry_index;
            input.capture->ast=ctx.graph->specs[ctx.graph->entry_index].ast;
            input.capture->semantic->graph=ctx.graph;
            ctx.graph->compiler_session=NULL;ctx.graph->resolver=NULL;ctx.graph=NULL;
        }
    }
    /* A failed entry phase owns every root before graph/AST teardown. Other
     * producers contribute one immediate fact to that same report family. */
    XrFrontendReport *report=ctx.report?ctx.report:xr_hir_items_take_report(ctx.items);ctx.report=NULL;
    if(!report && failure && ctx.diagnostic.status!=XR_XIR_OK) {
        const XrModuleSpec *spec=ctx.graph&&ctx.diagnostic.module<(uint32_t)ctx.graph->spec_count?
            &ctx.graph->specs[ctx.diagnostic.module]:NULL;
        XrCompileResourceStatus recorded=xr_xir_compile_source_failure_record(ctx.compile.resources,failure,&ctx.diagnostic,
            failure->path?failure->path:spec?spec->source_path:NULL,
            spec&&spec->source_text?spec->source_text:supplied&&(!spec||ctx.diagnostic.module==(uint32_t)ctx.graph->entry_index)?text:NULL,
            spec&&spec->source_text?spec->source_length:supplied&&(!spec||ctx.diagnostic.module==(uint32_t)ctx.graph->entry_index)?length:0);
        if(recorded!=XR_COMPILE_RESOURCE_OK)ctx.diagnostic.status=xir_compile_resource_status(recorded);
        report=failure->report;failure->report=NULL;
    }
    xr_frontend_report_seal(report,false);
    if(failure){failure->report=report;report=NULL;}
    xr_frontend_report_free(report);xr_hir_items_free(ctx.items);ctx.items=NULL;
    xr_compile_resources_free(error);
    xr_xir_compile_construction_free(ctx.construction);
    xr_xir_typed_body_free(ctx.typed_body);ctx.typed_body=NULL;
    xr_xir_compile_effects_free(ctx.semantic_prepare);ctx.semantic_prepare=NULL;
    xr_xir_escape_builder_free(ctx.escape_builder);ctx.escape_builder=NULL;
    source_release_retired_arrays(&ctx);
    while (ctx.memory) { SourceMemory *next = ctx.memory->next; xr_compile_resources_free(ctx.memory); ctx.memory = next; }
    source_tree_free(ctx.tree);
    xr_compile_module_graph_free(ctx.graph); xr_compile_module_resolver_free(resolver);
    if (ctx.diagnostic.status == XR_XIR_OK && !comptime_instances) {
        *output = result;
        if (input.entry_sha256) *input.entry_sha256 = entry_sha256;
    } else xr_xir_compile_source_result_free(&result);
    if (diagnostic) *diagnostic = ctx.diagnostic;
    return ctx.diagnostic.status;
}

/* A question about one text, or about a part of the program, ends at the first failure. */
static bool source_check_collects(const SourceInput *input, const XrXirSourceFailure *failure) {
    return failure && !input->instances && !input->comptime_instances && !input->type_query && !input->history &&
        !input->self && !input->interactive;
}
/* The request is over, whatever the program is like. A limit of the program is
 * not among these: what was found before it stays the answer. */
static bool source_request_ended(XrXirStatus status) {
    return status == XR_XIR_OUT_OF_MEMORY || status == XR_XIR_CANCELLED || status == XR_XIR_DEADLINE ||
        status == XR_XIR_CLOCK_FAILURE;
}
/* A program with mistakes is constructed again without them until nothing new
 * comes up. The first failure stays the answer; the report has them all. */
static XrXirStatus source_check_input(const XrXirSourceRequest *request, SourceInput input,
    XrXirSourceResult *output, XrXirSourceDiagnostic *diagnostic, XrXirSourceFailure *failure) {
    SourceMistakes mistakes = {0};
    XrXirStatus status = source_check_once(request, input, source_check_collects(&input, failure) ? &mistakes : NULL,
        output, diagnostic, failure);
    input.capture = NULL;
    input.entry_sha256 = NULL;
    input.module_interface = NULL;
    input.binding_readers = false;
    for (uint32_t c = 1; mistakes.again && c < SOURCE_MISTAKE_CONSTRUCTIONS; ++c) {
        XrXirSourceResult unused = {0};
        XrXirSourceFailure repeated = {0};
        XrXirSourceDiagnostic last = {0};
        mistakes.again = false;
        const XrXirStatus next = source_check_once(request, input, &mistakes, &unused, &last, &repeated);
        xr_xir_compile_source_result_free(&unused);
        if (source_request_ended(next)) {
            xr_xir_compile_source_failure_free(failure);
            *failure = repeated;
            if (diagnostic) *diagnostic = last;
            source_mistakes_free(&mistakes);
            return next;
        }
        xr_xir_compile_source_failure_free(&repeated);
        if (next == XR_XIR_OK || !source_mistake_status(next)) break;
    }
    if (status != XR_XIR_OK && mistakes.report) {
        xr_frontend_report_sort(mistakes.report);
        xr_frontend_report_seal(mistakes.report, false);
        xr_frontend_report_free(failure->report);
        failure->report = mistakes.report;
        mistakes.report = NULL;
    }
    source_mistakes_free(&mistakes);
    return status;
}

XrXirStatus xr_xir_compile_source_check(const XrXirSourceRequest *request,
    XrXirSourceResult *output, XrXirSourceDiagnostic *diagnostic, XrXirSourceFailure *failure) {
    return source_check_input(request, (SourceInput){0}, output, diagnostic, failure);
}

XR_FUNC XrXirStatus xr_xir_compile_source_project_file(const XrXirSourceRequest *request,
    const XrNativePackagePlan *package, const XrXirWaitListener *waits, XrXirSourceResult *output,
    XrXirSourceDiagnostic *diagnostic, XrXirSourceFailure *failure) {
    XrXirSourceResult discarded = {0};
    XrXirStatus status = source_check_input(request,
        (SourceInput){.native_package = package, .waits = waits, .validation_only = !output},
        output ? output : &discarded, diagnostic, failure);
    xr_xir_compile_source_result_free(&discarded);
    return status;
}

XR_FUNC XrXirStatus xr_xir_compile_source_validate(const XrXirSourceRequest *request,
    XrXirSourceDiagnostic *diagnostic, XrXirSourceFailure *failure) {
    return xr_xir_compile_source_project_file(request, NULL, NULL, NULL, diagnostic, failure);
}
XR_FUNC XrXirStatus xr_xir_compile_source_check_entry_sha256(const XrXirSourceRequest *request,
    XrXirSourceResult *output, XrXirSourceDiagnostic *diagnostic, XrXirSourceFailure *failure,
    XrFingerprint *sha256) {
    if (!sha256) return XR_XIR_BAD_STRUCTURE;
    return source_check_input(request, (SourceInput){.entry_sha256=sha256}, output, diagnostic, failure);
}
XrXirStatus xr_xir_compile_source_check_text(const XrXirSourceRequest *request,
    const XrXirSourceText *text,
    XrXirSourceResult *output, XrXirSourceDiagnostic *diagnostic, XrXirSourceFailure *failure) {
    SourceInput input = {.supplied=true, .text=text ? *text : (XrXirSourceText){0}};
    return source_check_input(request, input, output, diagnostic, failure);
}

XrXirStatus xr_xir_compile_source_check_ast(const XrXirSourceRequest *request,
    const XrXirSourceAst *syntax, XrXirSourceResult *output,
    XrXirSourceDiagnostic *diagnostic, XrXirSourceFailure *failure) {
    if (!syntax || !syntax->program) {
        if (diagnostic) *diagnostic = (XrXirSourceDiagnostic){.status=XR_XIR_BAD_STRUCTURE};
        return XR_XIR_BAD_STRUCTURE;
    }
    SourceInput input = {.supplied=syntax->source.text!=NULL, .text=syntax->source, .ast=syntax->program, .ast_input=true};
    return source_check_input(request, input, output, diagnostic, failure);
}

XrXirStatus xr_xir_compile_source_check_overlay(const XrXirSourceRequest *request,
    const XrModuleOverlayInput *overlays, size_t count, XrXirSourceResult *output,
    XrXirSourceDiagnostic *diagnostic, XrXirSourceFailure *failure) {
    SourceInput input = {.overlays=overlays, .overlay_count=count};
    return source_check_input(request, input, output, diagnostic, failure);
}

static XrXirStatus source_module_fingerprints(const XrXirSourceRequest *request,
    const XrModuleOverlayInput *overlays, size_t count, const char *const *canonical, size_t module_count,
    bool dependencies, XirModuleInputs *output, XrXirSourceDiagnostic *diagnostic) {
    if (!canonical || !module_count || !output) return XR_XIR_BAD_STRUCTURE;
    SourceModuleInterfaceCapture capture = {.canonical = canonical, .module_count = module_count,
        .dependencies = dependencies,
        .status = XR_XIR_BAD_STRUCTURE};
    XrXirSourceResult source = {0};
    SourceInput input = {.overlays = overlays, .overlay_count = count, .module_interface = &capture};
    XrXirStatus status = source_check_input(request, input, &source, diagnostic, NULL);
    xr_xir_compile_source_result_free(&source);
    if (status == XR_XIR_OK) {
        status = capture.status;
        if (diagnostic) diagnostic->status = status;
    }
    if (status == XR_XIR_OK) memcpy(output, capture.inputs, module_count * sizeof(*output));
    if (capture.inputs != &capture.single) xr_compile_resources_free(capture.inputs);
    return status;
}
XR_FUNC XrXirStatus xir_source_module_inputs(const XrXirSourceRequest *request,
    const XrModuleOverlayInput *overlays, size_t count, const char *const *canonical, size_t module_count,
    XirModuleInputs *output, XrXirSourceDiagnostic *diagnostic) {
    return source_module_fingerprints(request, overlays, count, canonical, module_count, true, output, diagnostic);
}
XR_FUNC XrXirStatus xir_source_module_interface(const XrXirSourceRequest *request,
    const XrModuleOverlayInput *overlays, size_t count, const char *canonical, XrFingerprint *output,
    XrXirSourceDiagnostic *diagnostic) {
    if (!canonical || !*canonical || !output) return XR_XIR_BAD_STRUCTURE;
    XirModuleInputs inputs;
    XrXirStatus status = source_module_fingerprints(request, overlays, count, &canonical, 1, false, &inputs, diagnostic);
    if (status == XR_XIR_OK) *output = inputs.surface;
    return status;
}
XR_FUNC XrXirStatus xr_xir_compile_source_check_corpus(const XrXirSourceCorpusRequest *request,
    XrXirSourceResult *output, XrXirSourceDiagnostic *diagnostic, XrXirSourceFailure *failure) {
    SourceInput input = {.call_observations=true};
    if (request) input = (SourceInput){.call_observations=true,.overlays=request->overlays,
        .overlay_count=request->overlay_count, .included=request->included,
        .included_count=request->included_count};
    return source_check_input(request ? request->entry : NULL, input, output, diagnostic, failure);
}

XR_FUNC void xr_xir_compile_source_instance_constants_free(XirSourceInstanceConstants *result) {
    if (!result) return;
    xr_xir_compile_source_result_free(&result->source);
    xr_compile_resources_free(result->functions);*result=(XirSourceInstanceConstants){0};
}
XR_FUNC XrXirStatus xr_xir_compile_source_instance_constants(const XirSourceInstanceRequest *request,
    XirSourceInstanceConstants *output,XrXirSourceDiagnostic *diagnostic) {
    if (!request || !request->source || !xir_compile_context_valid(request->source->context) ||
        !request->selections || !request->count || request->count>request->source->context->limits.functions ||
        (request->text && (request->overlays || request->overlay_count)) ||
        !output || output->source.checked || output->source.snapshot || output->functions || output->count ||
        request->limits.steps>XR_XIR_CTFE_MAX_STEPS || request->limits.frame_bytes>XR_XIR_CTFE_MAX_FRAME_BYTES ||
        request->limits.output_bytes>XR_XIR_CTFE_MAX_OUTPUT_BYTES || request->call_depth>XR_XIR_CTFE_MAX_CALL_DEPTH) {
        if (diagnostic) *diagnostic=(XrXirSourceDiagnostic){.status=XR_XIR_BAD_STRUCTURE};
        return XR_XIR_BAD_STRUCTURE;
    }
    if (!xr_xir_target_is_host(&request->target) ||
        !xr_xir_target_equal(&request->target,&request->source->target)) {
        if (diagnostic) *diagnostic=(XrXirSourceDiagnostic){.status=XR_XIR_UNSUPPORTED};
        return XR_XIR_UNSUPPORTED;
    }
    XirSourceInstanceConstants result={0};XrXirStatus status=XR_XIR_OK;
    uint64_t bytes=(uint64_t)request->count*sizeof(*result.functions);
    if (bytes>SIZE_MAX) {
        if (diagnostic) *diagnostic=(XrXirSourceDiagnostic){.status=XR_XIR_BUDGET};
        return XR_XIR_BUDGET;
    }
    result.functions=xir_compile_calloc(request->source->context,request->count,sizeof(*result.functions),&status);
    if (!result.functions) {
        if (diagnostic) *diagnostic=(XrXirSourceDiagnostic){.status=status};
        return status;
    }
    SourceInstanceOperation operation={request,result.functions};
    SourceInput input={.supplied=request->text!=NULL,.text=request->text?*request->text:(XrXirSourceText){0},
        .overlays=request->overlays,.overlay_count=request->overlay_count,.instances=&operation};
    status=source_check_input(request->source,input,&result.source,diagnostic,NULL);

    if (status!=XR_XIR_OK) {
        xr_xir_compile_source_instance_constants_free(&result);
        if (diagnostic) diagnostic->status=status;
        return status;
    }
    result.count=request->count;*output=result;return XR_XIR_OK;
}

XR_FUNC XrXirStatus xr_xir_compile_prelude_library(const XrXirCompileContext *context,
    XrXirSourceResult *output,XrXirSourceDiagnostic *diagnostic) {
    if (!xir_compile_context_valid(context) || !output || output->checked || output->snapshot) {
        if (diagnostic) *diagnostic=(XrXirSourceDiagnostic){.status=XR_XIR_BAD_STRUCTURE};
        return XR_XIR_BAD_STRUCTURE;
    }
    XrCompilerSession *session=NULL;
    XrCompileResourceStatus opened=xr_compile_session_new(context->resources,&session);
    if (opened!=XR_COMPILE_RESOURCE_OK) {
        XrXirStatus status=xir_compile_resource_status(opened);
        if (diagnostic) *diagnostic=(XrXirSourceDiagnostic){.status=status};
        return status;
    }
    XrModuleIdentityAuthority authority={XR_MODULE_IDENTITY_STDLIB,"prelude",NULL};
    XrXirSourceRequest request={session,NULL,&authority,context,NULL,NULL,XR_XIR_LIBRARY,NULL, xr_xir_target_host()};
    size_t length=0;
    while (true) {

        if (!xir_prelude_source.text[length]) break;
        if (length==SIZE_MAX-1) {
            xr_compile_session_free(session);
            if (diagnostic) *diagnostic=(XrXirSourceDiagnostic){.status=XR_XIR_BUDGET};
            return XR_XIR_BUDGET;
        }
        ++length;
    }
    SourceInput input={.supplied=true,.text={XIR_PRELUDE_LOGICAL,xir_prelude_source.text,length},.prelude_factory=true};
    XrXirSourceResult result={0};
    XrXirStatus status=source_check_input(&request,input,&result,diagnostic,NULL);
    if (status==XR_XIR_OK) {
        bool admitted=false;
        status=library_prelude_module(xr_xir_compile_artifact_module(result.checked),0,&admitted,NULL);
        if (status==XR_XIR_OK && !admitted) status=XR_XIR_BAD_STRUCTURE;
    }
    if (diagnostic) diagnostic->status=status;
    xr_compile_session_free(session);
    if (status==XR_XIR_OK) { *output=result; return status; }
    xr_xir_compile_source_result_free(&result); return status;
}
#include "xxir_source_comptime_instances_input.inc.c"
