/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_json_edit.inc.c - Publish an ordinary JSON path edit
 */
static SourceName *source_json_edit_declaration(SourceContext *ctx, SourceNode *member, bool remove) {
    SourceName *error = source_json_nominal(ctx, "JSON", "PathError");
    SourceName *target = source_json_declaration(ctx, ctx->json_edit_module,
        remove ? "jsonRemovePath" : "jsonSetPath");
    XrXirType path;
    if (!source_json_path_type(ctx, &path)) return NULL;
    const uint32_t count = remove ? 2u : 4u;
    const XrXirType types[] = {XR_XIR_JSON_VALUE, path, XR_XIR_JSON_VALUE, XR_XIR_BOOL};
    const char *const labels[] = {"root", "path", "value", "createParents"};
    if (error && target && target->kind == SOURCE_FUNCTION && source_declaration_exported(ctx, target)) {
        const uint32_t index = target->index;
        const XrXirFunction *function = &ctx->functions[index];
        if (function->parameter_count == count && function->result == XR_XIR_JSON_VALUE &&
            function->error_type == error->type && !function->consume_parameter_count &&
            !function->escaping_parameter_count && !ctx->generics[index].parameter_count &&
            !(ctx->identities[index].promises & (XR_XIR_FUNCTION_GENERATOR | XR_XIR_FUNCTION_REST))) {
            XrXirTypedSignatureInput signature = {.family=XR_XIR_TYPED_CALL_FUNCTION,.function=index,.count=count};
            XrXirTypedCallDeclarationNames names = {0};
            XrXirStatus status = source_hir_call_names(ctx, &signature, &names);
            if (status == XR_XIR_OK && names.count == count && names.parameters) {
                for (uint32_t p = 0; p < count; ++p) {
                    const XrXirDefaultBinding *binding = NULL;
                    if (!source_default_binding_get(ctx, member, index, p, &binding)) return NULL;
                    uint32_t length = (uint32_t)strlen(labels[p]);
                    if (types[p] != function->parameters[p] || (binding != NULL) != (p == 3) ||
                        names.parameters[p].length != length ||
                        !source_span_same(ctx, member, names.parameters[p].bytes, labels[p], length))
                        goto mismatch;
                }
                return target;
            }
        }
    }
mismatch:
    source_fail(ctx, member, XR_XIR_BAD_STRUCTURE, "JSON path editing requires its exported editor");
    return NULL;
}

static bool source_json_edit_capture_member(SourceContext *ctx, SourceNode *site, SourceMemberPlace *member) {
    SourceMemberAccessForm field = source_member_access_form(ctx, site);
    SourceNode *receiver = field.object;
    if (!receiver || source_constructor_receiver(ctx, receiver))
        return source_fail(ctx, site, XR_XIR_UNSUPPORTED, "JSON path editing requires a writable nominal field");
    XrXirType receiver_type;
    if (source_form(ctx, receiver) == AST_MEMBER_ACCESS) {
        SourceNode *steps[128];
        uint32_t count;
        SourceName *root;
        if (!source_path_nodes(ctx, receiver, steps, &count, &root)) return false;
        if (!root || (root->kind != SOURCE_LOCAL && root->kind != SOURCE_SLOT))
            return source_fail(ctx, site, XR_XIR_UNSUPPORTED, "nested JSON record edits require a struct binding");
        receiver_type = source_symbol_type(ctx, root);
        while (count) {
            SourceNode *step = steps[--count];
            if (source_form(ctx, step) != AST_MEMBER_ACCESS || !xr_xir_type_is_struct(&ctx->types, receiver_type))
                return source_fail(ctx, site, XR_XIR_UNSUPPORTED, "nested JSON record edits require struct fields");
            if (!source_path_step_type(ctx, step, &receiver_type)) return false;
        }
        if (!xr_xir_type_is_struct(&ctx->types, receiver_type))
            return source_fail(ctx, site, XR_XIR_UNSUPPORTED, "nested JSON record edits require struct fields");
    } else {
        if (source_ref_root_syntax(ctx, receiver) != receiver && source_form(ctx, receiver) != AST_CALL_EXPR)
            return source_fail(ctx, site, XR_XIR_UNSUPPORTED, "JSON path editing requires a writable nominal field");
        if (!source_path_type(ctx, receiver, &receiver_type)) return false;
        if (receiver_type != XR_XIR_UNIT && !xr_xir_type_is_struct(&ctx->types, receiver_type) &&
            !xr_xir_type_is_class(&ctx->types, receiver_type))
            return source_fail(ctx, site, XR_XIR_UNSUPPORTED, "JSON path editing requires a writable nominal field");
    }
    /* Capture the class identity or record binding at the operand's
     * position. The field read waits for the later operands. */
    if (!source_member_place(ctx, site, receiver, field.name, 3, member)) return false;
    if (member->type != XR_XIR_JSON_VALUE && !xr_xir_json_object_type(&ctx->types, member->type))
        return source_fail(ctx, site, XR_XIR_BAD_TYPE, "JSON path editing requires a JSON.Value or JSON.Object field");
    return source_query_expression(ctx, site, member->type);
}

static bool source_json_edit_capture(SourceContext *ctx, SourceNode *site,
    const SourceReferencePlan *selectors, SourceJsonEditRoot *root) {
    root->syntax = site;
    if (source_form(ctx, site) == AST_MEMBER_ACCESS)
        return source_json_edit_capture_member(ctx, site, &root->member);
    if (source_form(ctx, site) == AST_INDEX_GET) {
        SourceNode *base = source_index_get_form(ctx, site).array;
        if (!selectors || selectors->syntax != site || selectors->owner != ctx->function ||
            selectors->count != 1 || source_ref_root_syntax(ctx, base) != base)
            return source_fail(ctx, site, XR_XIR_UNSUPPORTED, "JSON path editing requires a direct writable container index");
        if (!source_value_place(ctx, base, &root->container)) return false;
        if (!xr_xir_json_object_type(&ctx->types, root->container.type) &&
            xr_xir_array_element(&ctx->types, root->container.type) != XR_XIR_JSON_VALUE)
            return source_fail(ctx, site, XR_XIR_BAD_TYPE,
                "indexed JSON edit root requires a JSON.Object or Array<JSON.Value> container");
        return source_plan_complete(ctx, selectors->selectors[0], &root->key) &&
            source_query_expression(ctx, site, XR_XIR_JSON_VALUE);
    }

    if (source_ref_root_syntax(ctx, site) != site)
        return source_fail(ctx, site, XR_XIR_BAD_TYPE, "JSON path editing requires a mutable root binding");
    SourceName *binding = source_ref_binding(ctx, site);
    if (!source_hir_reference(ctx, site, binding, false, "JSON path editing requires a mutable root binding"))
        return false;
    if (binding->type != XR_XIR_JSON_VALUE && !xr_xir_json_object_type(&ctx->types, binding->type))
        return source_fail(ctx, site, XR_XIR_BAD_TYPE, "JSON path editing requires a JSON.Value or JSON.Object root");
    root->binding = binding;
    return source_query_reference(ctx, site, binding, binding, XR_XIR_SOURCE_READ_WRITE) &&
        source_query_expression(ctx, site, binding->type);
}

static bool source_json_edit_read(SourceContext *ctx, const SourceJsonEditRoot *root, SourceValue *value) {
    if (root->binding) return source_binding_read(ctx, root->binding, value);
    if (source_form(ctx, root->syntax) == AST_MEMBER_ACCESS) return source_member_read(ctx, &root->member, value);
    if (xr_xir_array_element(&ctx->types, root->container.type) == XR_XIR_JSON_VALUE)
        return source_array_get_values(ctx, root->syntax, root->container, root->key, NULL, value);
    XrXirTypedPlaceAction action;
    const XrXirTypedPlaceInput input = {.kind=XR_XIR_TYPED_PLACE_INDEX_READ,.parent=root->container.place,
        .type=root->container.type,.base=root->container.id,.key=root->key.type,.selector=root->key.id};
    if (!source_hir_place_check(ctx, root->syntax, input, &action)) return false;
    uint32_t before = ctx->bodies[ctx->function].count;
    return source_recipe_record(ctx, (XrXirInstruction){.op=action.operation,.type=action.type,
            .args={root->container.id,root->key.id}}, value) &&
        source_hir_place_emitted(ctx, &action, value, before) &&
        source_index_map_reference(ctx, root->syntax, root->container.type);
}

static bool source_json_edit_store_index(SourceContext *ctx, const SourceJsonEditRoot *root, SourceValue updated) {
    XrXirTypedPlaceAction action;
    const XrXirTypedPlaceInput input = {.kind=XR_XIR_TYPED_PLACE_INDEX_WRITE,.parent=root->container.place,
        .key=root->key.type,.selector=root->key.id,.value=updated.type,.value_id=updated.id};
    if (!source_hir_place_check(ctx, root->syntax, input, &action)) return false;
    SourceValue values[] = {root->container, root->key, updated};
    if (action.operation == XR_XIR_ARRAY_SET) {
        SourceValue assignment;
        return source_array_set_values(ctx, root->syntax, values, &action, &assignment);
    }
    uint32_t before = ctx->bodies[ctx->function].count;
    return source_recipe_group(ctx, (XrXirInstruction){.op=action.operation,.type=action.type}, values, 3, NULL) &&
        source_hir_place_emitted(ctx, &action, NULL, before);
}

static bool source_json_edit_publish(SourceContext *ctx, const SourceJsonEditRoot *root, SourceValue updated) {
    bool field = source_form(ctx, root->syntax) == AST_MEMBER_ACCESS;
    if (!field && !root->binding) return source_json_edit_store_index(ctx, root, updated);
    XrXirType type = field ? root->member.type : root->binding->type;
    if (type != XR_XIR_JSON_VALUE &&
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ENUM_GET,.type=type,
            .args={updated.id},.immediate=XR_XIR_JSON_OBJECT_ARM}, &updated)) return false;
    if (field)
        return source_member_store(ctx, &root->member, updated, "JSON path edit changed the field type");
    return source_binding_assign(ctx, root->syntax, root->binding, updated);
}

static bool source_json_edit_call(SourceContext *ctx, SourceNode *node, bool remove, SourceValue *value) {
    SourceNode *member = source_call_expr_form(ctx, node).callee;
    SourceName *editor = source_json_edit_declaration(ctx, member, remove);
    SourceJsonEditRoot root = {0};
    SourceDirectArguments prepared;
    if (!editor || !source_direct_arguments(ctx, node, &(SourceDirectRequest){.function=editor->index,
            .json_edit_root=&root}, &prepared)) return false;

    prepared.result = remove ? XR_XIR_BOOL : XR_XIR_UNIT;
    uint32_t before = ctx->query.reference_count;
    SourceValue updated;
    if (!source_query_reference(ctx, member, editor, editor, XR_XIR_SOURCE_CALL) ||
        !source_direct_call_signature(ctx, node, editor->index, &prepared, before) ||
        !source_hir_call_group(ctx, prepared.signature, (XrXirInstruction){.op=XR_XIR_CALL,
            .type=XR_XIR_JSON_VALUE,.immediate=editor->index}, prepared.values, &updated)) return false;
    if (!remove) {
        if (!source_json_edit_publish(ctx, &root, updated)) return false;
        *value = (SourceValue){.id=UINT32_MAX,.type=XR_XIR_UNIT};
        return true;
    }

    // Only a changed root has a replacement to write.
    SourceValue absent, zero;
    SourceGuard publish;
    return source_json_test_arm(ctx, updated, XR_XIR_JSON_NULL_ARM, &absent) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_BOOL,.type=XR_XIR_BOOL}, &zero) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_EQUAL,.type=XR_XIR_BOOL,.args={absent.id,zero.id}}, value) &&
        source_guard_open(ctx, *value, false, &publish) &&
        source_json_edit_publish(ctx, &root, updated) &&
        source_guard_close(ctx, &publish);
}
