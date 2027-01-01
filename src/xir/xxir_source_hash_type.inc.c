/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_hash_type.inc.c - Governed Map and Set type applications
 *
 * KEY CONCEPT:
 *   The complete module must prove each key's Hashable obligation.
 */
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
    return source_intern_type(ctx,
        (XrXirTypeNode) {.kind = kind, .element = arguments[0], .result = arguments[1]}, type);
}
