/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * A tuple field type or array layout can require a closed integer before the
 * surrounding body is typed. Compile its prerequisites through ordinary Source
 * and the bounded CTFE service, without executing the module initializer. */
typedef struct SourceIntegerInputs {
    SourceContext *ctx;
    SourceProgramForm program;
    bool *included;
    SourceNode **pending;
    int count;
    /* Methods of the type that holds the operand; zero when no type does. */
    int nominal_methods;
    SourceNode **members;
    bool *selected;
    int nominal_index;
    unsigned depth;
} SourceIntegerInputs;

static bool source_integer_input_node(SourceNode *node, void *opaque);

static bool source_integer_input_name(void *opaque, const char *name) {
    SourceIntegerInputs *inputs = opaque;
    if (!name) return true;
    for (int i = 0; i < inputs->program.count; ++i) {
        if ((i & 63) == 0 && !source_request_poll(inputs->ctx, NULL)) return false;
        if (inputs->included[i]) continue;
        SourceNode *candidate = inputs->program.statements[i];
        const char *declared = NULL;
        switch (source_form(inputs->ctx, candidate)) {
        case AST_FUNCTION_DECL: declared = source_function_decl_form(inputs->ctx, candidate).name; break;
        case AST_VAR_DECL: case AST_CONST_DECL: declared = source_var_decl_form(inputs->ctx, candidate).name; break;
        case AST_CLASS_DECL: declared = source_class_decl_form(inputs->ctx, candidate).name; break;
        case AST_STRUCT_DECL: declared = source_class_decl_form(inputs->ctx, candidate).name; break;
        case AST_ENUM_DECL: declared = source_enum_decl_form(inputs->ctx, candidate).name; break;
        case AST_INTERFACE_DECL: declared = source_interface_decl_form(inputs->ctx, candidate).name; break;
        case AST_TYPE_ALIAS: declared = source_type_alias_form(inputs->ctx, candidate).name; break;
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

static bool source_integer_input_type(const SourceTypeRef *type, void *opaque) {
    SourceIntegerInputs *inputs = opaque;
    if (!type) return true;
    if (inputs->depth >= 128 || !source_request_poll(inputs->ctx, NULL))
        return source_fail(inputs->ctx, NULL, XR_XIR_BUDGET, "static integer type dependency depth exceeded");
    ++inputs->depth;
    SourceCaptureScan names = {.ctx=inputs->ctx,.root=source_type_ref_form(inputs->ctx, type).fixed_length_expr,
        .free_name=source_integer_input_name,.free_name_owner=inputs};
    bool ok = capture_scan(source_type_ref_form(inputs->ctx, type).fixed_length_expr, &names) && source_integer_input_name(inputs, source_type_ref_form(inputs->ctx, type).name) &&
        source_integer_input_node(source_type_ref_form(inputs->ctx, type).fixed_length_expr, inputs);
    for (int i = 0; ok && i < source_type_ref_form(inputs->ctx, type).nchildren; ++i)
        ok = source_integer_input_type(source_type_ref_form(inputs->ctx, type).children[i], inputs);
    --inputs->depth;
    return ok;
}

static bool source_integer_input_node(SourceNode *node, void *opaque) {
    SourceIntegerInputs *inputs = opaque;
    if (!node) return true;
    if (inputs->depth >= 128 || !source_request_poll(inputs->ctx, node))
        return source_fail(inputs->ctx, node, XR_XIR_BUDGET, "static integer dependency depth exceeded");
    const char *member = source_form(inputs->ctx, node) == AST_MEMBER_ACCESS ? source_member_access_form(inputs->ctx, node).name : NULL;
    if (member) {
        for (int i = 0; i < inputs->nominal_methods; ++i) {
            if ((i & 63) == 0 && !source_request_poll(inputs->ctx, node)) return false;
            SourceNode *decl = inputs->members[i];
            if (!inputs->selected[i] && source_text_same(inputs->ctx, node, source_method_decl_form(inputs->ctx, decl).name, member)) {
                inputs->selected[i] = true;
                inputs->pending[inputs->count++] = decl;
            }
        }
    }
    const char *name = NULL;
    switch (source_form(inputs->ctx, node)) {
    case AST_NEW_EXPR: name = source_new_expr_form(inputs->ctx, node).class_name; break;
    case AST_STRUCT_LITERAL: {
        const SourceNode *path = source_struct_literal_form(inputs->ctx, node).type_path;
        name = path && source_form(inputs->ctx, path) == AST_MEMBER_ACCESS ?
            source_member_access_form(inputs->ctx, path).name : path ? source_written_name(inputs->ctx, path) : NULL;
        break;
    }
    case AST_CLASS_DECL: name = source_class_decl_form(inputs->ctx, node).super_name; break;
    default: break;
    }
    if (!source_integer_input_name(inputs, name)) return false;
    ++inputs->depth;
    bool ok = source_each_type_ref(inputs->ctx, node, source_integer_input_type, inputs) &&
        source_each_child(inputs->ctx, node, source_integer_input_node, inputs);
    --inputs->depth;
    return ok;
}

/* When the operand calls a sibling on its own nominal type, type the
 * operand with the same private access. A fresh helper excludes the enclosing
 * method's circular field demand. All retained methods keep their real bodies.
 * Inherited protocols and implicit method contracts require their
 * complete inventories and are left to ordinary declaration checking. */
static SourceNode *source_integer_nominal_entry(SourceIntegerInputs *inputs, int index,
    SourceNode *decl, SourceNode *owner, SourceNode *entry) {
    SourceContext *stage = inputs->ctx;
    if (!owner || source_form(inputs->ctx, owner) != AST_METHOD_DECL ||
        (source_form(inputs->ctx, decl) != AST_CLASS_DECL && source_form(inputs->ctx, decl) != AST_STRUCT_DECL)) return decl;
    SourceClassDeclForm nominal = source_class_decl_form(inputs->ctx, decl);
    SourceMethodDeclForm method = source_method_decl_form(inputs->ctx, owner);
    if (nominal.interface_count || method.is_override || (nominal.super_name && method.is_constructor) ||
        method.is_static_constructor || method.is_operator || method.is_getter || method.is_setter)
        return decl;
    int ordinal = 0;
    while (ordinal < nominal.method_count && nominal.methods[ordinal] != owner) {
        if ((ordinal & 63) == 0 && !source_request_poll(stage, owner)) return NULL;
        ++ordinal;
    }
    if (ordinal == nominal.method_count) return decl;
    /* Preserve the real constructor contract. An operand that constructs
     * this type must re-enter the same closed computation. */
    SourceNode *body = source_make_block(stage, entry);
    SourceNode *helper = body ? source_make_method(stage, owner, method.is_constructor ? NULL : "$integer", body) : NULL;
    SourceNode **methods = source_alloc(stage, (size_t)nominal.method_count, sizeof(*methods));
    if (!helper || !methods) return NULL;
    inputs->selected = source_alloc(stage, (size_t)nominal.method_count, sizeof(bool));
    inputs->members = source_alloc(stage, (size_t)nominal.method_count, sizeof(*methods));
    if (!inputs->selected || !inputs->members) return NULL;
    memcpy(inputs->members, nominal.methods, (size_t)nominal.method_count * sizeof(*methods));
    inputs->members[ordinal] = helper;
    inputs->nominal_methods = nominal.method_count;
    inputs->nominal_index = index;
    int count = 0;
    for (int i = 0; i < nominal.method_count; ++i) {
        SourceNode *member = inputs->members[i];
        SourceMethodDeclForm m = source_method_decl_form(inputs->ctx, member);
        if (member == helper || m.is_constructor || m.is_static_constructor ||
            m.is_operator || m.is_getter || m.is_setter || m.attr_count) {
            methods[count++] = member;
            inputs->selected[i] = true;
        }
    }
    return source_make_class(stage, decl, methods, count);
}

static bool source_integer_program(SourceContext *stage, SourceNode *ast, SourceNode *site, SourceNode *owner,
    SourceNode **output) {
    SourceProgramForm original = source_program_form(stage, ast);
    SourceIntegerInputs inputs = {.ctx=stage, .program=original};
    inputs.included = source_alloc(stage, (size_t)original.count + 1, sizeof(bool));
    SourceNode **statements = source_alloc(stage, (size_t)original.count + 1, sizeof(*statements));
    SourceNode *entry = source_make_statement(stage, site);
    if (!inputs.included || !statements || !entry) return false;
    /* Only this private program owns the proposed declaration list. */
    for (int i = 0; i < original.count; ++i) {
        if (!source_request_poll(stage, site)) return false;
        SourceNode *decl = source_integer_nominal_entry(&inputs, i, original.statements[i], owner, entry);
        if (!decl) return false;
        statements[i] = decl;
    }
    inputs.pending = source_alloc(stage, (size_t)original.count + 1 +
        (size_t)inputs.nominal_methods, sizeof(SourceNode *));
    if (!inputs.pending) return false;
    inputs.program.statements = statements;
    for (int i = 0; i < original.count; ++i) {
        SourceNode *decl = statements[i];
        switch (source_form(stage, decl)) {
        case AST_IMPORT_STMT: case AST_EXPORT_STMT: case AST_DESTRUCTURE_DECL:
            inputs.included[i] = true;
            inputs.pending[inputs.count++] = decl;
            break;
        default: break;
        }
    }
    inputs.pending[inputs.count++] = site;
    while (inputs.count) {
        SourceNode *root = inputs.pending[--inputs.count];
        SourceCaptureScan names = {.ctx=stage,.root=root,.free_name=source_integer_input_name,.free_name_owner=&inputs};
        if (!capture_scan(root, &names) || !source_integer_input_node(root, &inputs)) return false;
    }
    bool placed = inputs.nominal_methods && inputs.included[inputs.nominal_index];
    if (placed) {
        SourceNode **methods = source_alloc(stage, (size_t)inputs.nominal_methods, sizeof(*methods));
        if (!methods) return false;
        int kept = 0;
        for (int i = 0; i < inputs.nominal_methods; ++i)
            if (inputs.selected[i]) methods[kept++] = inputs.members[i];
        SourceNode **slot = &statements[inputs.nominal_index];
        if (!(*slot = source_make_class(stage, *slot, methods, kept))) return false;
    }
    int count = 0;
    for (int i = 0; i < original.count; ++i)
        if (inputs.included[i]) statements[count++] = statements[i];
    if (!placed) statements[count++] = entry;
    *output = source_make_program(stage, ast, statements, count);
    return *output != NULL;
}

static bool source_integer_graph(SourceContext *stage, XrModuleGraph *graph, uint32_t module, SourceNode *site, SourceNode *owner) {
    XrModuleSpec *specs = source_alloc(stage, (size_t)graph->spec_count, sizeof(*specs));
    bool *required = source_alloc(stage, (size_t)graph->spec_count, sizeof(*required));
    if (!specs || !required) return false;
    memcpy(specs, graph->specs, (size_t)graph->spec_count * sizeof(*specs));
    stage->roots = source_alloc(stage, (size_t)graph->spec_count, sizeof(*stage->roots));
    if (!stage->roots) return false;
    for (int m = 0; m < graph->spec_count; ++m) stage->roots[m] = source_module_root(stage->integer_parent, (uint32_t)m);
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
        SourceNode *root = stage->roots[m];
        if (!root || source_form(stage, root) != AST_PROGRAM)
            return source_fail(stage, site, XR_XIR_BAD_STRUCTURE, "static integer module has no source program");
        if ((uint32_t)m == module) {
            if (!source_integer_program(stage, root, site, owner, &stage->roots[m])) return false;
        } else {
            stage->roots[m] = source_make_program(stage, root, NULL, 0);
            if (!stage->roots[m]) return false;
            specs[m].dep_count = 0;
        }
    }
    return true;
}

static bool source_early_integer(SourceContext *ctx, SourceNode *site, XrXirType hint, SourceStaticInteger *out) {
    unsigned depth = 0;
    SourceContext *owner = ctx;
    while (owner->integer_parent) { owner = owner->integer_parent; ++depth; }
    uint32_t module = ctx->module;
    SourceNode *lexical_owner = ctx->bodies && ctx->function < ctx->function_count ? ctx->bodies[ctx->function].node : NULL;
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
    SourceContext stage = {.graph=&graph,.tree=ctx->tree,.compile=ctx->compile,.target=ctx->target,.request=ctx->request,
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
