/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_atomic.inc.c - Closed declaration proof and governed type queries
 */
static bool source_native_atomic_type(SourceContext *ctx,SourceTypeRef *ref,XrXirType *type) {
    const XrNativeTypeDeclaration *native=source_native_find(ctx,source_type_ref_form(ctx, ref).name);
    if (!native || native->id!=XR_NATIVE_DECLARATION_ATOMIC || source_type_ref_form(ctx, ref).nchildren!=1 || !source_type_ref_form(ctx, ref).children ||
        source_native_type_shadowed(ctx,source_type_ref_form(ctx, ref).name))
        return source_builtin_shape_refused(ctx, ref, 1, 1, "this name does not stand for the built-in Atomic here");
    if (ctx->depth>=128) return source_fail(ctx,NULL,XR_XIR_BUDGET,"source type depth exhausted");
    ++ctx->depth;XrXirType element;
    bool ok=source_type(ctx,source_type_ref_form(ctx, ref).children[0],&element);--ctx->depth;
    /* The module's authentic definition environment proves the element after
     * all signatures and explicit conformances have been constructed. */
    return ok && source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_ATOMIC,.element=element},type);
}
