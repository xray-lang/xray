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
static bool source_endpoint_type(SourceContext *ctx, XrXirType element, bool sender, XrXirType *type) {
    if (xr_xir_type_is_cell(&ctx->types, element))
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "E0358: channel endpoints require a Sendable element type");
    return source_intern_type(ctx, (XrXirTypeNode) {.kind = sender ? XR_XIR_TYPE_SENDER : XR_XIR_TYPE_RECEIVER, .element = element}, type);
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
    if (ctx->depth >= 128) return source_fail(ctx, NULL, XR_XIR_BUDGET, "source type depth exhausted");
    ++ctx->depth; XrXirType element;
    bool ok = true;
    if (source_type_ref_form(ctx, ref).children[0] && source_type_kind(source_type_ref_form(ctx, ref).children[0]) == XR_HIR_SYNTAX_NULL) element = XR_XIR_UNIT;
    else ok = source_type(ctx, source_type_ref_form(ctx, ref).children[0], &element);
    --ctx->depth;
    return ok && source_endpoint_type(ctx, element, sender, type);
}
