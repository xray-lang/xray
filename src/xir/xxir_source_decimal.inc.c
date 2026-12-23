/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_decimal.inc.c - Governed decimal text conversion
 *
 * KEY CONCEPT:
 *   Lexical binding precedes declaration admission and executable selection.
 *   tryParse is the only operation. The library writes parse on top of it.
 */
/* The scalar whose conversion this member names, or unit. */
static XrXirType source_decimal_static_receiver(SourceContext *ctx, const SourceMemberAccessForm *member) {
    SourceNode *object = member->object;
    if (!object || !source_is_name(object) || !source_variable_form(ctx, object).name) return XR_XIR_UNIT;
    if (!source_text_same(ctx, NULL, member->name, "parse") && !source_text_same(ctx, NULL, member->name, "tryParse"))
        return XR_XIR_UNIT;
    const char *name = source_variable_form(ctx, object).name;
    const XrXirType scalar = source_text_same(ctx, object, name, "f64") ? XR_XIR_F64 :
        source_text_same(ctx, object, name, "bool") ? XR_XIR_BOOL :
        source_text_same(ctx, object, name, "i64") ? XR_XIR_I64 : XR_XIR_UNIT;
    return scalar != XR_XIR_UNIT && source_native_type_shadowed(ctx, name) ? XR_XIR_UNIT : scalar;
}
/* `i64.tryParse(text)` is one instruction. `i64.parse(text)` runs a function of the library. */
static bool source_decimal_static_call(SourceContext *ctx, SourceNode *node, XrXirType scalar, SourceValue *value) {
    const SourceCallExprForm call = source_call_expr_form(ctx, node);
    const SourceMemberAccessForm access = source_member_access_form(ctx, call.callee);
    const XrNativeTypeDeclaration *native = xr_native_declaration_by_id(scalar == XR_XIR_I64 ?
        XR_NATIVE_DECLARATION_INTEGER : scalar == XR_XIR_BOOL ? XR_NATIVE_DECLARATION_BOOLEAN : XR_NATIVE_DECLARATION_FLOAT);
    if (!source_native_admit(ctx, native)) return false;
    const XrNativeMemberDeclaration *member = source_native_member(ctx, native, access.name);
    const uint32_t owner = member ? source_primitive_declaration(ctx, native) : 0;
    if (!owner || !source_query_target_token_reference(ctx, access.object, owner, XR_XIR_SOURCE_READ)) return false;
    if (member->function) return source_library_member_call(ctx, node, NULL, (SourceSubstitution){0}, value);
    const XrXirType text = XR_XIR_STRING;
    SourceValue input;
    XrXirType result;
    uint32_t supplied;
    return source_native_read_arguments(ctx, node, &(SourceNativeReadInput){.parameters = &text, .minimum = 1, .maximum = 1,
            .values = &input, .supplied = &supplied, .diagnostic = "tryParse takes one string",
            .native_owner = native->id}) &&
        source_primitive_member_reference(ctx, call.callee, native, member) &&
        source_nullable_type(ctx, scalar, &result) &&
        source_recipe_record(ctx, (XrXirInstruction){scalar == XR_XIR_I64 ? XR_XIR_I64_TRY_PARSE :
            scalar == XR_XIR_BOOL ? XR_XIR_BOOL_TRY_PARSE : XR_XIR_F64_TRY_PARSE, result, {input.id}, {0}, 0, {0}}, value);
}
