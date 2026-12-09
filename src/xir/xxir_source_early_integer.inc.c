/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * A tuple field type or array layout can require a closed integer before the
 * surrounding body is typed. Compile its prerequisites through ordinary Source
 * and the bounded CTFE service, without executing the module initializer. */
typedef struct SourceIntegerInputs {
    SourceContext *ctx;
    ProgramNode program;
    bool *included;
    AstNode **pending;
    int count;
    const ClassDeclNode *nominal;
    AstNode **members;
    bool *selected;
    int nominal_index;
    unsigned depth;
} SourceIntegerInputs;

static bool source_integer_input_node(AstNode *node, void *opaque);

static bool source_integer_input_name(void *opaque, const char *name) {
    SourceIntegerInputs *inputs = opaque;
    if (!name) return true;
    for (int i = 0; i < inputs->program.count; ++i) {
        if ((i & 63) == 0 && !source_request_poll(inputs->ctx, NULL)) return false;
        if (inputs->included[i]) continue;
        AstNode *candidate = inputs->program.statements[i];
        const char *declared = NULL;
        switch (candidate->type) {
        case AST_FUNCTION_DECL: declared = candidate->as.function_decl.name; break;
        case AST_VAR_DECL: case AST_CONST_DECL: declared = candidate->as.var_decl.name; break;
        case AST_CLASS_DECL: declared = candidate->as.class_decl.name; break;
        case AST_STRUCT_DECL: declared = candidate->as.struct_decl.name; break;
        case AST_ENUM_DECL: declared = candidate->as.enum_decl.name; break;
        case AST_INTERFACE_DECL: declared = candidate->as.interface_decl.name; break;
        case AST_TYPE_ALIAS: declared = candidate->as.type_alias.name; break;
        default: break;
        }
        if (declared && source_text_same(inputs->ctx, candidate, name, declared)) {
            inputs->included[i] = true;
            inputs->pending[inputs->count++] = candidate;
            break;
        }
    }
    return inputs->ctx->diagnostic.status == XR_XIR_OK;
}

static bool source_integer_input_type(const XrTypeRef *type, void *opaque) {
    SourceIntegerInputs *inputs = opaque;
    if (!type) return true;
    if (inputs->depth >= 128 || !source_request_poll(inputs->ctx, NULL))
        return source_fail(inputs->ctx, NULL, XR_XIR_BUDGET, "static integer type dependency depth exceeded");
    ++inputs->depth;
    SourceCaptureScan names = {.ctx=inputs->ctx,.root=type->fixed_length_expr,
        .free_name=source_integer_input_name,.free_name_owner=inputs};
    bool ok = capture_scan(type->fixed_length_expr, &names) && source_integer_input_name(inputs, type->name) &&
        source_integer_input_node(type->fixed_length_expr, inputs);
    for (int i = 0; ok && i < type->nchildren; ++i)
        ok = source_integer_input_type(type->children[i], inputs);
    --inputs->depth;
    return ok;
}

static bool source_integer_input_node(AstNode *node, void *opaque) {
    SourceIntegerInputs *inputs = opaque;
    if (!node) return true;
    if (inputs->depth >= 128 || !source_request_poll(inputs->ctx, node))
        return source_fail(inputs->ctx, node, XR_XIR_BUDGET, "static integer dependency depth exceeded");
    const char *member = node->type == AST_MEMBER_ACCESS ? node->as.member_access.name :
        node->type == AST_ENUM_ACCESS ? node->as.enum_access.member_name : NULL;
    if (member && inputs->nominal) {
        for (int i = 0; i < inputs->nominal->method_count; ++i) {
            if ((i & 63) == 0 && !source_request_poll(inputs->ctx, node)) return false;
            AstNode *decl = inputs->members[i];
            if (!inputs->selected[i] && source_text_same(inputs->ctx, node, decl->as.method_decl.name, member)) {
                inputs->selected[i] = true;
                inputs->pending[inputs->count++] = decl;
            }
        }
    }
    const char *name = NULL;
    switch (node->type) {
    case AST_NEW_EXPR: name = node->as.new_expr.class_name; break;
    case AST_STRUCT_LITERAL: name = node->as.struct_literal.struct_name; break;
    case AST_ENUM_ACCESS: name = node->as.enum_access.enum_name; break;
    case AST_CLASS_DECL: name = node->as.class_decl.super_name; break;
    default: break;
    }
    if (!source_integer_input_name(inputs, name)) return false;
    ++inputs->depth;
    bool ok = xr_ast_for_each_type_ref(node, source_integer_input_type, inputs) &&
        xr_ast_for_each_child(node, source_integer_input_node, inputs);
    --inputs->depth;
    return ok;
}

/* When the operand calls a sibling on its own nominal type, type the
 * operand with the same private access. A fresh helper excludes the enclosing
 * method's circular field demand. All retained methods keep their real bodies.
 * Inherited protocols and implicit method contracts require their
 * complete inventories and are left to ordinary declaration checking. */
static AstNode *source_integer_nominal_entry(SourceIntegerInputs *inputs, int index,
    AstNode *decl, AstNode *owner, AstNode *entry) {
    SourceContext *stage = inputs->ctx;
    if (!owner || owner->type != AST_METHOD_DECL ||
        (decl->type != AST_CLASS_DECL && decl->type != AST_STRUCT_DECL)) return decl;
    const ClassDeclNode *nominal = &decl->as.class_decl;
    const MethodDeclNode *method = &owner->as.method_decl;
    if (nominal->interface_count || method->is_override || (nominal->super_name && method->is_constructor) ||
        method->is_static_constructor || method->is_operator || method->is_getter || method->is_setter)
        return decl;
    int ordinal = 0;
    while (ordinal < nominal->method_count && nominal->methods[ordinal] != owner) {
        if ((ordinal & 63) == 0 && !source_request_poll(stage, owner)) return NULL;
        ++ordinal;
    }
    if (ordinal == nominal->method_count) return decl;
    AstNode *copy = source_alloc(stage, 1, sizeof(*copy));
    AstNode *helper = source_alloc(stage, 1, sizeof(*helper));
    AstNode *body = source_alloc(stage, 1, sizeof(*body));
    AstNode **methods = source_alloc(stage, (size_t)nominal->method_count, sizeof(*methods));
    AstNode **statements = source_alloc(stage, 1, sizeof(*statements));
    if (!copy || !helper || !body || !methods || !statements) return NULL;
    statements[0] = entry;
    *body = (AstNode){.type=AST_BLOCK,.line=entry->line,.column=entry->column};
    body->as.block = (BlockNode){.statements=statements,.count=1,.capacity=1};
    *helper = *owner;
    if (method->is_constructor) {
        /* Preserve the real constructor contract. An operand that constructs
         * this type must re-enter the same closed computation. */
        helper->as.method_decl.body = body;
    } else {
        helper->as.method_decl = (MethodDeclNode){.name="$integer",.body=body,.is_static=true,.is_private=true};
    }
    *copy = *decl;
    inputs->selected = source_alloc(stage, (size_t)nominal->method_count, sizeof(bool));
    inputs->members = source_alloc(stage, (size_t)nominal->method_count, sizeof(*methods));
    if (!inputs->selected || !inputs->members) return NULL;
    memcpy(inputs->members, nominal->methods, (size_t)nominal->method_count * sizeof(*methods));
    inputs->members[ordinal] = helper;
    inputs->nominal = nominal;
    inputs->nominal_index = index;
    copy->as.class_decl.methods = methods;
    copy->as.class_decl.method_count = 0;
    for (int i = 0; i < nominal->method_count; ++i) {
        AstNode *member = inputs->members[i];
        MethodDeclNode *m = &member->as.method_decl;
        if (member == helper || m->is_constructor || m->is_static_constructor ||
            m->is_operator || m->is_getter || m->is_setter || m->attr_count) {
            methods[copy->as.class_decl.method_count++] = member;
            inputs->selected[i] = true;
        }
    }
    return copy;
}

static bool source_integer_program(SourceContext *stage, AstNode *ast, AstNode *site, AstNode *owner) {
    ProgramNode original = ast->as.program;
    SourceIntegerInputs inputs = {.ctx=stage, .program=original};
    inputs.included = source_alloc(stage, (size_t)original.count + 1, sizeof(bool));
    AstNode **statements = source_alloc(stage, (size_t)original.count + 1, sizeof(*statements));
    AstNode *entry = source_alloc(stage, 1, sizeof(*entry));
    if (!inputs.included || !statements || !entry) return false;
    *entry = (AstNode){.type=AST_EXPR_STMT,.line=site->line,.column=site->column,.as.expr_stmt=site};
    /* Only this private program owns the proposed declaration list. */
    for (int i = 0; i < original.count; ++i) {
        if (!source_request_poll(stage, site)) return false;
        AstNode *decl = source_integer_nominal_entry(&inputs, i, original.statements[i], owner, entry);
        if (!decl) return false;
        statements[i] = decl;
    }
    inputs.pending = source_alloc(stage, (size_t)original.count + 1 +
        (inputs.nominal ? (size_t)inputs.nominal->method_count : 0), sizeof(AstNode *));
    if (!inputs.pending) return false;
    inputs.program.statements = statements;
    for (int i = 0; i < original.count; ++i) {
        AstNode *decl = statements[i];
        switch (decl->type) {
        case AST_IMPORT_STMT: case AST_EXPORT_STMT: case AST_DESTRUCTURE_DECL:
            inputs.included[i] = true;
            inputs.pending[inputs.count++] = decl;
            break;
        default: break;
        }
    }
    inputs.pending[inputs.count++] = site;
    while (inputs.count) {
        AstNode *root = inputs.pending[--inputs.count];
        SourceCaptureScan names = {.ctx=stage,.root=root,.free_name=source_integer_input_name,.free_name_owner=&inputs};
        if (!capture_scan(root, &names) || !source_integer_input_node(root, &inputs)) return false;
    }
    bool placed = inputs.nominal && inputs.included[inputs.nominal_index];
    if (placed) {
        ClassDeclNode *copy = &statements[inputs.nominal_index]->as.class_decl;
        copy->method_count = 0;
        for (int i = 0; i < inputs.nominal->method_count; ++i)
            if (inputs.selected[i]) copy->methods[copy->method_count++] = inputs.members[i];
    }
    int count = 0;
    for (int i = 0; i < original.count; ++i)
        if (inputs.included[i]) statements[count++] = statements[i];
    if (!placed) statements[count++] = entry;
    ast->as.program.statements = statements;
    ast->as.program.count = ast->as.program.capacity = count;
    return true;
}

static bool source_integer_graph(SourceContext *stage, XrModuleGraph *graph, uint32_t module, AstNode *site, AstNode *owner) {
    XrModuleSpec *specs = source_alloc(stage, (size_t)graph->spec_count, sizeof(*specs));
    bool *required = source_alloc(stage, (size_t)graph->spec_count, sizeof(*required));
    if (!specs || !required) return false;
    memcpy(specs, graph->specs, (size_t)graph->spec_count * sizeof(*specs));
    graph->specs = specs;
    graph->entry_index = (int)module;
    required[module] = true;
    if (stage->prelude_module) required[stage->prelude_module - 1] = true;
    for (int t = graph->topo_count; t-- > 0;) {
        int m = graph->topo_order[t];
        if (!source_request_poll(stage, site)) return false;
        if (required[m]) {
            for (int i = 0; i < specs[m].dep_count; ++i) required[specs[m].dep_indices[i]] = true;
        }
        if (source_owned_checked(&specs[m]) || (required[m] && (uint32_t)m != module)) continue;
        if (!specs[m].ast || specs[m].ast->type != AST_PROGRAM)
            return source_fail(stage, site, XR_XIR_BAD_STRUCTURE, "static integer module has no source program");
        AstNode *ast = source_alloc(stage, 1, sizeof(*ast));
        if (!ast) return false;
        *ast = *specs[m].ast;
        specs[m].ast = ast;
        if ((uint32_t)m == module) {
            if (!source_integer_program(stage, ast, site, owner)) return false;
        } else {
            ast->as.program.statements = NULL;
            ast->as.program.count = ast->as.program.capacity = 0;
            specs[m].dep_count = 0;
        }
    }
    return true;
}

static bool source_early_integer(SourceContext *ctx, AstNode *site, XrXirType hint, SourceStaticInteger *out) {
    unsigned depth = 0;
    SourceContext *owner = ctx;
    while (owner->integer_parent) { owner = owner->integer_parent; ++depth; }
    uint32_t module = ctx->module;
    AstNode *lexical_owner = ctx->bodies && ctx->function < ctx->function_count ? ctx->bodies[ctx->function].node : NULL;
    /* Ordinary expression checking has already resolved the initializer's
     * arithmetic context for a named const. A direct index operand is inferred. */
    for (SourceComptimeSite *existing = ctx->comptime_sites; existing; existing = existing->next) {
        if (!source_request_poll(ctx, site)) return false;
        if (existing->syntax == site && existing->module == module) {
            lexical_owner = ctx->bodies[existing->owner].node;
            if (ctx->generics[existing->helper].parameter_count)
                return source_fail(ctx, site, XR_XIR_BAD_TYPE, "static integer must be independent of generic specialization");
            hint = existing->expected.present && xr_xir_type_is_integer(existing->expected.type) ?
                existing->expected.type : XR_XIR_UNIT;
            break;
        }
    }
    for (SourceEarlyInteger *item = owner->early_integers; item; item = item->next) {
        if (!source_request_poll(ctx, site)) return false;
        if (item->site != site || item->module != module || item->hint != hint) continue;
        if (!item->ready) return source_fail(ctx, site, XR_XIR_BAD_TYPE, "cyclic compile-time integer dependency");
        *out = item->result;
        return true;
    }
    if (depth >= 16) return source_fail(ctx, site, XR_XIR_BUDGET, "compile-time integer dependency depth exceeded");
    SourceEarlyInteger *item = source_alloc(owner, 1, sizeof(*item));
    if (!item) return source_fail(ctx, site, owner->diagnostic.status, owner->diagnostic.message);
    *item = (SourceEarlyInteger){.next=owner->early_integers,.module=module,.site=site,.hint=hint};
    owner->early_integers = item;
    XrModuleGraph graph = *ctx->graph;
    SourceContext stage = {.graph=&graph,.compile=ctx->compile,.target=ctx->target,.request=ctx->request,
        .integer_parent=ctx,.integer_site=site,.integer_site_type=hint,.linkage_kind=XR_XIR_PROGRAM,.remaining_blocks=ctx->remaining_blocks,
        .remaining_instructions=ctx->remaining_instructions,.native_package=ctx->native_package};
    source_comptime_inherit_module_owners(&stage, ctx);
    XrXirSourceResult result = {0};
    XrXirArtifact *complete = NULL;
    if (source_integer_graph(&stage, &graph, module, site, lexical_owner)) {
        source_construct(&stage, &result);
        if (stage.diagnostic.status == XR_XIR_OK &&
            source_program_complete(&stage, result.checked, &complete) &&
            source_comptime_evaluate(&stage, complete, true)) {
            for (SourceComptimeSite *computed = stage.comptime_sites; computed; computed = computed->next) {
                if (computed->syntax != site || computed->module != module) continue;
                XrXirType type = (XrXirType)computed->value.type;
                if (xr_xir_type_is_integer(type)) {
                    item->result = (SourceStaticInteger){computed->value.payload,type,false};
                    item->ready = true;
                    *out = item->result;
                }
                break;
            }
        }
    }
    ctx->remaining_blocks = stage.remaining_blocks;
    ctx->remaining_instructions = stage.remaining_instructions;
    if (stage.diagnostic.status != XR_XIR_OK) ctx->diagnostic = stage.diagnostic;
    xr_xir_compile_artifact_free(complete);
    xr_xir_compile_source_result_free(&result);
    source_comptime_context_free(&stage, ctx);
    if (!item->ready && ctx->diagnostic.status == XR_XIR_OK)
        return source_fail(ctx, site, XR_XIR_BAD_TYPE, "static position requires an integer comptime result");
    return item->ready;
}
