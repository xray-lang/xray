/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Classify the complete initializer before evaluating any part of it.
 * A call or runtime operand keeps the surrounding expression on the normal path.
 * Explicit comptime sites receive their literal in the ordinary checked replay. */
static bool source_constant_tree(SourceContext *ctx, AstNode *node, unsigned depth) {
    if (!node || !source_request_poll(ctx, node)) return false;
    if (depth >= 128)
        return source_fail(ctx, node, XR_XIR_BUDGET, "constant expression depth exceeded");
    switch (node->type) {
    case AST_LITERAL_INT: case AST_LITERAL_FLOAT: case AST_LITERAL_STRING: case AST_LITERAL_RUNE:
    case AST_LITERAL_TRUE: case AST_LITERAL_FALSE: case AST_COMPTIME_EXPR:
        return true;
    case AST_VARIABLE: case AST_MEMBER_ACCESS: {
        SourceName *binding = source_constant_binding(ctx, node);
        return binding && !binding->mutable && (binding->constant_key.kind || binding->has_static_integer);
    }
    case AST_GROUPING: return source_constant_tree(ctx, node->as.grouping, depth + 1);
    case AST_UNARY_NEG: case AST_UNARY_BNOT:
        return source_constant_tree(ctx, node->as.unary.operand, depth + 1);
    default:
        return node->type >= AST_BINARY_ADD && node->type <= AST_BINARY_RSHIFT &&
            source_constant_tree(ctx, node->as.binary.left, depth + 1) &&
            source_constant_tree(ctx, node->as.binary.right, depth + 1);
    }
}

static bool source_constant_context(const SourceContext *ctx) {
    return ctx->constant_initializer_owner == ctx->function + 1;
}

static bool source_constant_int(SourceContext *ctx, XrXirType type, uint64_t bits, SourceValue *out) {
    int64_t value = xr_integer_signed_from_bits(xr_integer_convert_bits(bits, 64, false,
        (uint8_t)xr_xir_integer_bits(type), xr_xir_integer_signed(type)));
    return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=type,.immediate=value}, out);
}

static bool source_constant_binary(SourceContext *ctx, AstNode *node, const XrHirBinary *binary,
    SourceValue left, SourceValue right, SourceValue *out, bool *folded) {
    *folded = false;
    if (node->type < AST_BINARY_ADD || node->type > AST_BINARY_RSHIFT ||
        (!xr_xir_type_is_integer(binary->result) && binary->operation != XR_XIR_CONCAT_STRING)) return true;
    XrXirConstantKey a, b;
    if (!source_collection_key(ctx, node->as.binary.left, left, &a) ||
        !source_collection_key(ctx, node->as.binary.right, right, &b)) return false;
    if (binary->operation == XR_XIR_CONCAT_STRING) {
        if (a.kind != XR_XIR_KEY_STRING || b.kind != XR_XIR_KEY_STRING) return true;
        if (b.string.length > UINT32_MAX - a.string.length)
            return source_fail(ctx, node, XR_XIR_BUDGET, "constant string exceeds the literal length limit");
        uint32_t length = a.string.length + b.string.length;
        char *bytes = length ? source_alloc(ctx, length, 1) : NULL;
        if (length && !bytes) return false;
        if (a.string.length && !source_copy_bytes(ctx, node, bytes, a.string.bytes, a.string.length)) return false;
        if (b.string.length && !source_copy_bytes(ctx, node, bytes + a.string.length, b.string.bytes, b.string.length)) return false;
        *folded = true;
        return source_string_literal(ctx, node, bytes, length, out);
    }
    if (a.kind != XR_XIR_KEY_SCALAR || b.kind != XR_XIR_KEY_SCALAR) return true;
    int64_t result = 0;
    XrXirRunStatus status = xr_xir_integer_arithmetic(xr_xir_integer_format(binary->result),
        source_integer_operator(node->type), xr_integer_signed_from_bits(a.bits), xr_integer_signed_from_bits(b.bits), &result);
    if (status != XR_XIR_RUN_OK)
        return source_fail(ctx, node, XR_XIR_BAD_VALUE, status == XR_XIR_RUN_DIVIDE_BY_ZERO ?
            "division by zero in constant initializer" : "invalid integer operation in constant initializer");
    *folded = true;
    return source_constant_int(ctx, binary->result, (uint64_t)result, out);
}
