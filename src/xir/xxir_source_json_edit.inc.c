/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_json_edit.inc.c - Publish an ordinary JSON path edit
 */
static SourceName *source_json_edit_declaration(SourceContext *ctx, AstNode *member, bool remove) {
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
            XrHirSignatureInput signature = {.family=XR_HIR_CALL_FUNCTION,.function=index,.count=count};
            XrHirCallDeclarationNames names = {0};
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

static bool source_json_edit_publish(SourceContext *ctx, const SourceJsonEditRoot *root, SourceValue updated) {
    if (root->binding->type != XR_XIR_JSON_VALUE &&
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ENUM_GET,.type=root->binding->type,
            .args={updated.id},.immediate=XR_XIR_JSON_OBJECT_ARM}, &updated)) return false;
    return source_binding_assign(ctx, root->syntax, root->binding, updated);
}

static bool source_json_edit_call(SourceContext *ctx, AstNode *node, bool remove, SourceValue *value) {
    AstNode *member = node->as.call_expr.callee;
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
