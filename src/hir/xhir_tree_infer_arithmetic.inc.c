/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2027 Xray contributors
 * Licensed under the MIT License
 *
 * xhir_tree_infer_arithmetic.inc.c - Arithmetic signatures by operand type
 *
 * KEY CONCEPT:
 *   The declaring type is the left operand unless a built-in number
 *   stands there. Index a concrete owner's signatures once. A literal
 *   needs only the set of numeric types at the other position.
 */

static XrHirDefId arithmetic_owner(HirTyper *t, XrHirTypeId subject) {
    if (subject <= XR_XIR_CONSTRUCTED_TYPE_BASE || subject > XR_XIR_CONSTRUCTED_TYPE_LIMIT) return 0;
    const XrHirDefId owner = xr_hir_pool_definition(t->tree, subject);
    return owner && def_at(t, owner)->arithmetic ? owner : 0;
}

static HirArithmetic *arithmetic_slot(HirTyper *t, XrHirTypeId owner, uint32_t selector, XrHirTypeId other) {
    if (!t->arithmetic_capacity) return NULL;
    const uint32_t mask = t->arithmetic_capacity - 1;
    uint32_t at = xr_hash_int((int64_t)(((uint64_t)owner << 40) | ((uint64_t)selector << 32) | other)) & mask;
    for (;;) {
        HirArithmetic *slot = t->arithmetic + at;
        if (!slot->owner || (slot->owner == owner && slot->selector == selector && slot->other == other))
            return slot;
        at = (at + 1) & mask;
    }
}

static HirArithmetic *arithmetic_enter(HirTyper *t, XrHirTypeId owner, uint32_t selector, XrHirTypeId other) {
    if (!healthy(t)) return NULL;
    if (t->arithmetic_count >= t->arithmetic_capacity / 2) {
        const uint32_t old = t->arithmetic_capacity;
        if (old > UINT32_MAX / 2) {
            fail(t, XR_COMPILE_RESOURCE_OVERFLOW);
            return NULL;
        }
        const uint32_t size = old ? 2 * old : 16;
        HirArithmetic *previous = t->arithmetic;
        void *rows = NULL;
        fail(t, xr_compile_resources_calloc(t->tree->resources, size, sizeof(*previous), &rows));
        if (!rows) return NULL;
        t->arithmetic = rows;
        t->arithmetic_capacity = size;
        for (uint32_t i = 0; i < old; ++i) {
            const HirArithmetic item = previous[i];
            if (item.owner) *arithmetic_slot(t, item.owner, item.selector, item.other) = item;
        }
        xr_compile_resources_free(previous);
    }
    HirArithmetic *slot = arithmetic_slot(t, owner, selector, other);
    if (!slot->owner) {
        *slot = (HirArithmetic){.owner=owner, .selector=selector, .other=other};
        ++t->arithmetic_count;
    }
    return slot;
}

static uint32_t arithmetic_selector(uint32_t code, bool number_first) {
    return 1 + code * 2 + number_first;
}

/* Zero is reserved for the marker that the subject has been indexed. */
static void arithmetic_index(HirTyper *t, XrHirDefId owner, XrHirTypeId subject) {
    const HirArithmetic *known = arithmetic_slot(t, subject, 0, 0);
    if (known && known->owner) return;
    if (!arithmetic_enter(t, subject, 0, 0)) return;
    const XrHirTypeId self = self_type(t, owner);
    for (XrHirDefId d = def_at(t, owner)->first; d && healthy(t); d = def_at(t, d)->next) {
        if (def_at(t, d)->kind != XR_HIR_DEF_METHOD || !def_at(t, d)->operator_code) continue;
        const uint32_t code = def_at(t, d)->operator_code - 1;
        if (code > XR_HIR_REMAINDER && code != XR_HIR_NEGATE) continue;
        const HirParameters params = parameters_of(t, d);
        if (params.count != (code == XR_HIR_NEGATE ? 1u : 2u)) continue;
        XrHirTypeId left = value_type(t, node_at(t, params.nodes[0])->data);
        XrHirTypeId right = params.count == 2 ? value_type(t, node_at(t, params.nodes[1])->data) : 0;
        if (!left || (params.count == 2 && !right)) continue;
        const bool number_first = xr_xir_type_is_number(xr_hir_type_of(left));
        if ((number_first ? right : left) != self) continue;
        XrHirTypeId other = number_first ? left : right;
        if (self != subject && other) {
            const HirBinder binder = member_binder(t, d, subject);
            other = substitute_with(t, other, &binder);
            if (!other) continue;
        }
        const uint32_t selector = arithmetic_selector(code, number_first);
        HirArithmetic *slot = arithmetic_enter(t, subject, selector, other);
        if (!slot) return;
        if (slot->method) {
            if (self == subject) def_at(t, d)->operator_issue = XR_HIR_OPERATOR_DUPLICATE;
            else slot->method = UINT32_MAX;
            continue;
        }
        slot->method = d;
        if (other && xr_xir_type_is_number(xr_hir_type_of(other))) {
            HirArithmetic *digits = arithmetic_enter(t, subject, selector, HIR_FREE);
            if (!digits) return;
            digits->numbers |= 1u << xr_hir_type_of(other);
        }
    }
}

/* The usual hit takes one probe of the signature table. Only a miss
 * needs to ask whether this instantiation has already been indexed. */
static const HirArithmetic *arithmetic_find(HirTyper *t, XrHirDefId owner, XrHirTypeId subject,
    uint32_t code, bool number_first, XrHirTypeId other) {
    const uint32_t selector = arithmetic_selector(code, number_first);
    const HirArithmetic *slot = arithmetic_slot(t, subject, selector, other);
    if (slot && slot->owner) return slot;
    arithmetic_index(t, owner, subject);
    slot = arithmetic_slot(t, subject, selector, other);
    return slot && slot->owner ? slot : NULL;
}

static XrHirTypeId arithmetic_hint(HirTyper *t, XrHirTypeId subject, uint32_t code, bool number_first, uint8_t digits) {
    const XrHirDefId owner = arithmetic_owner(t, subject);
    if (!owner) return subject;
    const HirArithmetic *hint = arithmetic_find(t, owner, subject, code, number_first, HIR_FREE);
    if (!hint) return HIR_FREE;
    uint32_t types = hint->numbers;
    const bool decimal = digits & HIR_DECIMAL;
    if (decimal) types &= (1u << XR_XIR_F32) | (1u << XR_XIR_F64);
    const XrXirType usual = decimal ? XR_XIR_F64 : XR_XIR_I64;
    if (types & (1u << usual)) return scalar(usual);
    if (!types || (types & (types - 1))) return HIR_FREE;
    uint32_t type = 0;
    for (; types > 1; types >>= 1) ++type;
    return scalar((XrXirType)type);
}

static XrHirOperatorIssue arithmetic_issue(HirTyper *t, XrHirDefId method, XrHirTypeId result) {
    const XrHirDefId owner = def_at(t, method)->parent;
    const XrHirTypeId self = self_type(t, owner);
    if (!self) return XR_HIR_OPERATOR_OK;
    const HirParameters params = parameters_of(t, method);
    if (!params.count) return XR_HIR_OPERATOR_OK;
    XrHirTypeId left = value_type(t, node_at(t, params.nodes[0])->data);
    if (!left) return XR_HIR_OPERATOR_OK;
    if (left != self) {
        if (params.count != 2 || !xr_xir_type_is_number(xr_hir_type_of(left))) return XR_HIR_OPERATOR_WRONG_OWNER;
        XrHirTypeId right = value_type(t, node_at(t, params.nodes[1])->data);
        if (right && right != self) return XR_HIR_OPERATOR_WRONG_OWNER;
    }
    if (is_scalar(result, XR_XIR_UNIT)) return XR_HIR_OPERATOR_NO_VALUE;
    arithmetic_index(t, owner, self);
    return (XrHirOperatorIssue)def_at(t, method)->operator_issue;
}
