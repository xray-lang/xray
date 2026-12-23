/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_pointer_type.inc.c - Exact byte-pointer type annotations
 *
 * KEY CONCEPT:
 *   A canonical pointer descriptor specifies element width and maximum access.
 *   Its type spelling supplies neither an address nor an origin permission.
 */
static bool source_pointer_type_ref(SourceContext *ctx,SourceTypeRef *ref,XrXirType *output) {
    if (source_type_ref_form(ctx, ref).nchildren!=1 || !source_type_ref_form(ctx, ref).children || source_native_type_shadowed(ctx,source_type_ref_form(ctx, ref).name))
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"pointer annotation requires one unshadowed element type");
    if (ctx->depth>=128) return source_fail(ctx,NULL,XR_XIR_BUDGET,"source type depth exhausted");
    ++ctx->depth;XrXirType element=XR_XIR_UNIT;
    bool ok=source_type(ctx,source_type_ref_form(ctx, ref).children[0],&element);--ctx->depth;
    if (!ok) return false;
    if (element!=XR_XIR_U8)
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"only byte pointer elements are currently executable");
    uint32_t kind=source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Ptr")?XR_XIR_TYPE_PTR:XR_XIR_TYPE_MUT_PTR;
    return source_intern_type(ctx,(XrXirTypeNode){.kind=kind,.element=element},output);
}
