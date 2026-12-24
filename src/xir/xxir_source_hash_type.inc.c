/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_hash_type.inc.c - Governed Map and Set type applications
 *
 * KEY CONCEPT:
 *   Ordered native binders and query provenance belong to the source owner;
 *   the complete module must prove each key's Hashable obligation.
 */
static bool source_hash_declaration_matches(SourceContext *ctx, uint32_t id, uint32_t module,
    XrXirSourceDeclarationKind kind, uint32_t parent, uint32_t identity) {
    if (id && id <= ctx->query.declaration_count && module < ctx->query.module_count) {
        const XrXirSourceDeclaration *row = &ctx->query.declarations[id - 1];
        if (row->id == id && row->kind == kind && row->parent == parent &&
            row->range.module == module && row->native_identity == identity) return true;
    }
    return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "hash declaration identity changed");
}
static bool source_hash_declare_type(SourceContext *ctx,
    const XrNativeTypeDeclaration *native, SourceHashDeclarations *owner) {
    if (!source_native_admit(ctx, native)) return false;
    XrXirSourceQueryModule *modules = source_query_append(ctx, ctx->query.modules,
        &ctx->query.module_count, &ctx->query_module_capacity, sizeof(*modules));
    if (!modules) return false;
    ctx->query.modules = modules;
    uint32_t module = ctx->query.module_count - 1;
    modules[module] = (XrXirSourceQueryModule) {native->identity, native->source_path, native->source_fingerprint};
    SourceName symbol = {0}; symbol.name = source_owned_text(ctx, native->name);
    if (!symbol.name) return false;
    XrXirSourceRange range = {module, (int) native->line, (int) native->column,
        (int) native->line, (int) (native->column + source_text_size(ctx, native->name))};
    if (!source_query_declare(ctx, &symbol, XR_XIR_SOURCE_TYPE, 0, range)) return false;
    uint32_t declaration = symbol.declaration;
    XrXirConstraint *constraints = source_alloc(ctx, native->parameter_count, sizeof(*constraints));
    if (!constraints) return false;
    for (uint32_t p = 0; p < native->parameter_count; ++p)
        constraints[p] = (XrXirConstraint) {.markers = p ? 0 : XR_XIR_CONSTRAINT_HASHABLE};
    XrXirSourceDeclaration *record = (XrXirSourceDeclaration *) &ctx->query.declarations[declaration - 1];
    record->native_identity = native->id; record->exported = true;
    record->generic_parameter_count = native->parameter_count; record->generic_constraints = constraints;
    for (uint32_t p = 0; p < native->parameter_count; ++p) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        SourceName parameter = {0}; parameter.name = source_owned_text(ctx, native->parameter_names[p]);
        if (!parameter.name || !source_query_declare(ctx, &parameter, XR_XIR_SOURCE_TYPE_PARAMETER,
            declaration, (XrXirSourceRange) {module, 0, 0, 0, 0})) return false;
        record = (XrXirSourceDeclaration *) &ctx->query.declarations[parameter.declaration - 1];
        record->type = (XrXirSourceType) {(XrXirType) (XR_XIR_TYPE_PARAMETER_BASE + p), declaration, true};
    }
    /* Publish only after every binder has its owned constraint and type. */
    owner->module = module;
    owner->declaration = declaration;
    return true;
}
static SourceHashDeclarations *source_hash_declarations(SourceContext *ctx, const XrNativeTypeDeclaration *native) {
    if (ctx->diagnostic.status != XR_XIR_OK) return NULL;
    SourceHashDeclarations *owner;
    if (native == xr_native_declaration_by_id(XR_NATIVE_DECLARATION_MAP)) owner = &ctx->map_declarations;
    else if (native == xr_native_declaration_by_id(XR_NATIVE_DECLARATION_SET)) owner = &ctx->set_declarations;
    else {
        source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "hash declaration owner is missing");
        return NULL;
    }
    if (!owner->declaration) return source_hash_declare_type(ctx, native, owner) ? owner : NULL;
    return source_hash_declaration_matches(ctx, owner->declaration, owner->module,
        XR_XIR_SOURCE_TYPE, 0, native->id) ? owner : NULL;
}
static bool source_native_hash_declaration(SourceContext *ctx,
    const XrNativeTypeDeclaration *native, uint32_t *output) {
    SourceHashDeclarations *owner = source_hash_declarations(ctx, native);
    if (!owner) return false;
    *output = owner->declaration;
    return true;
}
static bool source_native_hash_type(SourceContext *ctx, SourceTypeRef *ref, XrXirType *type) {
    const XrNativeTypeDeclaration *native = source_native_find(ctx, source_type_ref_form(ctx, ref).name);
    if (!native || (native->id != XR_NATIVE_DECLARATION_MAP && native->id != XR_NATIVE_DECLARATION_SET) ||
        (source_type_ref_form(ctx, ref).nchildren < 0 || (uint32_t)source_type_ref_form(ctx, ref).nchildren != native->parameter_count) || !source_type_ref_form(ctx, ref).children || source_native_type_shadowed(ctx, source_type_ref_form(ctx, ref).name))
        return source_builtin_shape_refused(ctx, ref, native && native->id == XR_NATIVE_DECLARATION_MAP ? 2 : 1,
            native && native->id == XR_NATIVE_DECLARATION_MAP ? 2 : 1,
            "this name does not stand for the built-in Map or Set here");
    if (ctx->depth >= 128) return source_fail(ctx, NULL, XR_XIR_BUDGET, "source type depth exhausted");
    XrXirType arguments[2] = {XR_XIR_UNIT, XR_XIR_UNIT};
    ++ctx->depth;
    bool ok = true;
    for (uint32_t p = 0; ok && p < native->parameter_count; ++p) {
        ok = source_type(ctx, source_type_ref_form(ctx, ref).children[p], &arguments[p]);
        if (ok && (arguments[p] == XR_XIR_UNIT || xr_xir_type_is_cell(&ctx->types, arguments[p])))
            ok = source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "hash container argument must be an ordinary copyable storable type");
    }
    --ctx->depth;
    if (!ok) return false;
    XrXirTypeKind kind = native->id == XR_NATIVE_DECLARATION_MAP ? XR_XIR_TYPE_MAP : XR_XIR_TYPE_SET;
    uint32_t declaration = 0;
    if (!source_intern_type(ctx, (XrXirTypeNode) {.kind = kind, .element = arguments[0], .result = arguments[1]}, type) ||
        !source_native_hash_declaration(ctx, native, &declaration)) return false;
    XrXirSourceRange range = {ctx->module, source_type_ref_form(ctx, ref).line, source_type_ref_form(ctx, ref).column, source_type_ref_form(ctx, ref).line, source_type_ref_form(ctx, ref).column};
    size_t length = source_text_size(ctx, source_type_ref_form(ctx, ref).name);
    if (range.column > 0 && length <= (size_t) (INT_MAX - range.column)) range.end_column += (int) length;
    return source_query_target_reference(ctx, range, declaration, XR_XIR_SOURCE_TYPE_USE);
}
