/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_call_names.inc.c - Authentic declaration parameter-name snapshots
 *
 * KEY CONCEPT:
 *   Signature identities select declarations. Call-site labels never select or
 *   manufacture the parameter namespace passed to the HIR owner.
 */
static XrXirStatus source_hir_call_names(void *data, const XrXirTypedSignatureInput *signature,
                                      XrXirTypedCallDeclarationNames *output) {
    SourceContext *ctx = data;
    if (ctx->diagnostic.status != XR_XIR_OK) return ctx->diagnostic.status;
    SourceNode *node = NULL;
    XrXirLiteral *cached = NULL;
    bool requirement = signature->family == XR_XIR_TYPED_CALL_REQUIREMENT;
    if (requirement) {
        uint32_t owner = signature->interface_declaration, member = signature->interface_member;
        if (owner >= ctx->interfaces.count || !ctx->interface_sources || !ctx->interface_sources[owner])
            return XR_XIR_BAD_STRUCTURE;
        if (member>=ctx->interfaces.declarations[owner].method_count) return XR_XIR_BAD_STRUCTURE;
        SourceImportedParameterNames *entries=owner<ctx->imported_parameter_owner_count?
            ctx->imported_parameter_names[owner]:NULL;
        if (entries && entries[member].present) {
            const SourceImportedParameterNames *entry=&entries[member];
            if (signature->parameter_offset || entry->row.count!=signature->count) return XR_XIR_BAD_STRUCTURE;
            *output=(XrXirTypedCallDeclarationNames){entry->row.names,entry->row.count};return XR_XIR_OK;
        }
        node = ctx->interface_sources[owner]->node;
        if (!node || source_item(ctx, node) != XR_HIR_DEF_INTERFACE || member >= (uint32_t)source_interface_decl_form(ctx, node).method_count)
            return XR_XIR_BAD_STRUCTURE;
        node = source_interface_decl_form(ctx, node).methods[member];
    } else if (signature->family == XR_XIR_TYPED_CALL_FUNCTION || signature->family == XR_XIR_TYPED_CALL_CONSTRUCTOR) {
        if (signature->function >= ctx->function_count) return XR_XIR_BAD_STRUCTURE;
        SourceFunction declaration = ctx->bodies[signature->function];
        node = declaration.node;
        cached = declaration.call_parameter_names;
        if (declaration.call_parameter_namespace) {
            *output=(XrXirTypedCallDeclarationNames){cached,signature->count};return XR_XIR_OK;
        }
        if (declaration.checked_library) return XR_XIR_BAD_TYPE;
    } else return XR_XIR_BAD_TYPE;
    if (cached) {
        *output = (XrXirTypedCallDeclarationNames){cached, signature->count};
        return XR_XIR_OK;
    }
    SourceParameter **parameters = NULL;
    int count = 0;
    bool explicit_receiver = signature->runs_member;
    if (node && source_is_method(ctx, node)) {
        parameters = source_method_decl_form(ctx, node).params; count = source_method_decl_form(ctx, node).param_count;
    } else if (node && source_item(ctx, node) == XR_HIR_DEF_FUNCTION) {
        explicit_receiver |= (source_definition(ctx, node)->flags & XR_HIR_DEF_HASH_FIELDS) != 0;
        parameters = source_function_decl_form(ctx, node).params; count = source_function_decl_form(ctx, node).param_count;
    } else if (node && source_is_interface_method(ctx, node)) {
        parameters = source_interface_method_form(ctx, node).params; count = source_interface_method_form(ctx, node).param_count;
    } else if (node && source_is(node, XR_HIR_NODE_CLOSURE)) {
        return XR_XIR_BAD_TYPE;
    } else if (signature->count != signature->parameter_offset) {
        return XR_XIR_BAD_STRUCTURE;
    }
    /* A function that a member runs declares its receiver as a parameter. */
    const uint32_t offset = explicit_receiver ? 0 : signature->parameter_offset;
    if (count < 0 || (count && !parameters) || offset > signature->count ||
        (uint32_t)count != signature->count - offset) return XR_XIR_BAD_STRUCTURE;
    XrXirLiteral *names = signature->count ? source_alloc(ctx, signature->count, sizeof(*names)) : NULL;
    if (signature->count && !names) return ctx->diagnostic.status;
    for (uint32_t p = 0; p < offset; ++p) names[p] = (XrXirLiteral){0};
    for (int p = 0; p < count; ++p) {
        if (!source_request_poll(ctx, node)) return ctx->diagnostic.status;
        const SourceParameter *parameter = parameters[p];
        if (!parameter) return XR_XIR_BAD_STRUCTURE;
        if (source_parameter_form(ctx, parameter).pattern) {
            names[(uint32_t)p + offset] = (XrXirLiteral){0};
            continue;
        }
        if (!source_parameter_form(ctx, parameter).name || !*source_parameter_form(ctx, parameter).name) return XR_XIR_BAD_STRUCTURE;
        const char *name = source_owned_text(ctx, source_parameter_form(ctx, parameter).name);
        if (!name) return ctx->diagnostic.status;
        size_t length = source_text_size(ctx, name);
        if (length > UINT32_MAX) return XR_XIR_OVERFLOW;
        names[(uint32_t)p + offset] = (XrXirLiteral){name, (uint32_t)length};
    }
    if (!requirement) {
        ctx->bodies[signature->function].call_parameter_names = names;
        ctx->bodies[signature->function].call_parameter_namespace = true;
    }
    *output = (XrXirTypedCallDeclarationNames){names, signature->count};
    return XR_XIR_OK;
}
