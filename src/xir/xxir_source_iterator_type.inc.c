/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_iterator_type.inc.c - Governed Iterator type identity and declaration use
 *
 * KEY CONCEPT:
 *   A governed signature grants only its corresponding canonical pull operation.
 */
static bool source_iterator_type(SourceContext *ctx, XrXirType element, XrXirType error, XrXirType *type) {
    if (xr_xir_type_is_cell(&ctx->types, element))
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "Iterator element cannot be a place");
    return source_intern_type(ctx,
        (XrXirTypeNode) {.kind = XR_XIR_TYPE_ITERATOR, .element = element, .result = error}, type);
}
static bool source_native_iterator_type(SourceContext *ctx, SourceTypeRef *ref, XrXirType *type) {
    const XrNativeTypeDeclaration *native = source_native_find(ctx, source_type_ref_form(ctx, ref).name);
    if (!native || native->id != XR_NATIVE_DECLARATION_ITERATOR || (source_type_ref_form(ctx, ref).nchildren != 1 && source_type_ref_form(ctx, ref).nchildren != 2) || !source_type_ref_form(ctx, ref).children ||
        source_native_type_shadowed(ctx, source_type_ref_form(ctx, ref).name))
        return source_builtin_shape_refused(ctx, ref, 1, 2, "this name does not stand for the built-in Iterator here");
    if (ctx->depth >= 128) return source_fail(ctx, NULL, XR_XIR_BUDGET, "source type depth exhausted");
    ++ctx->depth; XrXirType element,error=XR_XIR_NEVER;
    bool ok = true;
    if (source_type_ref_form(ctx, ref).children[0] && source_type_kind(source_type_ref_form(ctx, ref).children[0]) == XR_HIR_SYNTAX_NULL) element = XR_XIR_UNIT;
    else ok = source_type(ctx, source_type_ref_form(ctx, ref).children[0], &element);
    if (ok && source_type_ref_form(ctx, ref).nchildren==2) ok=source_error_type_ref(ctx,source_type_ref_form(ctx, ref).children[1],&error);
    --ctx->depth;
    return ok && source_iterator_type(ctx, element, error, type);
}
static const XrNativeMemberDeclaration *source_iterator_member(SourceContext *ctx,SourceNode *node,const char *name) {
    const XrNativeTypeDeclaration *native=xr_native_declaration_by_id(XR_NATIVE_DECLARATION_ITERATOR);
    const XrNativeMemberDeclaration *member=source_native_member(ctx,native,name);
    if(!((ctx)->diagnostic.status == XR_XIR_OK)) return NULL;
    if(!member || !member->is_public || !member->is_method || member->is_static ||
        member->parameter_count!=(member->operation==XR_NATIVE_OPERATION_ITERATOR_NTH ? 1u : 0u) ||
        (member->operation!=XR_NATIVE_OPERATION_ITERATOR_HAS_NEXT && member->operation!=XR_NATIVE_OPERATION_ITERATOR_NEXT &&
        member->operation!=XR_NATIVE_OPERATION_ITERATOR_NTH)) {
        source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0380: an Iterator has no such member");return NULL;
    }
    return member;
}
