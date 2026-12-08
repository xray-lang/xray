/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Closed record readers keep exact construction within its declaration module. */
static bool source_json_record_reader_body(SourceContext *ctx, AstNode *site, uint32_t function,
    const SourceJsonClassSchema *classes, XrXirOp mode) {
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
    XrXirType nullable = mode == XR_XIR_INVOKE_JSON_PARSE ?
        xir_json_nullable_record_payload(&ctx->types, declaration->result) : XR_XIR_UNIT;
    XrXirType element = mode == XR_XIR_INVOKE_JSON_PARSE ?
        xir_json_lexical_record_array_element(&ctx->types, declaration->result) : XR_XIR_UNIT;
    XrXirType map_type = mode == XR_XIR_INVOKE_JSON_PARSE ?
        xir_json_record_map_payload(&ctx->types, declaration->result) : XR_XIR_UNIT;
    XrXirType map = xir_json_record_map_element(&ctx->types, map_type);
    XrXirType target = xr_xir_op_json_materialized_decode(mode) ?
        xr_xir_nullable_element(&ctx->types, declaration->result) : XR_XIR_UNIT;
    XrXirType scalar_tree = mode == XR_XIR_INVOKE_JSON_PARSE ?
        xir_json_scalar_tree_payload(&ctx->types, declaration->result) : XR_XIR_UNIT;
    XrXirType array = xir_json_materialized_array_payload(&ctx->types, target);
    /* Arrays have no object-field policy. The ordinary call still evaluates its arguments. */
    bool direct_array = xir_json_direct_materialized_array(&ctx->types, target);
    const SourceValue *policy = array && !xir_json_scalar_map_array_element(&ctx->types, array) ? NULL : &formals[1];
    bool decoded = array && mode == XR_XIR_JSON_DECODE_OBJECT ?
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_NONE,.type=declaration->result}, &result) :
        target ? source_json_decode_checked(ctx, site, target, formals[0], policy,
            direct_array, true, &result) :
        mode == XR_XIR_JSON_PARSE_WITH_REST ? source_json_parse_rest_value(ctx, site,
            xir_json_with_rest_payload(&ctx->types, declaration->result), declaration->result, formals, classes, &result) :
        nullable ? source_json_parse_optional_record(ctx, site, &input, classes, nullable, &result) :
        map && map_type != declaration->result ? source_json_parse_optional_collection(ctx, site, &input, map_type, map, &result) :
        element || map ? source_json_parse_record_collection(ctx, site, &input, element ? element : map,
            map != XR_XIR_UNIT, classes, &result) :
        scalar_tree ? (scalar_tree == declaration->result ? source_json_parse_nested_array(ctx, site, &input, &result) :
            source_json_parse_optional_collection(ctx, site, &input, scalar_tree, XR_XIR_UNIT, &result)) :
            source_json_parse_record(ctx, site, &input, classes, &result);
    bool ok = decoded &&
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
    XrXirOp mode, uint32_t *output) {
    const bool materialized = xr_xir_op_json_materialized_decode(mode);
    const bool rest = mode == XR_XIR_JSON_PARSE_WITH_REST;
    XrXirType nullable = (mode == XR_XIR_INVOKE_JSON_PARSE || materialized) ?
        xir_json_nullable_record_payload(&ctx->types, result) : XR_XIR_UNIT;
    XrXirType element = mode == XR_XIR_INVOKE_JSON_PARSE ? xir_json_lexical_record_array_element(&ctx->types, result) :
        mode == XR_XIR_JSON_DECODE_VALUE ? xir_json_class_array_element(&ctx->types, result) : XR_XIR_UNIT;
    XrXirType map_type = (mode == XR_XIR_INVOKE_JSON_PARSE || materialized) ?
        xir_json_record_map_payload(&ctx->types, result) : XR_XIR_UNIT;
    XrXirType map = xir_json_record_map_element(&ctx->types, map_type);
    XrXirType collection = element ? element : map;
    XrXirType schema = nullable ? nullable : collection ? collection : result;
    const bool derived = xr_xir_type_is_class(&ctx->types, schema);
    const bool parser_array = ctx->module + 1 == ctx->json_parse_module &&
        (materialized ? xir_json_materialized_array_payload(&ctx->types, result) :
            mode == XR_XIR_INVOKE_JSON_PARSE ? xir_json_scalar_tree_payload(&ctx->types, result) : XR_XIR_UNIT);
    if ((!parser_array && (!derived || (materialized && !element)) && !xr_xir_type_is_struct(&ctx->types, schema)) ||
        xr_xir_type_span(&ctx->types, result) ||
        ctx->identities[ctx->function].nominal_owner)
        return source_fail(ctx, site, XR_XIR_BAD_TYPE, "JSON reader requires a closed nominal type in module scope");
    XrXirType input = XR_XIR_STRING, output_type = result;
    if (materialized) {
        input = XR_XIR_JSON_VALUE;
        if ((mode == XR_XIR_JSON_DECODE_OBJECT && !source_json_object_type(ctx, &input)) ||
            !source_nullable_type(ctx, result, &output_type)) return false;
    } else if (rest) {
        /* The generated reader binds the canonical declaration, not source syntax. */
        SourceName *wrapper = source_json_declaration(ctx, ctx->json_types_module, "WithRest");
        if (!wrapper || wrapper->kind != SOURCE_NOMINAL)
            return source_fail(ctx, site, XR_XIR_BAD_STRUCTURE, "JSON reader requires its WithRest declaration");
        XrXirType *argument = source_alloc(ctx, 1, sizeof(*argument));
        if (!argument) return false;
        *argument = result;
        if (!source_intern_type(ctx, (XrXirTypeNode){.kind=XR_XIR_TYPE_NOMINAL,
                .nominal={.declaration=wrapper->index,.arguments=argument,.argument_count=1}}, &output_type)) return false;
        if (xir_json_with_rest_payload(&ctx->types, output_type) != result)
            return source_fail(ctx, site, XR_XIR_BAD_STRUCTURE, "JSON reader requires its exact WithRest layout");
    }
    for (const SourceJsonRecordReader *known = ctx->json_record_readers; known; known = known->next) {
        if (!source_request_poll(ctx, site)) return false;
        if (known->result == schema && known->module == ctx->module &&
            ctx->functions[known->function].parameters[0] == input &&
            ctx->functions[known->function].result == output_type) {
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
        if (!classes)
            return source_fail(ctx, site, XR_XIR_BAD_STRUCTURE, "generic JSON class reader lost its constructor schema");
        if (rest && classes->next)
            return source_fail(ctx, site, XR_XIR_UNSUPPORTED,
                "generic JSON.parseWithRest cannot yet validate nested class constructors");
        if (element) {
            XrHirNominalShape shape = {0};
            XrHirNominalInfo info = {0};
            if (!source_hir_nominal_shape(ctx, site, schema, &shape, &info)) return false;
            for (uint32_t f = 0; f < info.count; ++f) {
                XrHirNominalField field;
                if (!source_request_poll(ctx, site) ||
                    !source_hir_nominal_field(ctx, site, shape, f, &field)) return false;
                if (!xr_xir_json_implicit_scalar(field.type) &&
                    !xr_xir_json_scalar_array_element(&ctx->types, field.type))
                    return source_fail(ctx, site, XR_XIR_UNSUPPORTED,
                        "generic JSON class array field has no verified reader");
            }
        }
    } else {
        XrXirStatus eligible = xr_xir_compile_type_markers_prove(&ctx->compile, &proof, schema,
            XR_XIR_CONSTRAINT_JSON_DECODABLE);
        if (eligible != XR_XIR_OK)
            return source_fail(ctx, site, eligible, "JSON record reader requires an eligible Decodable struct");
        if (!materialized && collection && !source_json_concrete_schema(ctx, site, result, &proof, &classes)) return false;
        if (!materialized && collection && classes)
            return source_fail(ctx, site, XR_XIR_UNSUPPORTED, "JSON record collections require struct fields without class constructors");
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
    const char *format = materialized ? "$jsonValueDecoder%u" : rest ? "$jsonRestReader%u" :
        parser_array ? "$jsonScalarArrayReader%u" : "$jsonRecordReader%u";
    if (source_format(ctx, name, 40, format, function) != XR_DIAG_OK)
        return source_fail(ctx, site, XR_XIR_BUDGET, "JSON record reader name exhausted");
    const XrXirFunction *parser = &ctx->functions[ctx->json_parse.caller];
    parameters[0] = input;
    parameters[1] = parser->parameters[1];
    ctx->functions[function] = (XrXirFunction){.name=name,.name_length=(uint32_t)source_text_size(ctx,name),
        .parameters=parameters,.parameter_count=2,.result=output_type,
        .error_type=materialized || rest ? XR_XIR_NEVER : parser->error_type};
    ctx->identities[function] = (XrXirFunctionIdentity){.module=ctx->module};
    /* This generated ordinary declaration supplies its own propagation scope. */
    *declaration = (AstNode){.type=AST_FUNCTION_DECL,.line=site->line,.column=site->column,
        .as.function_decl={.body=site}};
    ctx->bodies[function].node = declaration;
    ctx->bodies[function].module = ctx->module;
    names[0] = materialized ? (XrXirLiteral){"value",5} : (XrXirLiteral){"text",4};
    names[1] = (XrXirLiteral){"unknown",7};
    ctx->bodies[function].call_parameter_names = names;
    ctx->bodies[function].call_parameter_namespace = true;
    if (!source_json_record_reader_body(ctx, site, function, classes, mode)) return false;
    *entry = (SourceJsonRecordReader){ctx->json_record_readers,schema,ctx->module,function};
    ctx->json_record_readers = entry;
    *output = function;
    return true;
}

static bool source_json_parse_closed_record(SourceContext *ctx, AstNode *site,
    const SourceDirectArguments *call, SourceValue *value) {
    uint32_t reader;
    XrHirBodySignature signature = {0};
    if (!source_json_record_reader_for(ctx, site, call->result, XR_XIR_INVOKE_JSON_PARSE, &reader) ||
        !source_json_record_call(ctx, site, reader, call->values, call->count, value, &signature)) return false;
    XrXirStatus status = xr_hir_body_json_record_arguments(ctx->typed_body, call->signature,
        signature, call->result, ctx->request);
    return status == XR_XIR_OK || source_fail(ctx, site, status, "JSON record reader lost its bound arguments");
}

typedef struct SourceJsonForwarderSearch {
    uint32_t *queue, *visited;
    uint8_t *known;
    uint32_t functions;
} SourceJsonForwarderSearch;

static bool source_json_record_forwarder(SourceContext *ctx, const XrXirModule *module,
    SourceJsonForwarderSearch *search, uint32_t root) {
    enum {NO_READER = 1, READER = 2};
    if (root == ctx->json_parse.caller) return true;
    if (xir_json_forwarder_result_parameter(module, root) == UINT32_MAX) return false;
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
    const XrXirDeclarations *declarations = module->declarations;
    for (uint32_t f = 0; f < count; ++f) {
        uint32_t function = search->queue[f];
        const XrXirFunction *body = &ctx->functions[function];
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            if (!(i % 64) && !source_request_poll(ctx, NULL)) return false;
            const XrXirInstruction *op = &body->instructions[i];
            if ((op->op != XR_XIR_CALL && op->op != XR_XIR_INVOKE) || op->type != body->result ||
                op->immediate < 0 || (uint64_t)op->immediate >= search->functions) continue;
            uint32_t target = (uint32_t)op->immediate;
            uint32_t slot = xir_json_forwarder_result_parameter(module, target);
            XrXirType argument;
            if (!xir_json_forwarder_argument(module, function, op, slot, &argument) || argument != body->result)
                continue;
            if (!xr_xir_module_imports(declarations, declarations->functions[function].module,
                    declarations->functions[target].module)) continue;
            if (search->known[target] == READER) {
                search->known[root] = READER;
                return true;
            }
            if (!search->known[target] && search->visited[target] != visit) {
                search->visited[target] = visit;
                search->queue[count++] = target;
            }
        }
    }
    for (uint32_t f = 0; f < count; ++f) search->known[search->queue[f]] = NO_READER;
    return false;
}

enum { SOURCE_JSON_OBJECT_READ = 1, SOURCE_JSON_VALUE_READ = 2, SOURCE_JSON_LEXICAL_READ = 4, SOURCE_JSON_REST_READ = 8 };

typedef struct SourceJsonBinderUse {
    uint32_t function, parameter;
} SourceJsonBinderUse;

typedef struct SourceJsonBinderSearch {
    uint32_t functions, *offsets, *visited;
    uint8_t *known;
    SourceJsonBinderUse *queue;
} SourceJsonBinderSearch;

static bool source_json_decodable_binder(const XrXirGeneric *generic, uint32_t slot) {
    return slot < generic->parameter_count && xr_xir_binder_kind(generic, slot) == XR_XIR_BINDER_TYPE &&
        generic->constraints && (generic->constraints[slot].markers & XR_XIR_CONSTRAINT_JSON_DECODABLE);
}

static const XrXirType *source_json_bound_call(const SourceContext *ctx, uint32_t caller,
    const XrXirInstruction *call, uint32_t functions) {
    if ((call->op != XR_XIR_CALL && call->op != XR_XIR_INVOKE && call->op != XR_XIR_FUNCTION_REF) ||
        !call->type_arguments[1] || call->immediate < 0 || (uint64_t)call->immediate >= functions ||
        call->type_arguments[1] != ctx->generics[call->immediate].parameter_count) return NULL;
    const XrXirGeneric *generic = &ctx->generics[caller];
    uint32_t first = call->type_arguments[0];
    if (!generic->arguments || first > generic->argument_count ||
        call->type_arguments[1] > generic->argument_count - first) return NULL;
    return generic->arguments + first;
}

static bool source_json_binder_search_start(SourceContext *ctx, SourceJsonBinderSearch *search) {
    if (search->offsets) return true;
    search->offsets = source_alloc(ctx, search->functions, sizeof(*search->offsets));
    if (!search->offsets) return false;
    uint32_t total = 0;
    for (uint32_t f = 0; f < search->functions; ++f) {
        if (!(f % 64) && !source_request_poll(ctx, NULL)) return false;
        search->offsets[f] = total;
        if (ctx->generics[f].parameter_count > UINT32_MAX - total)
            return source_fail(ctx, NULL, XR_XIR_OVERFLOW, "JSON reader binder inventory exceeds its limit");
        total += ctx->generics[f].parameter_count;
    }
    search->visited = source_alloc(ctx, total, sizeof(*search->visited));
    search->known = source_alloc(ctx, total, sizeof(*search->known));
    search->queue = source_alloc(ctx, total, sizeof(*search->queue));
    return search->visited && search->known && search->queue;
}

/* A closed argument needs a reader only if an authenticated operation consumes
 * that declaration's binder. Each (function, binder) is visited at most once
 * per query, including recursion and forwarding to a different parameter slot. */
static bool source_json_binder_reads(SourceContext *ctx, const XrXirDeclarations *declarations,
    SourceJsonBinderSearch *search, SourceJsonBinderUse root, unsigned *readers) {
    enum { ALL_MATERIALIZED = SOURCE_JSON_OBJECT_READ | SOURCE_JSON_VALUE_READ, KNOWN = 4 };
    if (!source_json_binder_search_start(ctx, search)) return false;
    uint32_t key = search->offsets[root.function] + root.parameter;
    if (search->known[key] & KNOWN) {
        *readers = search->known[key] & ALL_MATERIALIZED;
        return true;
    }
    uint32_t length = 1, visit = key + 1;
    unsigned found = 0;
    search->visited[key] = visit;
    search->queue[0] = root;
    for (uint32_t n = 0; n < length && found != ALL_MATERIALIZED; ++n) {
        const SourceJsonBinderUse use = search->queue[n];
        uint32_t current = search->offsets[use.function] + use.parameter;
        if (search->known[current] & KNOWN) {
            found |= search->known[current] & ALL_MATERIALIZED;
            continue;
        }
        const XrXirFunction *body = &ctx->functions[use.function];
        const XrXirType parameter = (XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + use.parameter);
        for (uint32_t i = 0; i < body->instruction_count && found != ALL_MATERIALIZED; ++i) {
            if (!(i % 64) && !source_request_poll(ctx, NULL)) return false;
            const XrXirInstruction *op = &body->instructions[i];
            if (xr_xir_op_json_materialized_decode(op->op) &&
                xr_xir_nullable_element(&ctx->types, op->type) == parameter) {
                found |= op->op == XR_XIR_JSON_DECODE_OBJECT ? SOURCE_JSON_OBJECT_READ : SOURCE_JSON_VALUE_READ;
                continue;
            }
            const XrXirType *arguments = source_json_bound_call(ctx, use.function, op, search->functions);
            if (!arguments) continue;
            uint32_t target = (uint32_t)op->immediate;
            if (!xr_xir_module_imports(declarations, declarations->functions[use.function].module,
                    declarations->functions[target].module)) continue;
            const XrXirGeneric *generic = &ctx->generics[target];
            for (uint32_t p = 0; p < generic->parameter_count; ++p) {
                if (!(p % 64) && !source_request_poll(ctx, NULL)) return false;
                uint32_t next = search->offsets[target] + p;
                if (arguments[p] != parameter || search->visited[next] == visit ||
                    !source_json_decodable_binder(generic, p)) continue;
                search->visited[next] = visit;
                search->queue[length++] = (SourceJsonBinderUse){target,p};
            }
        }
    }
    search->known[key] = (uint8_t)(found | KNOWN);
    *readers = found;
    return true;
}

static bool source_json_prepare_reader(SourceContext *ctx, const XrXirDeclarations *declarations,
    AstNode *site, uint32_t caller, uint32_t target, const XrXirJsonRecordReader *candidate, unsigned modes) {
    uint32_t parser_module = ctx->json_parse_module - 1, types_module = ctx->json_types_module - 1;
    uint32_t requester = declarations->functions[caller].module;
    if (!xr_xir_module_imports(declarations, requester, declarations->functions[target].module) ||
        !xr_xir_module_imports(declarations, requester, candidate->module) ||
        !xr_xir_module_imports(declarations, parser_module, types_module))
        return source_fail(ctx, site, XR_XIR_BAD_STRUCTURE, "generic JSON record reader has no parser dependency");
    /* The selected forwarder already reaches these providers. Add direct
     * Checked dependencies for the generated reader and its signature. */
    if ((candidate->module != parser_module && !source_module_dependency(ctx, candidate->module, parser_module)) ||
        !source_module_dependency(ctx, candidate->module, types_module)) return false;
    if ((modes & SOURCE_JSON_REST_READ) && (!ctx->json_rest_module ||
        !source_module_dependency(ctx, candidate->module, ctx->json_rest_module - 1))) return false;
    SourceComptimeScope saved = source_comptime_scope(ctx);
    ctx->function = caller;
    ctx->module = candidate->module;
    uint32_t reader;
    bool ok = (!(modes & SOURCE_JSON_LEXICAL_READ) || source_json_record_reader_for(ctx, site,
        candidate->result, XR_XIR_INVOKE_JSON_PARSE, &reader)) &&
        (!(modes & SOURCE_JSON_REST_READ) || source_json_record_reader_for(ctx, site,
        candidate->result, XR_XIR_JSON_PARSE_WITH_REST, &reader)) &&
        (!(modes & SOURCE_JSON_OBJECT_READ) || source_json_record_reader_for(ctx, site,
        candidate->result, XR_XIR_JSON_DECODE_OBJECT, &reader)) &&
        (!(modes & SOURCE_JSON_VALUE_READ) || source_json_record_reader_for(ctx, site,
        candidate->result, XR_XIR_JSON_DECODE_VALUE, &reader));
    source_comptime_restore(ctx, &saved);
    return ok;
}

/* A collection has no nominal owner. Its exact worker belongs to the
 * canonical JSON parser's module. */
static bool source_json_prepare_scalar_tree(SourceContext *ctx, AstNode *site, uint32_t caller, XrXirType result,
    unsigned modes) {
    SourceComptimeScope saved = source_comptime_scope(ctx);
    ctx->function = caller;
    ctx->module = ctx->json_parse_module - 1;
    uint32_t reader;
    bool ok = (!(modes & SOURCE_JSON_LEXICAL_READ) || source_json_record_reader_for(ctx, site, result, XR_XIR_INVOKE_JSON_PARSE, &reader)) &&
        (!(modes & SOURCE_JSON_OBJECT_READ) || source_json_record_reader_for(ctx, site, result, XR_XIR_JSON_DECODE_OBJECT, &reader)) &&
        (!(modes & SOURCE_JSON_VALUE_READ) || source_json_record_reader_for(ctx, site, result, XR_XIR_JSON_DECODE_VALUE, &reader));
    source_comptime_restore(ctx, &saved);
    return ok;
}

static bool source_prepare_generic_record_readers(SourceContext *ctx) {
    if (!ctx->json_parse_module || ctx->comptime_capacity || ctx->literal_definition) return true;
    const uint32_t callers = ctx->function_count;
    SourceJsonForwarderSearch lexical = {.functions=callers};
    SourceJsonBinderSearch materialized = {.functions=callers};
    for (uint32_t f = 0; f < callers; ++f) {
        if (!source_request_poll(ctx, NULL)) return false;
        if (ctx->bodies[f].checked_library || ctx->generics[f].parameter_count || ctx->identities[f].nominal_owner) continue;
        uint32_t module_id = ctx->identities[f].module;
        AstNode *site = ctx->bodies[f].node;
        if (!site && module_id < (uint32_t)ctx->graph->spec_count && ctx->modules[module_id].initializer == f)
            site = ctx->graph->specs[module_id].ast;
        if (!site) continue;
        for (uint32_t i = 0; i < ctx->functions[f].instruction_count; ++i) {
            if (!(i % 64) && !source_request_poll(ctx, NULL)) return false;
            const XrXirInstruction call = ctx->functions[f].instructions[i];
            const XrXirType *arguments = source_json_bound_call(ctx, f, &call, callers);
            if (!arguments) continue;
            uint32_t target = (uint32_t)call.immediate;
            const XrXirGeneric *generic = &ctx->generics[target];
            const XrXirTypeNode *reference = call.op == XR_XIR_FUNCTION_REF ?
                xr_xir_callable_signature(&ctx->types, call.type) : NULL;
            XrXirType returned = reference ? reference->result : call.type;
            for (uint32_t slot = 0; slot < generic->parameter_count; ++slot) {
                if (!(slot % 64) && !source_request_poll(ctx, NULL)) return false;
                if (!source_json_decodable_binder(generic, slot)) continue;
                XrXirType result = arguments[slot];
                if (xir_json_materialized_array_payload(&ctx->types, result)) {
                    XrXirDeclarations declarations;
                    XrXirModule module = source_module_view(ctx, &declarations);
                    if (!xr_xir_module_imports(&declarations, module_id, ctx->identities[target].module)) continue;
                    unsigned modes = 0;
                    if (!source_json_binder_reads(ctx, &declarations, &materialized,
                            (SourceJsonBinderUse){target,slot}, &modes)) return false;
                    if (xir_json_scalar_tree_payload(&ctx->types, result) && returned == result &&
                        xir_json_forwarder_result_parameter(&module, target) == slot &&
                        source_json_record_forwarder(ctx, &module, &lexical, target)) modes |= SOURCE_JSON_LEXICAL_READ;
                    if (modes && !source_json_prepare_scalar_tree(ctx, site, f, result, modes)) return false;
                    continue;
                }
                XrXirType nullable = xir_json_nullable_record_payload(&ctx->types, result);
                XrXirType array = xir_json_lexical_record_array_element(&ctx->types, result);
                XrXirType collection = array ? array :
                    xir_json_record_map_element(&ctx->types, xir_json_record_map_payload(&ctx->types, result));
                XrXirType schema = nullable ? nullable : collection ? collection : result;
                bool derived = xr_xir_type_is_class(&ctx->types, schema);
                if ((!derived && !xr_xir_type_is_struct(&ctx->types, schema)) || xr_xir_type_span(&ctx->types, result)) continue;
                XrXirJsonRecordReader candidate = {module_id,0,result};
                XrXirJsonRecordReader owner = {module_id,0,schema};
                XrXirDeclarations declarations;
                XrXirModule module = source_module_view(ctx, &declarations);
                bool rest = !nullable && !collection && xir_json_with_rest_payload(&ctx->types, returned) == result &&
                    xir_json_rest_forwarder_parameter(&module, target) == slot && xir_json_rest_forwarder_body(&module, target);
                bool lexical_reader = !derived && returned == result &&
                    xir_json_forwarder_result_parameter(&module, target) == slot &&
                    source_json_record_forwarder(ctx, &module, &lexical, target);
                bool owns = xir_json_record_reader_owns_result(&module, &owner);
                bool target_checked = ctx->bodies[target].checked_library;
                const XrXirFunctionIdentity *target_identity = &ctx->identities[target];
                const XrXirJsonRecordReader provider = {target_identity->module,0,schema};
                const XrXirTypeNode *nominal = xr_xir_type_node(&ctx->types, schema);
                /* Public imported readers use the bound operation and the schema of
                 * the same declaration owner. */
                bool same_public_provider = !owns && target_identity->exported &&
                    xr_xir_module_imports(&declarations, module_id, provider.module) &&
                    xir_json_record_reader_owns_result(&module, &provider) &&
                    ctx->types.nominals->declarations[nominal->nominal.declaration].exported;
                unsigned modes = 0;
                if (!derived && !array && target != ctx->json_parse.caller &&
                    (owns || same_public_provider || (nullable && !target_checked)) &&
                    !source_json_binder_reads(ctx, &declarations, &materialized,
                        (SourceJsonBinderUse){target,slot}, &modes)) return false;
                if (returned == result && derived && call.op == XR_XIR_INVOKE &&
                    xir_json_class_forwarder_result_parameter(&module, target) == slot) {
                    uint32_t reader_owner = array ? source_json_public_nominal_owner(ctx, &module, schema, module_id) :
                        owns && target_identity->module == module_id ? module_id : UINT32_MAX;
                    if (reader_owner != UINT32_MAX) {
                        XrXirStatus proof = xir_json_class_forwarder_prove(&ctx->compile, &module,
                            &ctx->json_parse, target, ctx->request);
                        if (proof == XR_XIR_OK) {
                            candidate.module = reader_owner;
                            if (!source_json_prepare_reader(ctx, &declarations, site, f, target, &candidate,
                                    SOURCE_JSON_LEXICAL_READ)) return false;
                            continue;
                        }
                        if (proof != XR_XIR_UNSUPPORTED)
                            return source_fail(ctx, site, proof, "cannot verify generic JSON class forwarding");
                    }
                }
                if (derived && array && xr_xir_nullable_element(&ctx->types, returned) == result &&
                    xir_json_class_materialized_parameter(&module, target) == slot &&
                    xir_json_class_materialized_forwarder(&module, target)) {
                    uint32_t reader_owner = source_json_public_nominal_owner(ctx, &module, schema, module_id);
                    if (reader_owner != UINT32_MAX) {
                        candidate.module = reader_owner;
                        if (!source_json_prepare_reader(ctx, &declarations, site, f, target, &candidate,
                                SOURCE_JSON_VALUE_READ)) return false;
                        continue;
                    }
                }
                if (!owns) {
                    /* The consumer imports both declarations. The reader uses the nominal
                     * module's schema and does not depend on the forwarding module. */
                    if (lexical_reader && !nullable && !collection && target_identity->exported &&
                        xr_xir_module_imports(&declarations, module_id, target_identity->module)) {
                        uint32_t reader_owner = source_json_public_nominal_owner(ctx, &module, schema, module_id);
                        if (reader_owner != UINT32_MAX) {
                            XrXirJsonRecordReader reader = {reader_owner, 0, result};
                            if (!source_json_prepare_reader(ctx, &declarations, site, f, target, &reader,
                                    SOURCE_JSON_LEXICAL_READ)) return false;
                        }
                    }
                    if (rest && (!target_checked || same_public_provider)) modes |= SOURCE_JSON_REST_READ;
                    if (lexical_reader && (nullable || collection) && (!target_checked || (collection && same_public_provider)))
                        modes |= SOURCE_JSON_LEXICAL_READ;
                    if (!modes) continue;
                    candidate.module = provider.module;
                    if (xir_json_record_reader_owns_result(&module, &provider) &&
                        !source_json_prepare_reader(ctx, &declarations, site, f, target, &candidate, modes))
                        return false;
                    continue;
                }

                if (rest) modes |= SOURCE_JSON_REST_READ;
                if (lexical_reader) modes |= SOURCE_JSON_LEXICAL_READ;
                if (ctx->diagnostic.status != XR_XIR_OK || (modes && !source_json_prepare_reader(ctx, &declarations,
                        site, f, target, &candidate, modes))) return false;
            }
        }
    }
    if (lexical.known) {
        source_release_private(lexical.queue);
        source_release_private(lexical.visited);
        source_release_private(lexical.known);
    }
    if (materialized.offsets) {
        source_release_private(materialized.queue);
        source_release_private(materialized.visited);
        source_release_private(materialized.known);
        source_release_private(materialized.offsets);
    }
    return ctx->diagnostic.status == XR_XIR_OK;
}
