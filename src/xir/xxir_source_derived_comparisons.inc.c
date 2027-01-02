/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_derived_comparisons.inc.c - Conditions of a derived comparison
 *
 * KEY CONCEPT:
 *   A field that cannot take part is an error at its declaration, even when
 *   nobody compares the type. A type parameter leaves a condition at the use.
 */
/* A generated field reader belongs to its declaring type. Keep the library
 * dispatch function ordinary, with no special access. */
static bool source_comparison_helper(SourceContext *ctx, SourceNode *node, const XrXirFunction *function,
    XrXirFunctionIdentity *identity) {
    const uint32_t host = (uint32_t)ctx->graph->specs[ctx->module].host;
    const bool hash = source_definition(ctx, node)->flags & XR_HIR_DEF_HASH_FIELDS;
    const bool arity = hash ? function->parameter_count == 1 :
        function->parameter_count == 2 && function->parameters[0] == function->parameters[1];
    const XrXirTypeNode *type = arity ?
        xr_xir_type_node(&ctx->types, function->parameters[0]) : NULL;
    const uint32_t owner = type && type->kind == XR_XIR_TYPE_NOMINAL ? type->nominal.declaration : UINT32_MAX;
    const SourceName *symbol = owner < ctx->nominals.count ? ctx->nominal_sources[owner] : NULL;
    const XrHirDefinition *decl = source_comparison_declaration(ctx, symbol);
    if (!host || !symbol || symbol->module + 1 != host || !decl || identity->exported ||
        !(decl->comparisons & XR_HIR_DERIVES_EQUAL))
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "comparison helper lost its declaring type");
    /* Only the checked member has the type's authority. Its source body,
     * names and ranges belong to the generated module. */
    identity->module = symbol->module;
    identity->nominal_owner = owner + 1;
    identity->method_kind = hash ? XR_XIR_READ_METHOD : XR_XIR_MEMBER_HELPER;
    if (hash) identity->exported = ctx->nominals.declarations[owner].exported;
    return true;
}

/* The declaration checks comparison bounds structurally, before a selector
 * is needed. Prove the other bounds on the same receiver arguments. */
static bool source_comparison_bounds(SourceContext *ctx, XrXirType type, XrXirConstraint bound,
    SourceSubstitution receiver) {
    const uint32_t markers = bound.markers & ~(XR_XIR_CONSTRAINT_COMPARABLE | XR_XIR_CONSTRAINT_EQUAL);
    if ((!markers && !bound.interface_count) || xr_xir_type_span(&ctx->types, type)) return true;
    XrXirDeclarations declarations;
    XrXirModule module = source_module_view(ctx, &declarations);
    XrXirProofContext proof = {&module, {XR_XIR_CONTEXT_CLOSED, 0, 0}};
    XrXirStatus status = markers ?
        xir_compile_type_markers_prove_controlled(&ctx->compile, &proof, type, markers, ctx->request) : XR_XIR_OK;
    for (uint32_t i = 0; status == XR_XIR_OK && i < bound.interface_count; ++i) {
        if (!source_request_poll(ctx, NULL)) return false;
        XrXirInterfaceApplication app = bound.interfaces[i];
        XrXirType *args = app.argument_count ? source_alloc(ctx, app.argument_count, sizeof(*args)) : NULL;
        if (app.argument_count && !args) return false;
        bool open = false;
        for (uint32_t j = 0; j < app.argument_count; ++j) {
            if (!source_substitute(ctx, &receiver, app.arguments[j], 0, &args[j])) return false;
            if (xr_xir_type_span(&ctx->types, args[j])) open = true;
        }
        app.arguments = args;
        if (!open) status = xr_xir_compile_interface_prove(&ctx->compile, &proof, &module, type, app);
        source_retire_array(ctx, args);
    }
    if (status == XR_XIR_BAD_TYPE) return false;
    return status == XR_XIR_OK || source_fail(ctx, NULL, status, "cannot check the comparison of this field");
}

static uint8_t source_derived_bound(SourceContext *ctx, const XrHirDefinition *owner, uint32_t at, bool order) {
    const XrHirSignature *signature = &ctx->tree->view.signatures[owner->signature - 1];
    return xr_hir_comparison_need(&ctx->tree->view.definitions[signature->first_type_parameter + at - 1], order);
}

static bool source_comparable_field(SourceContext *, XrXirType, bool, uint32_t);

/* Unused derives have no selector implementation. Prove the same field
 * applications recorded by HIR with the actual arguments of this type. */
static bool source_conditional_fields(SourceContext *ctx, const XrHirDefinition *owner, SourceSubstitution receiver,
    bool order, uint32_t depth) {
    const XrHirTreeView *tree = &ctx->tree->view;
    const XrHirSignature *signature = &tree->signatures[owner->signature - 1];
    for (uint32_t i = signature->comparison_conditions; i;) {
        if (!source_request_poll(ctx, NULL)) return false;
        const XrHirComparisonCondition *condition = &tree->comparison_conditions[i - 1];
        i = condition->next;
        if (condition->order_only && !order) continue;
        XrXirType shape, type;
        if (!source_tree_type(ctx, condition->receiver, 0, &shape) ||
            !source_substitute(ctx, &receiver, shape, 0, &type) ||
            !source_comparable_field(ctx, type, condition->less, depth + 1)) return false;
    }
    return true;
}

static bool source_comparison_argument(SourceContext *ctx, XrXirType type, uint8_t need, uint32_t depth) {
    if (!need) return true;
    if (need == XR_HIR_COMPARE_LESS && (type == XR_XIR_BOOL || type == XR_XIR_RUNE)) return false;
    return source_comparable_field(ctx, type, need >= XR_HIR_COMPARE_ORDER, depth);
}

static bool source_comparable_field(SourceContext *ctx, XrXirType type, bool order, uint32_t depth) {
    if (depth >= 128) return source_fail(ctx, NULL, XR_XIR_BUDGET, "comparison field type depth exhausted");
    if (xr_xir_type_is_parameter(type) || xr_xir_type_is_number(type) || type == XR_XIR_STRING ||
        type == XR_XIR_BOOL || type == XR_XIR_RUNE) return true;
    const XrXirTypeNode *row = xr_xir_type_node(&ctx->types, type);
    if (!row) return false;
    if (row->kind == XR_XIR_TYPE_ARRAY || row->kind == XR_XIR_TYPE_NULLABLE)
        return !order && source_comparable_field(ctx, row->element, false, depth + 1);
    if (row->kind == XR_XIR_TYPE_TUPLE) {
        const XrXirTypeNode tuple = *row;
        const uint8_t need = order ? XR_HIR_COMPARE_LESS : XR_HIR_COMPARE_EQUAL;
        for (uint32_t i = 0; i < tuple.parameter_count; ++i)
            if (!source_comparison_argument(ctx, tuple.parameters[i].type, need, depth + 1)) return false;
        return true;
    }
    if (row->kind != XR_XIR_TYPE_NOMINAL || row->nominal.declaration >= ctx->nominals.count) return false;
    const XrXirNominalDeclaration *decl = &ctx->nominals.declarations[row->nominal.declaration];
    if (!order && decl->kind == XR_XIR_NOMINAL_ENUM && !decl->field_count) return true;
    const XrHirDefinition *owner = source_comparison_owner(ctx, type);
    const uint8_t required = order ? XR_HIR_HAS_LESS | XR_HIR_DERIVES_LESS :
        XR_HIR_HAS_EQUAL | XR_HIR_DERIVES_EQUAL;
    if (!owner || !(owner->comparisons & required)) return false;
    if (!row->nominal.argument_count) return true;
    /* Do not instantiate an unused field reader. Its signature already
     * records what the compared fields need from each argument. */
    const SourceName *method = NULL;
    if (!owner->signature || ctx->tree->view.signatures[owner->signature - 1].type_parameter_count != row->nominal.argument_count)
        return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "comparison owner lost its type parameters");
    if (owner->comparisons & (order ? XR_HIR_HAS_LESS : XR_HIR_HAS_EQUAL)) {
        const XrHirSignature *signature = &ctx->tree->view.signatures[owner->signature - 1];
        const XrHirDefId id = order ? signature->comparisons.less : signature->comparisons.equal;
        if (id) method = source_comparison_method(ctx, row, &ctx->tree->view.definitions[id - 1]);
        if (!method || ctx->generics[method->index].parameter_count != row->nominal.argument_count)
            return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "comparison method lost its type parameters");
    }
    const SourceSubstitution receiver = {row->nominal.arguments, row->nominal.argument_count};
    for (uint32_t i = 0; i < receiver.count; ++i) {
        const XrXirType argument = receiver.types[i];
        const XrXirConstraint bound = method ? ctx->generics[method->index].constraints[i] : (XrXirConstraint){0};
        const uint8_t need = !method ? source_derived_bound(ctx, owner, i, order) :
            bound.markers & XR_XIR_CONSTRAINT_COMPARABLE ? XR_HIR_COMPARE_LESS :
            bound.markers & XR_XIR_CONSTRAINT_EQUAL ? XR_HIR_COMPARE_EQUAL : XR_HIR_COMPARE_NONE;
        if (!source_comparison_argument(ctx, argument, need, depth + 1)) return false;
        if (method && !source_comparison_bounds(ctx, argument, bound, receiver)) return false;
    }
    return method || source_conditional_fields(ctx, owner, receiver, order, depth);
}

static bool source_derived_field_refused(SourceContext *ctx, SourceName *owner, uint32_t field, bool order) {
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    if (owner->checked_library)
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "library comparison cannot compare a declared field");
    const uint32_t member = ctx->nominal_members[owner->index][field];
    const XrXirSourceDeclaration *decl = &ctx->query.declarations[member - 1];
    char reason[sizeof(ctx->diagnostic.message)];
    if (source_format(ctx, reason, sizeof(reason), "E0324: cannot derive %s because field '%s' has type",
            order ? "Ord" : "Eq", decl->name) != XR_DIAG_OK)
        return source_fail(ctx, owner->node, XR_XIR_BUDGET, "field name exceeds diagnostic capacity");
    source_fail_types(ctx, owner->node, XR_XIR_BAD_TYPE, reason, decl->type, NULL, decl->type);
    ctx->diagnostic.line = decl->range.line;
    ctx->diagnostic.column = decl->range.column;
    return false;
}

static bool source_derived_comparison_fields(SourceContext *ctx) {
    for (uint32_t i = 0; i < ctx->nominals.count; ++i) {
        SourceName *owner = ctx->nominal_sources[i];
        const XrXirNominalDeclaration *decl = &ctx->nominals.declarations[i];
        if (!(decl->flags & XR_XIR_NOMINAL_DERIVE_EQUAL)) continue;
        if (!owner) return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "comparison owner is missing");
        for (uint32_t field = 0; field < decl->field_count; ++field) {
            if (!source_request_poll(ctx, owner->node)) return false;
            const XrXirType type = decl->fields[field].type;
            if (!source_comparable_field(ctx, type, false, 0))
                return source_derived_field_refused(ctx, owner, field, false);
            if ((decl->flags & XR_XIR_NOMINAL_DERIVE_LESS) && !source_comparable_field(ctx, type, true, 0))
                return source_derived_field_refused(ctx, owner, field, true);
        }
    }
    return true;
}

static bool source_derived_comparison_arguments(SourceContext *ctx, SourceNode *node, const XrXirTypeNode *owner,
    bool order) {
    if (!owner->nominal.argument_count) return true;
    const uint32_t index = owner->nominal.declaration;
    const XrHirDefinition *definition = index < ctx->nominals.count ?
        source_comparison_declaration(ctx, ctx->nominal_sources[index]) : NULL;
    if (!definition || !definition->signature ||
        ctx->tree->view.signatures[definition->signature - 1].type_parameter_count != owner->nominal.argument_count)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "derived comparison lost its type parameters");
    const SourceSubstitution receiver = {owner->nominal.arguments, owner->nominal.argument_count};
    for (uint32_t i = 0; i < receiver.count; ++i) {
        const uint8_t need = source_derived_bound(ctx, definition, i, order);
        const XrXirType type = receiver.types[i];
        if (!source_comparison_argument(ctx, type, need, 0))
            return source_fail_types(ctx, node, XR_XIR_BAD_TYPE, need >= XR_HIR_COMPARE_ORDER ?
                "E0358: this derived comparison requires 'Comparable'" :
                "E0358: this derived comparison requires 'Equal'", type, NULL, type);
    }
    return true;
}
