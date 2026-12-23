/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_constant.inc.c - The integers that array lengths are made of
 *
 * KEY CONCEPT:
 *   A length is part of a type, so it is needed before the expression that
 *   gives it can be typed. Digits, constants and integer operators are worked
 *   out here in the width they would have. Anything else, such as a call the
 *   compiler has to run, leaves the length and so the type unknown.
 */
typedef struct HirInteger {
    int64_t value;
    XrHirTypeId type;
    bool literal; /* made of digits alone, so its type is only a proposal */
} HirInteger;

static bool is_shift(uint32_t op) {
    return op == XR_HIR_SHIFT_LEFT || op == XR_HIR_SHIFT_RIGHT;
}

/* `value` as an integer of `type`, which it may not fit. */
static int64_t wrapped_integer(XrHirTypeId type, uint64_t value) {
    XrXirType kind = xr_hir_type_of(type);
    return xr_integer_signed_from_bits(xr_integer_convert_bits(value, 64, false,
        (uint8_t)xr_xir_integer_bits(kind), xr_xir_integer_signed(kind)));
}

static bool literal_integer(XrHirTypeId hint, uint64_t magnitude, bool negative, HirInteger *output) {
    XrHirTypeId type = hint ? hint : scalar(XR_XIR_I64);
    uint32_t width = xr_xir_integer_bits(xr_hir_type_of(type));
    bool sign = xr_xir_integer_signed(xr_hir_type_of(type));
    uint64_t limit = sign ? (UINT64_C(1) << (width - 1)) - (negative ? 0 : 1) :
        width == 64 ? UINT64_MAX : (UINT64_C(1) << width) - 1;
    if (magnitude > limit || (!sign && negative && magnitude))
        return false;
    *output = (HirInteger){xr_integer_signed_from_bits(negative ? UINT64_C(0) - magnitude : magnitude), type, true};
    return true;
}

static bool combined_integer(uint32_t op, const HirInteger *left, const HirInteger *right, HirInteger *output) {
    uint64_t a = (uint64_t)left->value, b = (uint64_t)right->value, bits = 0;
    XrXirType kind = xr_hir_type_of(output->type);
    bool sign = xr_xir_integer_signed(kind);
    switch (op) {
    case XR_HIR_ADD: bits = a + b; break;
    case XR_HIR_SUBTRACT: bits = a - b; break;
    case XR_HIR_MULTIPLY: bits = a * b; break;
    case XR_HIR_BIT_AND: bits = a & b; break;
    case XR_HIR_BIT_OR: bits = a | b; break;
    case XR_HIR_BIT_XOR: bits = a ^ b; break;
    case XR_HIR_SHIFT_LEFT: bits = a << (b & 63); break;
    case XR_HIR_SHIFT_RIGHT: bits = sign && left->value < 0 ? ~(~a >> (b & 63)) : a >> (b & 63); break;
    case XR_HIR_DIVIDE: case XR_HIR_REMAINDER: {
        XrIntegerDivModResult result = xr_integer_divmod_eval(a, b, (uint8_t)xr_xir_integer_bits(kind), sign,
            op == XR_HIR_REMAINDER);
        if (result.divisor_is_zero)
            return false;
        bits = result.bits;
        break;
    }
    default: return false;
    }
    output->value = wrapped_integer(output->type, bits);
    return true;
}

static bool fixed_integer(HirTyper *t, XrHirId node, XrHirTypeId hint, uint32_t depth, HirInteger *output);

/* A constant keeps the type it is declared with, or the one its value has. */
static bool named_integer(HirTyper *t, XrHirDefId definition, uint32_t depth, HirInteger *output) {
    definition = subject_of(t, definition);
    const XrHirDefinition *row = def_at(t, definition);
    if (t->constants[definition].type) {
        *output = t->constants[definition];
        return output->type != HIR_FREE;
    }
    if (row->kind != XR_HIR_DEF_BINDING || row->flags & XR_HIR_DEF_MUTABLE ||
        node_at(t, row->node)->kind != XR_HIR_NODE_BIND)
        return false;
    XrHirTypeId hint = row->type && syntax_at(t, row->type)->kind == XR_HIR_SYNTAX_SCALAR ?
        written_type(t, row->type) : 0;
    if (row->type && !xr_xir_type_is_integer(xr_hir_type_of(hint)))
        return false;
    bool found = fixed_integer(t, child_of(t, row->node, 0), hint, depth, output);
    output->literal = false;
    t->constants[definition] = found ? *output : (HirInteger){.type = HIR_FREE};
    return found;
}

static bool operator_integer(HirTyper *t, XrHirId node, XrHirTypeId hint, uint32_t depth, HirInteger *output) {
    XrHirId first = child_of(t, node, 0), second = child_of(t, node, 1);
    HirInteger left = {0}, right = {0};
    bool shift = is_shift(node_at(t, node)->data), known = fixed_integer(t, first, hint, depth, &left);
    if ((!known && shift) ||
        !fixed_integer(t, second, shift ? 0 : known && !left.literal ? left.type : hint, depth, &right))
        return false;
    if (!known || (!shift && left.literal && !right.literal && left.type != right.type)) {
        if (right.literal || (!known && hint == right.type) || !fixed_integer(t, first, right.type, depth, &left))
            return false;
    }
    XrXirType a = xr_hir_type_of(left.type), b = xr_hir_type_of(right.type);
    if (!shift && xr_xir_integer_signed(a) != xr_xir_integer_signed(b))
        return false;
    output->type = !shift && xr_xir_integer_bits(b) > xr_xir_integer_bits(a) ? right.type : left.type;
    output->literal = left.literal && (shift || right.literal);
    return combined_integer(node_at(t, node)->data, &left, &right, output);
}

static bool fixed_integer(HirTyper *t, XrHirId node, XrHirTypeId hint, uint32_t depth, HirInteger *output) {
    const XrHirNode row = *node_at(t, node);
    XrHirId first = child_of(t, node, 0);
    if (!node || depth > HIR_CONSTANT_DEPTH)
        return false;
    switch ((XrHirNodeKind)row.kind) {
    case XR_HIR_NODE_INT:
        return literal_integer(hint, HIR_ROWS(LITERALS, XrHirLiteralValue)[row.data - 1].bits, false, output);
    case XR_HIR_NODE_REFERENCE: return named_integer(t, row.data, depth + 1, output);
    case XR_HIR_NODE_COMPTIME: return fixed_integer(t, first, hint, depth + 1, output);
    case XR_HIR_NODE_BINARY: return operator_integer(t, node, hint, depth + 1, output);
    case XR_HIR_NODE_UNARY:
        if (row.data == XR_HIR_NEGATE && node_at(t, first)->kind == XR_HIR_NODE_INT)
            return literal_integer(hint, HIR_ROWS(LITERALS, XrHirLiteralValue)[node_at(t, first)->data - 1].bits,
                true, output);
        if (row.data == XR_HIR_NOT || !fixed_integer(t, first, hint, depth + 1, output))
            return false;
        output->value = wrapped_integer(output->type, row.data == XR_HIR_NEGATE ?
            UINT64_C(0) - (uint64_t)output->value : ~(uint64_t)output->value);
        return true;
    default: return false;
    }
}
