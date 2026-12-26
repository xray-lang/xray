/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_values.inc.c - Literals and operators
 *
 * KEY CONCEPT:
 *   A number written as digits has no type of its own. It takes the one its
 *   place asks for, then the one of the operand beside it, then the default.
 */

/* ---- Literals ---- */

enum { HIR_DIGITS = 1, HIR_DECIMAL = 2 };

static uint8_t digits_of(HirTyper *t, XrHirId node) {
    return node <= t->digit_count ? t->digits[node] : 0;
}

/* Whether a value is built of digits alone, and whether one of them has a
 * point. A shift takes its type from the left, so the count does not matter.
 * Children come after their parent, so one walk from the end is enough. */
static void find_digits(HirTyper *t, uint32_t known) {
    for (XrHirId node = t->digit_count; node > known; --node) {
        const XrHirNode *row = node_at(t, node);
        uint8_t first = 0, second = 0;
        if (row->kind == XR_HIR_NODE_INT || row->kind == XR_HIR_NODE_FLOAT) {
            t->digits[node] = row->kind == XR_HIR_NODE_INT ? HIR_DIGITS : HIR_DIGITS | HIR_DECIMAL;
            continue;
        }
        if ((row->kind == XR_HIR_NODE_UNARY && row->data != XR_HIR_NOT) ||
            (row->kind == XR_HIR_NODE_BINARY && is_shift(row->data)))
            first = second = digits_of(t, child_of(t, node, 0));
        else if (row->kind == XR_HIR_NODE_BINARY && row->data < XR_HIR_EQUAL)
            first = digits_of(t, child_of(t, node, 0)), second = digits_of(t, child_of(t, node, 1));
        else if (row->kind == XR_HIR_NODE_CONDITIONAL)
            first = digits_of(t, child_of(t, node, 1)), second = digits_of(t, child_of(t, node, 2));
        t->digits[node] = first && second ? first | second : 0;
    }
}

static XrHirTypeId literal_type(HirTyper *t, bool decimal, XrHirTypeId wanted) {
    XrHirTypeId fallback = scalar(decimal ? XR_XIR_F64 : XR_XIR_I64);
    if (wanted == HIR_FREE)
        return fallback;
    if (!wanted)
        return 0;
    if (xr_hir_pool_is(t->tree, wanted, XR_XIR_TYPE_NULLABLE))
        wanted = xr_hir_pool_element(t->tree, wanted);
    XrXirType place = xr_hir_type_of(wanted);
    if (xr_hir_pool_is(t->tree, wanted, XR_XIR_TYPE_DATA_UNION)) {
        const XrXirTypeNode *node = xr_hir_pool_node(t->tree, wanted);
        uint32_t integers = 0, floats = 0;
        XrXirType integer = XR_XIR_UNIT, floating = XR_XIR_UNIT;
        for (uint32_t i = 0; i < node->parameter_count; ++i) {
            XrXirType member = node->parameters[i].type;
            if (xr_xir_type_is_integer(member))
                integer = member, ++integers;
            if (xr_xir_float_bits(member))
                floating = member, ++floats;
        }
        if (!decimal && integers)
            return integers == 1 ? scalar(integer) : 0;
        return floats == 1 ? scalar(floating) : 0;
    }
    return xr_xir_float_bits(place) || (!decimal && (xr_xir_type_is_integer(place) || is_integer_parameter(t, wanted))) ?
        wanted : fallback;
}

/* What an operator asks of an operand of digits: a number, also where the
 * result goes into an optional or a union. */
static XrHirTypeId number_wanted(HirTyper *t, uint8_t digits, XrHirTypeId wanted) {
    return wanted == HIR_FREE ? wanted : literal_type(t, digits & HIR_DECIMAL, wanted);
}

/* ---- Operators ---- */

/* The type both operands of `op` are brought to; the left one's for a shift. */
static XrHirTypeId operand_type(HirTyper *t, uint32_t op, XrHirTypeId left, XrHirTypeId right) {
    XrXirType a = xr_hir_type_of(left), b = xr_hir_type_of(right);
    if (!left || !right)
        return 0;
    if (op == XR_HIR_EQUAL || op == XR_HIR_UNEQUAL) {
        if (left == right)
            return left;
        if (xr_hir_pool_is(t->tree, left, XR_XIR_TYPE_NULLABLE) && xr_hir_pool_element(t->tree, left) == right)
            return left;
        if (xr_hir_pool_is(t->tree, right, XR_XIR_TYPE_NULLABLE) && xr_hir_pool_element(t->tree, right) == left)
            return right;
        if (xr_hir_pool_is(t->tree, left, XR_XIR_TYPE_MUT_PTR) && xr_hir_pool_is(t->tree, right, XR_XIR_TYPE_PTR))
            return right;
        return xr_hir_pool_is(t->tree, left, XR_XIR_TYPE_PTR) &&
            xr_hir_pool_is(t->tree, right, XR_XIR_TYPE_MUT_PTR) ? left : 0;
    }
    if (a == XR_XIR_STRING && b == XR_XIR_STRING)
        return op == XR_HIR_ADD || op >= XR_HIR_LESS ? left : 0;
    if (xr_xir_float_bits(a) && xr_xir_float_bits(b))
        return a == XR_XIR_F64 ? left : right;
    if (left == right && is_integer_parameter(t, left))
        return left;
    if (!xr_xir_type_is_integer(a) || !xr_xir_type_is_integer(b))
        return 0;
    if (is_shift(op))
        return left;
    if (xr_xir_integer_signed(a) != xr_xir_integer_signed(b))
        return 0;
    return xr_xir_integer_bits(a) < xr_xir_integer_bits(b) ? right : left;
}

/* Puts the operand in the type its operator works in. */
static void bring_operand(HirTyper *t, XrHirId node, uint32_t at, XrHirTypeId actual, XrHirTypeId wanted) {
    if (!wanted || !actual || actual == wanted || !healthy(t))
        return;
    XrHirId place = converted(t, child_of(t, node, at), wanted);
    if (healthy(t))
        HIR_ROWS(LINKS, XrHirId)[node_at(t, node)->first + at] = place;
}

/* A null beside a value stands for the absent value of its optional. */
static XrHirTypeId beside_null(HirTyper *t, XrHirId node, uint32_t null, XrHirTypeId other) {
    if (!other)
        return set_type(t, child_of(t, node, null), 0);
    return infer(t, child_of(t, node, null),
        xr_hir_pool_is(t->tree, other, XR_XIR_TYPE_NULLABLE) ? other : xr_hir_pool_optional(t->tree, other));
}

static bool is_operator(HirTyper *t, XrHirId node) {
    uint32_t kind = node_at(t, node)->kind;
    return kind == XR_HIR_NODE_BINARY || kind == XR_HIR_NODE_LOGICAL;
}

static bool is_null(HirTyper *t, XrHirId node) {
    return node_at(t, node)->kind == XR_HIR_NODE_NULL;
}

/* Reads the right operand before the left one. */
static XrHirTypeId read_right(HirTyper *t, HirOperator *op) {
    const XrHirId left = child_of(t, op->node, 0);
    const uint32_t before = t->here.facts;
    const bool ended = t->here.ended;
    t->here.facts = without_writes(t, before, left, last_inside(t, left));
    op->right = infer(t, child_of(t, op->node, 1), HIR_FREE);
    op->after = t->here.facts;
    op->ended = t->here.ended;
    op->ready = true;
    t->here.facts = before;
    t->here.ended = ended;
    return op->right;
}

/* What the left operand is asked for. Digits take the type of what stands
 * beside them, so a right operand of another kind is read first. It still runs
 * last, and what it writes is not yet written for the left one. */
static XrHirTypeId enter_operator(HirTyper *t, HirOperator *op, XrHirTypeId wanted) {
    const XrHirNode *row = node_at(t, op->node);
    uint32_t code = row->data;
    XrHirId left = child_of(t, op->node, 0), right = child_of(t, op->node, 1);
    uint8_t digits = digits_of(t, left), beside = digits_of(t, right);
    if (row->kind == XR_HIR_NODE_LOGICAL)
        return HIR_FREE;
    if (is_shift(code))
        return digits ? number_wanted(t, digits, wanted) : HIR_FREE;
    wanted = code < XR_HIR_EQUAL && digits && beside ? number_wanted(t, digits | beside, wanted) : HIR_FREE;
    if (is_null(t, left) || (digits && !beside))
        return read_right(t, op);
    op->hint = wanted;
    if (digits && beside && wanted == HIR_FREE && (digits | beside) & HIR_DECIMAL)
        op->hint = scalar(XR_XIR_F64);
    return op->hint;
}

/* The right side runs only for one outcome of the left one. */
static XrHirTypeId leave_logical(HirTyper *t, XrHirId node, HirOutcomes left) {
    uint32_t way = node_at(t, node)->data == XR_HIR_AND;
    XrHirId second = child_of(t, node, 1);
    t->here.facts = left.facts[way];
    (void)infer(t, second, HIR_FREE);
    HirOutcomes right = outcomes_of(t, second), both;
    both.facts[way] = right.facts[way];
    both.facts[!way] = joined_facts(t, left.facts[!way], right.facts[!way]);
    t->here.facts = joined_facts(t, both.facts[0], both.facts[1]);
    set_outcomes(t, node, both);
    return scalar(XR_XIR_BOOL);
}

static XrHirTypeId leave_operator(HirTyper *t, const HirOperator *op, XrHirTypeId left) {
    uint32_t code = node_at(t, op->node)->data;
    XrHirId first = child_of(t, op->node, 0), second = child_of(t, op->node, 1);
    XrHirTypeId beside = op->right;
    if (code >= XR_HIR_AND)
        return leave_logical(t, op->node, outcomes_of(t, first));
    if (is_null(t, second) && !op->ready)
        beside = beside_null(t, op->node, 1, left);
    else if (!op->ready)
        beside = infer(t, second, is_shift(code) ? HIR_FREE : digits_of(t, second) ? left : op->hint);
    else {
        t->here.facts = op->after;
        t->here.ended |= op->ended;
    }
    XrHirTypeId type = operand_type(t, code, left, beside);
    bring_operand(t, op->node, 0, left, type);
    if (!is_shift(code))
        bring_operand(t, op->node, 1, beside, type);
    if (code < XR_HIR_EQUAL)
        return type;
    if ((code == XR_HIR_EQUAL || code == XR_HIR_UNEQUAL) && is_null(t, first) != is_null(t, second))
        test_null(t, op->node, is_null(t, first) ? second : first, code == XR_HIR_UNEQUAL);
    return scalar(XR_XIR_BOOL);
}

/* A long sum is as deep as it is long, so its left side is walked in a loop. */
static XrHirTypeId infer_operators(HirTyper *t, XrHirId outermost, XrHirTypeId wanted) {
    uint32_t mark = t->operator_count;
    XrHirId at = outermost;
    XrHirTypeId type = 0;
    while (healthy(t)) {
        HirOperator op = {.node = at, .hint = HIR_FREE};
        wanted = enter_operator(t, &op, wanted);
        if (!xr_hir_tree_reserve(t->tree, (void **)&t->operators, &t->operator_capacity, t->operator_count + 1,
                sizeof(*t->operators)))
            break;
        t->operators[t->operator_count++] = op;
        at = child_of(t, op.node, 0);
        if (!is_operator(t, at)) {
            type = is_null(t, at) ? beside_null(t, op.node, 0, op.right) : infer(t, at, wanted);
            break;
        }
    }
    while (t->operator_count > mark && healthy(t)) {
        const HirOperator op = t->operators[--t->operator_count];
        type = set_type(t, op.node, leave_operator(t, &op, type));
    }
    t->operator_count = mark;
    return type;
}

/* Brings both ends of a range to the integer type that it counts in. `wanted`
 * is the one its place asks for. */
static XrHirTypeId infer_ends(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    if (wanted) {
        infer_children(t, node, 0, wanted);
        return wanted;
    }
    const XrHirId start = child_of(t, node, 0), end = child_of(t, node, 1);
    const uint8_t digits = digits_of(t, start), beside = digits_of(t, end);
    HirOperator op = {.node = node, .hint = HIR_FREE};
    XrHirTypeId first = infer(t, start, digits && !beside ? read_right(t, &op) : HIR_FREE), last = op.right;
    if (op.ready) {
        t->here.facts = op.after;
        t->here.ended |= op.ended;
    } else {
        last = infer(t, end, digits || !beside ? HIR_FREE : first);
    }
    XrHirTypeId type = operand_type(t, XR_HIR_SUBTRACT, first, last);
    if (!xr_xir_type_is_integer(xr_hir_type_of(type)) && !is_integer_parameter(t, type))
        return 0;
    bring_operand(t, node, 0, first, type);
    bring_operand(t, node, 1, last, type);
    return type;
}

static XrHirTypeId infer_unary(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    uint32_t op = node_at(t, node)->data;
    if (op == XR_HIR_NOT) {
        XrHirId value = child_of(t, node, 0);
        (void)infer_child(t, node, 0, HIR_FREE);
        HirOutcomes outcomes = outcomes_of(t, value);
        set_outcomes(t, node, (HirOutcomes){{outcomes.facts[1], outcomes.facts[0]}});
        return scalar(XR_XIR_BOOL);
    }
    const uint8_t digits = digits_of(t, child_of(t, node, 0));
    wanted = digits ? number_wanted(t, digits, wanted) : HIR_FREE;
    if (op == XR_HIR_COMPLEMENT && xr_xir_float_bits(xr_hir_type_of(wanted)))
        wanted = HIR_FREE;
    return infer(t, child_of(t, node, 0), wanted);
}

static XrHirTypeId infer_conditional(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    XrHirId condition = child_of(t, node, 0), arms[] = {child_of(t, node, 1), child_of(t, node, 2)};
    (void)infer_child(t, node, 0, HIR_FREE);
    HirOutcomes outcomes = outcomes_of(t, condition);
    uint8_t first = digits_of(t, arms[0]), second = digits_of(t, arms[1]);
    XrHirTypeId hint = wanted, types[2] = {0, 0}, type;
    if (hint == HIR_FREE && first && second && (first | second) & HIR_DECIMAL)
        hint = scalar(XR_XIR_F64);
    bool nulls = wanted == HIR_FREE && is_null(t, arms[0]) != is_null(t, arms[1]);
    uint32_t facts[2], null = is_null(t, arms[1]);
    for (uint32_t arm = 0; arm < 2; ++arm) {
        t->here.facts = outcomes.facts[!arm];
        if (!nulls || arm != null)
            types[arm] = wanted == HIR_FREE ? infer(t, arms[arm], hint) : infer_child(t, node, arm + 1, wanted);
        facts[arm] = t->here.facts;
    }
    t->here.facts = joined_facts(t, facts[0], facts[1]);
    if (wanted != HIR_FREE)
        return types[0] && types[1] ? wanted : 0;
    if (nulls)
        type = types[null] = beside_null(t, node, null + 1, types[!null]);
    else
        type = types[0] == types[1] ? types[0] : operand_type(t, XR_HIR_SUBTRACT, types[0], types[1]);
    bring_operand(t, node, 1, types[0], type);
    bring_operand(t, node, 2, types[1], type);
    return type;
}
