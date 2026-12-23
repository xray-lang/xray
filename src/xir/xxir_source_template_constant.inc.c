/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Known fragments borrow immutable source bytes until the final literal is
 * assembled. Scalar display shares the VM/CTFE formatter and its spelling. */
#include "xxir_output.h"
#include "xxir_compile_domain.h"
#include "xxir_format.h"
#include "xxir_enum.h"

static XrXirStatus source_comptime_value_status(XrXirValueStatus);

static SourceConstantObject source_constant_object(SourceContext *ctx, SourceNode *node, XrXirType type) {
    while (node && source_form(ctx, node) == AST_GROUPING) node = source_grouping_form(ctx, node);
    if (node && source_form(ctx, node) == AST_LITERAL_NULL && xr_xir_type_is_nullable(&ctx->types, type))
        return (SourceConstantObject){.is_null=true};
    if (node && source_form(ctx, node) == AST_COMPTIME_EXPR)
        return (SourceConstantObject){.value=source_closed_operand(ctx, node)};
    SourceName *binding = node ? source_constant_binding(ctx, node) : NULL;
    if (binding && !binding->mutable && binding->type == type) return binding->constant_object;
    return (SourceConstantObject){0};
}

typedef struct SourceTemplatePart {
    XrXirLiteral text;
    char scalar[XR_XIR_SCALAR_TEXT_BYTES];
} SourceTemplatePart;

static bool source_constant_object_text(SourceContext *ctx, SourceNode *node, const XrXirValue *object, XrXirLiteral *out) {
    const XrXirTypeArena *arena = xr_xir_value_arena(object);
    XrXirDomain *domain = NULL;
    XrXirValueStatus status = xr_xir_compile_value_domain_borrow(ctx->compile.resources, object, arena, &domain);
    XrXirValueAdmission admission = {.arena=arena,.domain=domain,.scratch_bytes=XR_XIR_CTFE_MAX_FRAME_BYTES};
    XrXirValue text = {0};
    if (status == XR_XIR_VALUE_OK) status = xr_xir_value_display_text(object, &admission, &text);
    const char *bytes = NULL;
    size_t length = 0;
    bool ok = status == XR_XIR_VALUE_OK && xr_xir_string_view(&text, &bytes, &length);
    if (!ok) source_fail(ctx, node, status == XR_XIR_VALUE_OK ? XR_XIR_BAD_STRUCTURE : source_comptime_value_status(status),
        "could not format the constant interpolation value");
    else if (length > UINT32_MAX) ok = source_fail(ctx, node, XR_XIR_BUDGET, "constant string exceeds the literal length limit");
    else {
        char *copy = length ? source_alloc(ctx, length, 1) : NULL;
        ok = !length || (copy && source_copy_bytes(ctx, node, copy, bytes, length));
        if (ok) *out = (XrXirLiteral){copy,(uint32_t)length};
    }
    xr_xir_value_drop(&text);
    return ok;
}

static bool source_template_part(SourceContext *ctx, SourceNode *node, SourceValue input, SourceTemplatePart *part, bool *known) {
    XrXirConstantKey key;
    if (!source_collection_key(ctx, node, input, &key)) return false;
    *known = true;
    if (key.kind == XR_XIR_KEY_STRING) {
        part->text = key.string;
        return true;
    }
    if (key.kind == XR_XIR_KEY_SCALAR) {
        XrXirValue scalar = {.type=input.type,.payload=xr_integer_signed_from_bits(key.bits)};
        const char *bytes = NULL;
        size_t length = 0;
        if (!xr_xir_scalar_text(&scalar, part->scalar, &bytes, &length))
            return source_fail(ctx, node, XR_XIR_BAD_VALUE, "invalid constant scalar for interpolation");
        part->text = (XrXirLiteral){bytes,(uint32_t)length};
        return true;
    }
    SourceConstantObject object = source_constant_object(ctx, node, input.type);
    if (xr_xir_type_is_enum(&ctx->types, input.type) && (key.kind == XR_XIR_KEY_ENUM || object.value)) {
        uint64_t variant = key.bits;
        if (object.value) {
            uint32_t ordinal;
            if (xr_xir_enum_variant(object.value, &ordinal) != XR_XIR_VALUE_OK)
                return source_fail(ctx, node, XR_XIR_BAD_VALUE, "invalid constant enum for interpolation");
            variant = ordinal;
        }
        XrXirTypeDescription desc = {0};
        XrXirStatus status = xr_xir_compile_type_description(&ctx->compile, &ctx->types, input.type, &desc);
        if (status != XR_XIR_OK || desc.field_count || desc.instance->argument_count || variant >= desc.variant_count)
            return source_fail(ctx, node, status == XR_XIR_OK ? XR_XIR_BAD_TYPE : status, "value has no admitted builtin display");
        return source_enum_spelling(ctx, node, &desc, (uint32_t)variant, true, &part->text);
    }
    if ((object.value || object.is_null) && !xr_xir_type_is_struct(&ctx->types, input.type)) {
        XrXirStatus status = xir_display_type(&ctx->compile, &ctx->types, input.type, ctx->request);
        if (status != XR_XIR_OK) return source_fail(ctx, node, status, "value has no admitted builtin display");
        if (object.value) return source_constant_object_text(ctx, node, object.value, &part->text);
        part->text = (XrXirLiteral){"null",4};
        return true;
    }
    *known = false;
    return ctx->diagnostic.status == XR_XIR_OK;
}

static bool source_template_literal(SourceContext *ctx, SourceNode *node, const SourceTemplatePart *parts, int count, SourceValue *value) {
    uint32_t length = 0;
    for (int i = 0; i < count; ++i) {
        if (!(i % 64) && !source_request_poll(ctx, node)) return false;
        if (parts[i].text.length > UINT32_MAX - length)
            return source_fail(ctx, node, XR_XIR_BUDGET, "constant string exceeds the literal length limit");
        length += parts[i].text.length;
    }
    char *bytes = length ? source_alloc(ctx, length, 1) : NULL;
    if (length && !bytes) return false;
    uint32_t offset = 0;
    for (int i = 0; i < count; ++i) {
        if (!(i % 64) && !source_request_poll(ctx, node)) return false;
        XrXirLiteral part = parts[i].text;
        if (part.length && !source_copy_bytes(ctx, node, bytes + offset, part.bytes, part.length)) return false;
        offset += part.length;
    }
    return source_string_literal(ctx, node, bytes, length, value);
}
