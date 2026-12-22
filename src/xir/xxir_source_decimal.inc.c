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
 *   parse is a throwing function over tryParse, which stays the only operation.
 */
/* The scalar this spelling names. Discovery asks before any name is bound, so
 * a declaration that shadows the type is not considered here. */
static XrXirType source_decimal_static_spelling(SourceContext *ctx, const MemberAccessNode *member) {
    AstNode *object = member->object;
    if (!object || object->type != AST_VARIABLE || !object->as.variable.name) return XR_XIR_UNIT;
    if (!source_text_same(ctx, NULL, member->name, "parse") && !source_text_same(ctx, NULL, member->name, "tryParse"))
        return XR_XIR_UNIT;
    const char *name = object->as.variable.name;
    return source_text_same(ctx, object, name, "f64") ? XR_XIR_F64 :
        source_text_same(ctx, object, name, "bool") ? XR_XIR_BOOL :
        source_text_same(ctx, object, name, "i64") ? XR_XIR_I64 : XR_XIR_UNIT;
}
static XrXirType source_decimal_static_receiver(SourceContext *ctx, const MemberAccessNode *member) {
    XrXirType scalar = source_decimal_static_spelling(ctx, member);
    return scalar != XR_XIR_UNIT && source_native_type_shadowed(ctx, member->object->as.variable.name) ?
        XR_XIR_UNIT : scalar;
}
static bool source_decimal_member_reference(SourceContext *ctx, SourceDecimalQuery *query, AstNode *node,
    const XrNativeTypeDeclaration *native, const XrNativeMemberDeclaration *member, uint32_t *declaration) {
    if (!query->declaration) query->declaration = source_primitive_declaration(ctx,native);
    if (!query->declaration) return false;
    if (!*declaration) *declaration = source_primitive_member_declaration(ctx,query->declaration,member);
    if (!*declaration) return false;
    return source_query_target_token_reference(ctx, node->as.member_access.object, query->declaration, XR_XIR_SOURCE_READ) &&
        source_query_target_token_reference(ctx, node, *declaration, XR_XIR_SOURCE_CALL);
}
/* What one scalar's pair of conversions declares and executes. */
typedef struct SourceDecimalConversion {
    XrXirType scalar;
    XrNativeDeclarationId native;
    XrNativeOperation parse, try_parse;
    XrNativeTypeTerm value, nullable;
    XrXirOp operation;
    const char *helper, *signature, *contract;
} SourceDecimalConversion;
static const SourceDecimalConversion source_decimal_conversions[] = {
    {XR_XIR_I64, XR_NATIVE_DECLARATION_INTEGER, XR_NATIVE_OPERATION_I64_PARSE, XR_NATIVE_OPERATION_I64_TRY_PARSE,
        XR_NATIVE_TERM_I64, XR_NATIVE_TERM_NULLABLE_I64, XR_XIR_I64_TRY_PARSE, "$i64_parse%u",
        "(text: string) throws(NumberParseError) -> i64",
        "integer text conversion requires its exact owned static contract"},
    {XR_XIR_F64, XR_NATIVE_DECLARATION_FLOAT, XR_NATIVE_OPERATION_F64_PARSE, XR_NATIVE_OPERATION_F64_TRY_PARSE,
        XR_NATIVE_TERM_F64, XR_NATIVE_TERM_NULLABLE_F64, XR_XIR_F64_TRY_PARSE, "$f64_parse%u",
        "(text: string) throws(NumberParseError) -> f64",
        "binary64 text conversion requires its exact owned static contract"},
    {XR_XIR_BOOL, XR_NATIVE_DECLARATION_BOOLEAN, XR_NATIVE_OPERATION_BOOL_PARSE, XR_NATIVE_OPERATION_BOOL_TRY_PARSE,
        XR_NATIVE_TERM_BOOL, XR_NATIVE_TERM_NULLABLE_BOOL, XR_XIR_BOOL_TRY_PARSE, "$bool_parse%u",
        "(text: string) throws(NumberParseError) -> bool",
        "boolean text conversion requires its exact owned static contract"},
};
static bool source_decimal_try(SourceContext *ctx, const SourceDecimalConversion *conversion,
    SourceValue text, SourceValue *value) {
    XrXirType type;
    return source_nullable_type(ctx, conversion->scalar, &type) && source_recipe_record(ctx,
        (XrXirInstruction){conversion->operation, type, {text.id, 0}, {0}, 0, {0}}, value);
}
static bool source_decimal_throw(SourceContext *ctx, XrXirType error, uint32_t variant) {
    SourceValue failure;
    if (!source_recipe_group(ctx, (XrXirInstruction){XR_XIR_ENUM_NEW, error, {0}, {0}, variant, {0}}, NULL, 0, &failure) ||
        !source_recipe_record(ctx, (XrXirInstruction){XR_XIR_THROW, XR_XIR_UNIT, {failure.id}, {0}, 0, {0}}, NULL))
        return false;
    ctx->returned = true;
    return true;
}
/* Opens the block that runs when the text does not contain the mark. */
static bool source_decimal_without(SourceContext *ctx, SourceValue text, const char *mark, SourceGuard *guard) {
    const XrNativeTypeDeclaration *native = xr_native_declaration_by_id(XR_NATIVE_DECLARATION_STRING);
    const XrNativeIntrinsicDeclaration *contains = xr_native_intrinsic_for_member(native,
        xr_native_declaration_member(native, "contains"));
    if (!contains) return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "number parsing lost the String contains declaration");
    SourceValue arguments[2] = {text}, found;
    return source_string_literal(ctx, NULL, mark, 1, &arguments[1]) && source_recipe_group(ctx,
        (XrXirInstruction){XR_XIR_CALL_INTRINSIC, XR_XIR_BOOL, {0}, {0}, contains->id, {0}}, arguments, 2, &found) &&
        source_guard_open(ctx, found, true, guard);
}
/* The value, or the reason there is none. Only an integer can be out of
 * range: its text is then a number in the binary64 grammar with no fraction
 * and no exponent, which is the integer grammar. */
static bool source_decimal_parse_body(SourceContext *ctx, const SourceTextHelper *helper) {
    enum { INVALID_SYNTAX, OUT_OF_RANGE };
    const SourceDecimalConversion *conversion = source_decimal_conversions, *binary = conversion + 1;
    while (conversion->parse != helper->operation) ++conversion;
    SourceValue text = {.id=0, .type=XR_XIR_STRING}, result, present, answer;
    SourceGuard valid;
    if (!source_decimal_try(ctx, conversion, text, &result) || !source_recipe_record(ctx,
            (XrXirInstruction){XR_XIR_NULLABLE_IS_SOME, XR_XIR_BOOL, {result.id}, {0}, 0, {0}}, &present) ||
        !source_guard_open(ctx, present, false, &valid) || !source_recipe_record(ctx,
            (XrXirInstruction){XR_XIR_NULLABLE_UNWRAP, conversion->scalar, {result.id}, {0}, 0, {0}}, &answer) ||
        !source_recipe_record(ctx, (XrXirInstruction){XR_XIR_RETURN, XR_XIR_UNIT, {answer.id}, {0}, 0, {0}}, NULL))
        return false;
    ctx->returned = true;
    if (!source_guard_close(ctx, &valid)) return false;
    if (conversion->scalar == XR_XIR_I64) {
        static const char *const marks[] = {".", "e", "E"};
        SourceGuard numeric, without[3];
        if (!source_decimal_try(ctx, binary, text, &result) || !source_recipe_record(ctx,
                (XrXirInstruction){XR_XIR_NULLABLE_IS_SOME, XR_XIR_BOOL, {result.id}, {0}, 0, {0}}, &present) ||
            !source_guard_open(ctx, present, false, &numeric)) return false;
        for (uint32_t i = 0; i < 3; ++i) if (!source_decimal_without(ctx, text, marks[i], &without[i])) return false;
        if (!source_decimal_throw(ctx, helper->error, OUT_OF_RANGE)) return false;
        for (uint32_t i = 3; i--;) if (!source_guard_close(ctx, &without[i])) return false;
        if (!source_guard_close(ctx, &numeric)) return false;
    }
    return source_decimal_throw(ctx, helper->error, INVALID_SYNTAX) && finish_body(ctx);
}
static bool source_decimal_static_call(SourceContext *ctx, AstNode *node, XrXirType scalar, SourceValue *value) {
    CallExprNode *call = &node->as.call_expr;
    const SourceDecimalConversion *conversion = source_decimal_conversions;
    while (conversion->scalar != scalar) ++conversion;
    SourceDecimalQuery *query = scalar == XR_XIR_I64 ? &ctx->i64_parse :
        scalar == XR_XIR_BOOL ? &ctx->bool_parse : &ctx->f64_parse;
    const XrNativeTypeDeclaration *native = xr_native_declaration_by_id(conversion->native);
    if (!query->declaration && !source_native_admit(ctx,native)) return false;
    const XrNativeMemberDeclaration *member = source_native_member(ctx, native, call->callee->as.member_access.name);
    bool throws = member && member->operation == conversion->parse;
    if (!member || (!throws && member->operation != conversion->try_parse) || !member->is_public || !member->is_static ||
        !member->is_method || !member->lowered || member->receiver != XR_NATIVE_RECEIVER_READ ||
        member->parameter_count != 1 || member->parameters[0].type != XR_NATIVE_TERM_STRING ||
        member->parameters[0].optional || member->parameters[0].variadic ||
        member->result != (throws ? conversion->value : conversion->nullable) ||
        member->allocation != XR_NATIVE_ALLOCATION_MAY_HEAP || member->ownership != XR_NATIVE_RESULT_OWNERSHIP_OWNED ||
        call->arg_count != 1 || !call->arguments || call->type_arg_count || call->default_arg_count ||
        (call->arg_accesses && call->arg_accesses[0] != XR_CALL_ARG_PLAIN))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, conversion->contract);
    SourceValue input;
    if (!source_plan_expression(ctx, call->arguments[0], (SourceExpectedType){true, XR_XIR_STRING, false, false}, &input))
        return false;
    if (input.type != XR_XIR_STRING) return source_fail(ctx, node, XR_XIR_BAD_TYPE, conversion->contract);
    if (!source_decimal_member_reference(ctx, query, call->callee, native, member,
            throws ? &query->parse : &query->try_parse)) return false;
    if (!throws) return source_decimal_try(ctx, conversion, input, value);
    SourceName *error = source_prelude_name(ctx, "NumberParseError");
    if (!error || error->kind != SOURCE_NOMINAL || error->index >= ctx->nominals.count ||
        ctx->nominals.declarations[error->index].native.native_id)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "number parsing lost its canonical error declaration");
    uint32_t target;
    return source_text_helper(ctx, node, &(SourceTextHelper){.producers=&query->producers, .name=conversion->helper,
            .signature=conversion->signature, .parameters=1, .operation=conversion->parse, .result=scalar,
            .error=error->type, .body=source_decimal_parse_body}, &target) &&
        source_recipe_group(ctx, (XrXirInstruction){XR_XIR_CALL, scalar, {0}, {0}, target, {0}}, &input, 1, value);
}
