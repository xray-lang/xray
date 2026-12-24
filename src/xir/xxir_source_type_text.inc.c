/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_type_text.inc.c - Text that a library function gives for a type
 *
 * KEY CONCEPT:
 *   The library has one function for what a value shows and one for the name of
 *   a variant, each with an implementation for each type. A use here is a plain
 *   call. The program tree has seen to the implementation.
 */
static bool source_library_value_call(SourceContext *ctx, SourceNode *node, XrHirLibrary library,
    SourceValue input, SourceValue *value) {
    const SourceName *target = source_tree_name(ctx, ctx->tree->view.library[library]);
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    if (!target || target->kind != SOURCE_FUNCTION)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "a value of this type cannot be shown as text");
    XrXirInstruction call = {.op = XR_XIR_CALL, .type = ctx->functions[target->index].result, .immediate = target->index};
    return source_type_arguments(ctx, node, &input.type, 1, &call) &&
        source_recipe_group(ctx, call, &input, 1, value);
}

static bool source_enum_description(SourceContext *ctx, SourceNode *node, XrXirType type,
    XrXirTypeDescription *description) {
    XrXirStatus status = xr_xir_compile_type_description(&ctx->compile, &ctx->types, type, description);
    if (status == XR_XIR_OK && (description->kind != XR_XIR_TYPE_NOMINAL ||
            description->nominal_kind != XR_XIR_NOMINAL_ENUM))
        status = XR_XIR_BAD_TYPE;
    return status == XR_XIR_OK || source_fail(ctx, node, status, status == XR_XIR_BUDGET ?
        "enum identity budget exhausted" : "enum identity requires a declared enum type");
}

/* `value.name` and `value.toString()`; `member` is the node that names it. */
static bool source_enum_member_call(SourceContext *ctx, SourceNode *node, SourceNode *member, SourceValue receiver,
    XrHirLibrary library, SourceValue *value) {
    XrXirTypeDescription description = {0};
    if (!source_enum_description(ctx, node, receiver.type, &description)) return false;
    const bool shown = library == XR_HIR_LIBRARY_TEXT;
    const uint32_t named = ctx->nominal_variants[description.declaration][description.variant_count + (shown ? 2 : 1)];
    return source_query_target_token_reference(ctx, member, named, shown ? XR_XIR_SOURCE_CALL : XR_XIR_SOURCE_READ) &&
        source_library_value_call(ctx, node, library, receiver, value);
}

/* What `print` and a template show, which leaves out variants with a payload. */
static bool source_enum_display(SourceContext *ctx, SourceNode *node, SourceValue input, SourceValue *value) {
    XrXirTypeDescription description = {0};
    if (source_interface_value(ctx, input.type))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "a value of this type cannot be shown as text");
    if (!source_enum_description(ctx, node, input.type, &description)) return false;
    return description.field_count || description.instance->argument_count ?
        source_fail(ctx, node, XR_XIR_BAD_TYPE, "a value of this type cannot be shown as text") :
        source_library_value_call(ctx, node, XR_HIR_LIBRARY_TEXT, input, value);
}

/* The same text for a value that is known while the program compiles. */
static bool source_enum_spelling(SourceContext *ctx, SourceNode *node, const XrXirTypeDescription *description,
    uint32_t variant, XrXirLiteral *text) {
    const XrXirLiteral owner = description->name, name = description->variants[variant].name;
    const uint64_t length = (uint64_t)owner.length + 1 + name.length;
    if (length > UINT32_MAX)
        return source_fail(ctx, node, XR_XIR_BUDGET, "enum identity string budget exhausted");
    char *bytes = source_alloc(ctx, (size_t)length, 1);
    if (!bytes || !source_copy_bytes(ctx, node, bytes, owner.bytes, owner.length)) return false;
    bytes[owner.length] = '.';
    *text = (XrXirLiteral){bytes, (uint32_t)length};
    return source_copy_bytes(ctx, node, bytes + owner.length + 1, name.bytes, name.length);
}
