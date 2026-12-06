/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Ordinary closed record readers keep the real lexical construction together. */
static bool source_json_record_reader_body(SourceContext *ctx, AstNode *site, uint32_t function,
    const SourceJsonClassSchema *classes) {
    AstNode *propagation = source_alloc(ctx, 1, sizeof(*propagation));
    if (!propagation) return false;
    AstNode *call = site;
    if (site->type != AST_CALL_EXPR) {
        call = source_alloc(ctx, 1, sizeof(*call));
        if (!call) return false;
        *call = (AstNode){.type=AST_CALL_EXPR,.line=site->line,.column=site->column};
    }
    SourceComptimeScope saved = source_comptime_scope(ctx);
    SourceTaskScope *task_scope = ctx->task_scope;
    XrXirSourceDebugPoint debug_point = ctx->debug_point;
    uint32_t fresh_iterator = ctx->fresh_iterator;
    uint32_t debug_function = ctx->debug_function;
    bool debug_entry = ctx->debug_entry, debug_jump_entry = ctx->debug_jump_entry;
    ctx->function = function;
    ctx->locals = ctx->scope = NULL;
    ctx->facts = NULL;
    ctx->epochs = NULL;
    ctx->loop = NULL;
    ctx->task_scope = NULL;
    ctx->effect_argument = NULL;
    ctx->type_scope = (SourceTypeScope){0};
    ctx->depth = ctx->flow_alternatives = 0;
    ctx->returned = false;
    ctx->fresh_iterator = 0;
    ctx->debug_point = (XrXirSourceDebugPoint){0};
    ctx->debug_function = UINT32_MAX;
    ctx->debug_entry = ctx->debug_jump_entry = false;

    *propagation = (AstNode){.type=AST_TRY_EXPR,.line=site->line,.column=site->column,
        .as.try_expr={.mode=XR_TRY_PROPAGATE,.operand=call}};
    SourceExpressionPlan attempt = {.owner=function,.syntax=propagation};
    SourceExpressionPlan expression = {.owner=function,.syntax=call,.parent=&attempt};
    ctx->active_expression = &expression;
    const XrXirFunction *declaration = &ctx->functions[function];
    SourceValue formals[] = {{.id=0,.type=declaration->parameters[0]},
        {.id=1,.type=declaration->parameters[1]}};
    SourceDirectArguments input = {.values=formals,.count=2,.result=declaration->result};
    SourceValue result;
    bool ok = source_json_parse_record(ctx, site, &input, classes, &result) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_RETURN,.type=XR_XIR_UNIT,
            .args={result.id}}, NULL);
    ctx->returned = true;
    if (ok) ok = finish_body(ctx);
    source_comptime_restore(ctx, &saved);
    ctx->task_scope = task_scope;
    ctx->debug_point = debug_point;
    ctx->fresh_iterator = fresh_iterator;
    ctx->debug_function = debug_function;
    ctx->debug_entry = debug_entry;
    ctx->debug_jump_entry = debug_jump_entry;
    return ok;
}

static bool source_json_record_reader_for(SourceContext *ctx, AstNode *site, XrXirType result,
    uint32_t *output) {
    const bool derived = xr_xir_type_is_class(&ctx->types, result);
    if ((!derived && !xr_xir_type_is_struct(&ctx->types, result)) || xr_xir_type_span(&ctx->types, result) ||
        ctx->identities[ctx->function].nominal_owner)
        return source_fail(ctx, site, XR_XIR_BAD_TYPE, "JSON reader requires a closed nominal type in module scope");
    for (const SourceJsonRecordReader *known = ctx->json_record_readers; known; known = known->next) {
        if (!source_request_poll(ctx, site)) return false;
        if (known->result == result && known->module == ctx->module) {
            *output = known->function;
            return true;
        }
    }
    XrXirDeclarations declarations;
    XrXirModule module = source_module_view(ctx, &declarations);
    XrXirProofContext proof = {&module,{XR_XIR_CONTEXT_FUNCTION,ctx->function,0}};
    SourceJsonClassSchema *classes = NULL;
    if (derived) {
        if (!source_json_concrete_schema(ctx, site, result, &proof, &classes)) return false;
        if (!classes || classes->next || classes->plan.type != result)
            return source_fail(ctx, site, XR_XIR_UNSUPPORTED, "generic JSON class reader requires one concrete constructor");
    } else {
        XrXirStatus eligible = xr_xir_compile_type_markers_prove(&ctx->compile, &proof, result,
            XR_XIR_CONSTRAINT_JSON_DECODABLE);
        if (eligible != XR_XIR_OK)
            return source_fail(ctx, site, eligible, "JSON record reader requires an eligible Decodable struct");
    }
    if (ctx->function_count >= ctx->function_capacity)
        return source_fail(ctx, site, XR_XIR_BUDGET, "JSON record reader function budget exhausted");
    SourceJsonRecordReader *entry = source_alloc(ctx, 1, sizeof(*entry));
    AstNode *declaration = source_alloc(ctx, 1, sizeof(*declaration));
    char *name = source_alloc(ctx, 40, 1);
    XrXirLiteral *names = source_alloc(ctx, 2, sizeof(*names));
    XrXirType *parameters = source_alloc(ctx, 2, sizeof(*parameters));
    if (!entry || !declaration || !name || !names || !parameters) return false;
    uint32_t function = ctx->function_count++;
    if (source_format(ctx, name, 40, "$jsonRecordReader%u", function) != XR_DIAG_OK)
        return source_fail(ctx, site, XR_XIR_BUDGET, "JSON record reader name exhausted");
    const XrXirFunction *parser = &ctx->functions[ctx->json_parse.caller];
    parameters[0] = XR_XIR_STRING;
    parameters[1] = parser->parameters[1];
    ctx->functions[function] = (XrXirFunction){.name=name,.name_length=(uint32_t)source_text_size(ctx,name),
        .parameters=parameters,.parameter_count=2,.result=result,.error_type=parser->error_type};
    ctx->identities[function] = (XrXirFunctionIdentity){.module=ctx->module};
    /* This generated ordinary declaration supplies its own propagation scope. */
    *declaration = (AstNode){.type=AST_FUNCTION_DECL,.line=site->line,.column=site->column,
        .as.function_decl={.body=site}};
    ctx->bodies[function].node = declaration;
    ctx->bodies[function].module = ctx->module;
    names[0] = (XrXirLiteral){"text",4};
    names[1] = (XrXirLiteral){"unknown",7};
    ctx->bodies[function].call_parameter_names = names;
    ctx->bodies[function].call_parameter_namespace = true;
    if (!source_json_record_reader_body(ctx, site, function, classes)) return false;
    *entry = (SourceJsonRecordReader){ctx->json_record_readers,result,ctx->module,function};
    ctx->json_record_readers = entry;
    *output = function;
    return true;
}

static bool source_json_parse_closed_record(SourceContext *ctx, AstNode *site,
    const SourceDirectArguments *call, SourceValue *value) {
    uint32_t reader;
    XrHirBodySignature signature = {0};
    if (!source_json_record_reader_for(ctx, site, call->result, &reader) ||
        !source_json_record_call(ctx, site, reader, call->values, call->count, value, &signature)) return false;
    XrXirStatus status = xr_hir_body_json_record_arguments(ctx->typed_body, call->signature,
        signature, call->result, ctx->request);
    return status == XR_XIR_OK || source_fail(ctx, site, status, "JSON record reader lost its bound arguments");
}

static bool source_json_record_parameter(const SourceContext *ctx, uint32_t function) {
    const XrXirFunction *body = &ctx->functions[function];
    const XrXirGeneric *generic = &ctx->generics[function];
    return body->result == (XrXirType)XR_XIR_TYPE_PARAMETER_BASE && generic->parameter_count == 1 &&
        xr_xir_binder_kind(generic, 0) == XR_XIR_BINDER_TYPE && generic->constraints &&
        (generic->constraints[0].markers & XR_XIR_CONSTRAINT_JSON_DECODABLE);
}

typedef struct SourceJsonForwarderSearch {
    uint32_t *queue, *visited;
    uint8_t *known;
    uint32_t functions;
} SourceJsonForwarderSearch;

static bool source_json_record_forwarder(SourceContext *ctx, const XrXirDeclarations *declarations,
    SourceJsonForwarderSearch *search, uint32_t root) {
    enum {NO_READER = 1, READER = 2};
    if (root == ctx->json_parse.caller) return true;
    if (!source_json_record_parameter(ctx, root)) return false;
    if (!search->known) {
        search->known = source_alloc(ctx, search->functions, sizeof(*search->known));
        search->visited = source_alloc(ctx, search->functions, sizeof(*search->visited));
        search->queue = source_alloc(ctx, search->functions, sizeof(*search->queue));
        if (!search->known || !search->visited || !search->queue) return false;
        search->known[ctx->json_parse.caller] = READER;
    }
    if (search->known[root]) return search->known[root] == READER;
    /* A forwarded edge carries the same declaration-bound result parameter. */
    uint32_t count = 1, visit = root + 1;
    search->queue[0] = root;
    search->visited[root] = visit;
    const XrXirType parameter = (XrXirType)XR_XIR_TYPE_PARAMETER_BASE;
    for (uint32_t f = 0; f < count; ++f) {
        uint32_t function = search->queue[f];
        const XrXirFunction *body = &ctx->functions[function];
        const XrXirGeneric *generic = &ctx->generics[function];
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            if (!(i % 64) && !source_request_poll(ctx, NULL)) return false;
            const XrXirInstruction *op = &body->instructions[i];
            if ((op->op != XR_XIR_CALL && op->op != XR_XIR_INVOKE) || op->type != parameter ||
                op->type_arguments[1] != 1 || op->type_arguments[0] >= generic->argument_count ||
                generic->arguments[op->type_arguments[0]] != parameter || op->immediate < 0 ||
                (uint64_t)op->immediate >= search->functions) continue;
            uint32_t target = (uint32_t)op->immediate;
            if (!xr_xir_module_imports(declarations, declarations->functions[function].module,
                    declarations->functions[target].module)) continue;
            if (search->known[target] == READER) {
                search->known[root] = READER;
                return true;
            }
            if (!search->known[target] && search->visited[target] != visit && source_json_record_parameter(ctx, target)) {
                search->visited[target] = visit;
                search->queue[count++] = target;
            }
        }
    }
    for (uint32_t f = 0; f < count; ++f) search->known[search->queue[f]] = NO_READER;
    return false;
}

static bool source_prepare_generic_record_readers(SourceContext *ctx) {
    if (!ctx->json_parse_module || ctx->comptime_capacity || ctx->literal_definition) return true;
    const uint32_t callers = ctx->function_count;
    SourceJsonForwarderSearch search = {.functions=callers};
    for (uint32_t f = 0; f < callers; ++f) {
        if (!source_request_poll(ctx, NULL)) return false;
        if (ctx->bodies[f].checked_library || ctx->generics[f].parameter_count ||
            ctx->identities[f].nominal_owner) continue;
        uint32_t module_id = ctx->identities[f].module;
        AstNode *site = ctx->bodies[f].node;
        if (!site && module_id < (uint32_t)ctx->graph->spec_count && ctx->modules[module_id].initializer == f)
            site = ctx->graph->specs[module_id].ast;
        if (!site) continue;
        for (uint32_t i = 0; i < ctx->functions[f].instruction_count; ++i) {
            if (!(i % 64) && !source_request_poll(ctx, NULL)) return false;
            const XrXirInstruction call = ctx->functions[f].instructions[i];
            if ((call.op != XR_XIR_CALL && call.op != XR_XIR_INVOKE && call.op != XR_XIR_FUNCTION_REF) ||
                call.type_arguments[1] != 1 ||
                call.type_arguments[0] >= ctx->generics[f].argument_count ||
                call.immediate < 0 || (uint64_t)call.immediate >= callers) continue;
            const XrXirTypeNode *reference = call.op == XR_XIR_FUNCTION_REF ?
                xr_xir_callable_signature(&ctx->types, call.type) : NULL;
            XrXirType result = reference ? reference->result : call.type;
            bool derived = xr_xir_type_is_class(&ctx->types, result);
            if (!derived && !ctx->bodies[f].node) continue;
            if (ctx->generics[f].arguments[call.type_arguments[0]] != result ||
                (!derived && !xr_xir_type_is_struct(&ctx->types, result)) ||
                xr_xir_type_span(&ctx->types, result)) continue;
            const XrXirJsonRecordReader candidate = {ctx->identities[f].module, 0, result};
            XrXirDeclarations declarations;
            XrXirModule module = source_module_view(ctx, &declarations);
            if (!xir_json_record_reader_owns_result(&module, &candidate)) continue;
            if (derived) {
                if (call.op != XR_XIR_INVOKE || ctx->identities[call.immediate].module != candidate.module)
                    continue;
                XrXirStatus proof = xir_json_class_forwarder_prove(&ctx->compile, &module,
                    &ctx->json_parse, (uint32_t)call.immediate, ctx->request);
                if (proof == XR_XIR_UNSUPPORTED) continue;
                if (proof != XR_XIR_OK) return source_fail(ctx, site, proof, "cannot verify generic JSON class forwarding");
            } else if (!source_json_record_forwarder(ctx, &declarations, &search, (uint32_t)call.immediate)) {
                if (ctx->diagnostic.status != XR_XIR_OK) return false;
                continue;
            }
            uint32_t forwarding_module = declarations.functions[call.immediate].module;
            uint32_t parser_module = ctx->json_parse_module - 1, types_module = ctx->json_types_module - 1;
            if (!xr_xir_module_imports(&declarations, candidate.module, forwarding_module) ||
                !xr_xir_module_imports(&declarations, parser_module, types_module))
                return source_fail(ctx, site, XR_XIR_BAD_STRUCTURE,
                    "generic JSON record reader has no parser dependency");
            /* The selected forwarder already reaches these providers. Add
             * direct Checked edges for the generated scanner and signature. */
            if (!source_module_dependency(ctx, candidate.module, parser_module) ||
                !source_module_dependency(ctx, candidate.module, types_module)) return false;
            SourceComptimeScope saved = source_comptime_scope(ctx);
            ctx->function = f;
            ctx->module = candidate.module;
            uint32_t reader;
            bool ok = source_json_record_reader_for(ctx, site, result, &reader);
            source_comptime_restore(ctx, &saved);
            if (!ok) return false;
        }
    }
    if (search.known) {
        source_release_private(search.queue);
        source_release_private(search.visited);
        source_release_private(search.known);
    }
    return ctx->diagnostic.status == XR_XIR_OK;
}
