/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_channel_type.inc.c - Governed Channel type identity and declaration use
 *
 * KEY CONCEPT:
 *   A type descriptor alone grants no authority to execute a native member.
 */
static bool source_channel_declaration(SourceContext *ctx, XrNativeDeclarationId id,
    SourceChannelDeclaration *owner) {
    if (owner->declaration) return true;
    const XrNativeTypeDeclaration *native = xr_native_declaration_by_id(id);
    if (!source_native_admit(ctx, native)) return false;
    if (native->parameter_count!=1 || !native->parameter_names || !native->parameter_names[0])
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"native declaration requires one named type parameter");
    XrXirSourceQueryModule *modules = source_query_append(ctx, ctx->query.modules,
        &ctx->query.module_count, &ctx->query_module_capacity, sizeof(*modules));
    if (!modules) return false;
    ctx->query.modules = modules; owner->module = ctx->query.module_count - 1;
    modules[owner->module] = (XrXirSourceQueryModule) {native->identity, native->source_path, native->source_fingerprint};
    SourceName symbol = {0}; symbol.name = source_owned_text(ctx, native->name);
    if (!symbol.name || !source_query_declare(ctx, &symbol,
        id == XR_NATIVE_DECLARATION_CHANNEL ? XR_XIR_SOURCE_FUNCTION : XR_XIR_SOURCE_TYPE, 0,
        (XrXirSourceRange) {owner->module, (int) native->line, (int) native->column,
            (int) native->line, (int) (native->column + strlen(native->name))})) return false;
    owner->declaration = symbol.declaration;
    XrXirConstraint *constraints = source_alloc(ctx, 1, sizeof(*constraints));
    if (!constraints) return false;
    *constraints = (XrXirConstraint) {XR_XIR_CONSTRAINT_SENDABLE, NULL, 0};
    XrXirSourceDeclaration *record = (XrXirSourceDeclaration *) &ctx->query.declarations[symbol.declaration - 1];
    record->native_identity = native->id; record->exported = true;
    record->generic_parameter_count = 1; record->generic_constraints = constraints;
    SourceName parameter = {0}; parameter.name = source_owned_text(ctx, native->parameter_names[0]);
    if (!parameter.name || !source_query_declare(ctx, &parameter, XR_XIR_SOURCE_TYPE_PARAMETER,
        owner->declaration, (XrXirSourceRange) {owner->module, 0, 0, 0, 0})) return false;
    record = (XrXirSourceDeclaration *) &ctx->query.declarations[parameter.declaration - 1];
    record->type = (XrXirSourceType) {(XrXirType) XR_XIR_TYPE_PARAMETER_BASE, owner->declaration, true};
    return true;
}
static bool source_endpoint_type(SourceContext *ctx, XrXirType element, bool sender, XrXirType *type) {
    if (xr_xir_type_is_cell(&ctx->types, element))
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "E0358: channel endpoints require a Sendable element type");
    return source_channel_declaration(ctx, sender ? XR_NATIVE_DECLARATION_SENDER : XR_NATIVE_DECLARATION_RECEIVER,
        sender ? &ctx->sender : &ctx->receiver) && source_intern_type(ctx,
        (XrXirTypeNode) {.kind = sender ? XR_XIR_TYPE_SENDER : XR_XIR_TYPE_RECEIVER, .element = element}, type);
}

static bool source_native_channel_type(SourceContext *ctx, SourceTypeRef *ref, XrXirType *type) {
    const XrNativeTypeDeclaration *native = source_native_find(ctx, source_type_ref_form(ctx, ref).name);
    if (native && native->id == XR_NATIVE_DECLARATION_CHANNEL)
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "Channel constructs a pair; declare a Sender<T> or Receiver<T> endpoint");
    if (!native || (native->id != XR_NATIVE_DECLARATION_SENDER && native->id != XR_NATIVE_DECLARATION_RECEIVER) ||
        source_type_ref_form(ctx, ref).nchildren != 1 || !source_type_ref_form(ctx, ref).children || source_native_type_shadowed(ctx, source_type_ref_form(ctx, ref).name))
        return source_builtin_shape_refused(ctx, ref, 1, 1,
            "this name does not stand for the built-in Sender or Receiver here");
    bool sender = native->id == XR_NATIVE_DECLARATION_SENDER;
    SourceChannelDeclaration *owner = sender ? &ctx->sender : &ctx->receiver;
    if (ctx->depth >= 128) return source_fail(ctx, NULL, XR_XIR_BUDGET, "source type depth exhausted");
    ++ctx->depth; XrXirType element;
    bool ok = true;
    if (source_type_ref_form(ctx, ref).children[0] && source_type_kind(source_type_ref_form(ctx, ref).children[0]) == XR_HIR_SYNTAX_NULL) element = XR_XIR_UNIT;
    else ok = source_type(ctx, source_type_ref_form(ctx, ref).children[0], &element);
    --ctx->depth;
    if (!ok || !source_endpoint_type(ctx, element, sender, type)) return false;
    XrXirSourceRange range = {ctx->module, source_type_ref_form(ctx, ref).line, source_type_ref_form(ctx, ref).column, source_type_ref_form(ctx, ref).line, source_type_ref_form(ctx, ref).column};
    return source_query_target_reference(ctx, range, owner->declaration, XR_XIR_SOURCE_TYPE_USE);
}
