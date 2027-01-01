/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Classify the complete initializer before evaluating any part of it.
 * A call or runtime operand keeps the surrounding expression on the normal path.
 * Explicit comptime sites receive their literal in the ordinary checked replay. */
static bool source_binary_emit(SourceContext *, const XrXirTypedBinary *, SourceValue, SourceValue, SourceValue *);
static bool source_constant_tree(SourceContext *ctx, SourceNode *node, unsigned depth, bool *pending) {
    if (!node || !source_request_poll(ctx, node)) return false;
    if (depth >= 128)
        return source_fail(ctx, node, XR_XIR_BUDGET, "constant expression depth exceeded");
    switch (source_kind(node)) {
    case XR_HIR_NODE_INT: case XR_HIR_NODE_FLOAT: case XR_HIR_NODE_STRING: case XR_HIR_NODE_RUNE:
    case XR_HIR_NODE_BOOL:
        return true;
    case XR_HIR_NODE_COMPTIME: {
        const XrXirValue *operand = source_closed_operand(ctx, node);
        if (!operand) {
            if (ctx->comptime_input) return false;
            *pending = true;
            return true;
        }
        if (operand->type < XR_XIR_CONSTRUCTED_TYPE_BASE) return true;
        const XrXirTypes *types = xr_xir_compile_type_arena_types(xr_xir_value_arena(operand));
        return types && !xr_xir_type_is_struct(types, (XrXirType)operand->type);
    }
    case XR_HIR_NODE_CONCAT:
        for (int i = 0; i < source_template_str_form(ctx, node).part_count; ++i)
            if (!source_constant_tree(ctx, source_template_str_form(ctx, node).parts[i], depth + 1, pending)) return false;
        return true;
    case XR_HIR_NODE_NAME: case XR_HIR_NODE_REFERENCE: case XR_HIR_NODE_FIELD: {
        if (!source_is_name(node) && !source_is_member(ctx, node)) return false;
        SourceName *binding = source_constant_binding(ctx, node);
        if (binding && !binding->mutable && binding->constant_object.pending) {
            *pending = true;
            return true;
        }
        if (binding) return !binding->mutable && (binding->constant_key.kind || binding->has_static_integer ||
            (binding->constant_object.value && !xr_xir_type_is_struct(&ctx->types, binding->type)) || binding->constant_object.is_null);
        SourceEnumSelection selected = {0};
        return source_is_member(ctx, node) && source_enum_select(ctx, node, &selected) && selected.owner;
    }
    case XR_HIR_NODE_UNARY:
        return source_operator(node) != XR_HIR_NOT && source_constant_tree(ctx, source_only(ctx, node), depth + 1, pending);
    default:
        return source_is_arithmetic(node) &&
            source_constant_tree(ctx, source_binary_form(ctx, node).left, depth + 1, pending) &&
            source_constant_tree(ctx, source_binary_form(ctx, node).right, depth + 1, pending);
    }
}

/* A binding whose value stands in the code wherever it is read. A function that
 * could still have the value after a `move` reads the binding itself. */
static bool source_constant_known(const SourceName *symbol) {
    return !symbol->mutable && !symbol->given && (symbol->constant_key.kind != XR_XIR_KEY_DYNAMIC || symbol->has_static_integer);
}

static bool source_constant_value(SourceContext *ctx, SourceNode *node, const SourceName *symbol, SourceValue *value) {
    const XrXirConstantKey key = symbol->constant_key;
    const XrXirType type = symbol->type;
    if (key.kind == XR_XIR_KEY_STRING)
        return source_string_literal(ctx, node, key.string.bytes, key.string.length, value);
    if (key.kind == XR_XIR_KEY_ENUM)
        return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ENUM_NEW,.type=type,.immediate=(int64_t)key.bits}, value);
    const XrXirOp op = xr_xir_float_bits(type) ? XR_XIR_CONST_FLOAT : type == XR_XIR_BOOL ? XR_XIR_CONST_BOOL :
        type == XR_XIR_RUNE ? XR_XIR_CONST_RUNE : XR_XIR_CONST_INT;
    return source_recipe_record(ctx, (XrXirInstruction){.op=op,.type=type,
        .immediate=key.kind ? xr_integer_signed_from_bits(key.bits) : symbol->static_integer}, value);
}

static bool source_constant_context(const SourceContext *ctx) {
    return ctx->constant_initializer_owner == ctx->function + 1;
}

static bool source_constant_int(SourceContext *ctx, XrXirType type, uint64_t bits, SourceValue *out) {
    int64_t value = xr_integer_signed_from_bits(xr_integer_convert_bits(bits, 64, false,
        (uint8_t)xr_xir_integer_bits(type), xr_xir_integer_signed(type)));
    return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=type,.immediate=value}, out);
}

static bool source_constant_overflows(const XrXirInstruction *written, XrXirType left, XrXirType right,
    uint64_t a, uint64_t b) {
    int64_t code = xr_xir_overflow_code(written, left, right, false);
    return code >= 0 && xrt_overflow_found(code, xr_integer_signed_from_bits(a), xr_integer_signed_from_bits(b));
}
/* The operator just emitted has been evaluated; only a checked build needs it. */
static bool source_constant_evaluated(SourceContext *ctx) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    XrXirInstruction *written = &body->recipes[body->count - 1].instruction;
    if (!xr_xir_op_can_overflow(written->op) || written->immediate == XR_XIR_WRITTEN_NONE)
        return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "evaluated operator lost its instruction");
    written->immediate |= XR_XIR_WRITTEN_EVALUATED;
    return true;
}

static bool source_constant_binary(SourceContext *ctx, SourceNode *node, const XrXirTypedBinary *binary,
    SourceValue left, SourceValue right, SourceValue *out, bool *folded) {
    *folded = false;
    if (!source_is_arithmetic(node) ||
        (!xr_xir_type_is_number(binary->result) && binary->operation != XR_XIR_CONCAT_STRING)) return true;
    XrXirConstantKey a, b;
    if (!source_collection_key(ctx, source_binary_form(ctx, node).left, left, &a) ||
        !source_collection_key(ctx, source_binary_form(ctx, node).right, right, &b)) return false;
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
    if (xr_xir_float_bits(binary->result)) {
        int64_t x, y;
        if (xr_xir_number_convert(left.type, binary->left.target, xr_integer_signed_from_bits(a.bits), &x) != XR_XIR_RUN_OK ||
            xr_xir_number_convert(right.type, binary->right.target, xr_integer_signed_from_bits(b.bits), &y) != XR_XIR_RUN_OK ||
            xr_xir_float_binary(binary->result, (XrXirFloatOperation)(binary->operation - XR_XIR_ADD_FLOAT),
                x, y, &result) != XR_XIR_RUN_OK)
            return source_fail(ctx, node, XR_XIR_BAD_VALUE, "invalid floating-point operation in constant initializer");
        *folded = true;
        return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_FLOAT,.type=binary->result,.immediate=result}, out);
    }
    XrXirRunStatus status = xr_xir_integer_arithmetic(xr_xir_integer_format(binary->result),
        source_integer_operator(source_operator(node)), xr_integer_signed_from_bits(a.bits), xr_integer_signed_from_bits(b.bits), &result);
    if (status != XR_XIR_RUN_OK)
        return source_fail(ctx, node, XR_XIR_BAD_VALUE, status == XR_XIR_RUN_DIVIDE_BY_ZERO ?
            "division by zero in constant initializer" : "invalid integer operation in constant initializer");
    XrXirInstruction written = {.op=binary->operation, .type=binary->result, .immediate=XR_XIR_WRITTEN_OPERATOR};
    if (source_constant_overflows(&written, left.type, right.type, a.bits, b.bits)) {
        SourceValue unused;
        if (!source_binary_emit(ctx, binary, left, right, &unused) || !source_constant_evaluated(ctx)) return false;
    }
    *folded = true;
    return source_constant_int(ctx, binary->result, (uint64_t)result, out);
}

/* Use the conversion already selected by HIR, including a declaration's
 * contextual widening. Keep its canonical bits available to later aliases. */
static bool source_initializer_conversion(SourceContext *ctx, SourceNode *node,
    const XrXirTypedConversion *conversion, SourceValue *value) {
    if (source_constant_context(ctx) && conversion->kind == XR_XIR_TYPED_CONVERSION_NUMBER) {
        XrXirConstantKey key;
        if (!source_collection_key(ctx, node, *value, &key)) return false;
        if (key.kind == XR_XIR_KEY_SCALAR) {
            int64_t bits;
            if (xr_xir_number_convert(value->type, conversion->target, xr_integer_signed_from_bits(key.bits), &bits) != XR_XIR_RUN_OK)
                return source_fail(ctx, node, XR_XIR_BAD_TYPE, "invalid constant numeric conversion");
            XrXirOp op = xr_xir_float_bits(conversion->target) ? XR_XIR_CONST_FLOAT : XR_XIR_CONST_INT;
            return source_recipe_record(ctx, (XrXirInstruction){.op=op,.type=conversion->target,.immediate=bits}, value);
        }
    }
    return source_conversion_emit(ctx, conversion, value);
}
