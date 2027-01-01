/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_string_value.inc.c - Governed owned String value operations
 *
 * The receiver is already an owned SSA snapshot before arguments complete.
 */
static bool source_string_copy_bytes_call(SourceContext *ctx,SourceNode *node,SourceValue receiver,
    SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    if(receiver.type!=XR_XIR_STRING || call.type_arg_count || call.arg_count)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0355: this string method does not take these arguments");
    XrXirType result;
    return source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_ARRAY,.element=XR_XIR_U8},&result) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_STRING_COPY_BYTES,result,{receiver.id},{0},0,{0}},value);
}
