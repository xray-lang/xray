/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_compare.inc.c - Comparisons generated on first use
 *
 * KEY CONCEPT:
 *   A derived comparison is an ordinary function of the declaring module.
 *   The first unequal field decides the order, even when neither value is
 *   less than the other. Only equal records reach the inclusive result.
 */
#include "../types/xty_comparison.h"

typedef struct HirRelation {
    bool equality, inclusive, collection, hash;
} HirRelation;

/* A written comparison can ignore an argument altogether. A derived one
 * depends on just the parameters that reach comparisons of its fields. */
static uint8_t comparison_bound(HirTyper *t, XrHirSyntaxId bound) {
    const XrHirDefId target = bound ? syntax_at(t, bound)->target : 0;
    if (!target || def_at(t, target)->module != UINT32_MAX) return XR_HIR_COMPARE_NONE;
    const XrHirTextId name = def_at(t, target)->name;
    if (names(t, name, "Comparable")) return XR_HIR_COMPARE_LESS;
    if (names(t, name, "Hashable") || names(t, name, "Equal")) return XR_HIR_COMPARE_EQUAL;
    return XR_HIR_COMPARE_NONE;
}

static uint8_t field_parameter_need(HirTyper *t, XrHirDefId owner, uint32_t at, bool order) {
    const XrHirSignature *signature = signature_of(t, owner);
    if (at >= signature->type_parameter_count) return XR_HIR_COMPARE_NONE;
    const uint8_t derived = order ? XR_HIR_DERIVES_LESS : XR_HIR_DERIVES_EQUAL;
    if (def_at(t, owner)->comparisons & derived)
        return xr_hir_comparison_need(def_at(t, signature->first_type_parameter + at), order);
    const XrHirDefId method = order ? signature->comparisons.less : signature->comparisons.equal;
    HirBounds walk = {scalar((XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + at)), method, 0};
    uint8_t needed = order && (def_at(t, owner)->comparisons & XR_HIR_DERIVES_EQUAL) ?
        xr_hir_comparison_need(def_at(t, signature->first_type_parameter + at), false) : XR_HIR_COMPARE_NONE;
    for (XrHirSyntaxId list; (list = next_bounds(t, &walk)) != 0;)
        for (uint32_t i = 0; i < listed_types(t, list); ++i) {
            const uint8_t need = comparison_bound(t, listed_type(t, list, i));
            if (need > needed) needed = need;
        }
    return needed;
}

/* Only Equal and Comparable are completely described by comparison
 * strength. Hashable, for example, also requires a hashing method. */
static bool extra_comparison_bound(HirTyper *t, XrHirSyntaxId bound) {
    const XrHirDefId target = bound ? syntax_at(t, bound)->target : 0;
    if (!target) return false;
    if (def_at(t, target)->module != UINT32_MAX) return true;
    const XrHirTextId name = def_at(t, target)->name;
    return !names(t, name, "Equal") && !names(t, name, "Comparable");
}

static bool conditional_operator(HirTyper *t, XrHirDefId method) {
    const XrHirSyntaxId conditions = signature_of(t, method)->conditions;
    for (uint32_t i = 0; i < listed_types(t, conditions); ++i) {
        const XrHirSyntaxId list = listed_type(t, conditions, i);
        for (uint32_t j = 0; j < listed_types(t, list); ++j)
            if (extra_comparison_bound(t, listed_type(t, list, j))) return true;
    }
    return false;
}

static XrHirComparisonCondition *comparison_condition(HirTyper *t, uint32_t id) {
    XR_DCHECK(id && id <= HIR_COUNT(COMPARISON_CONDITIONS), "a field operator has a condition");
    return HIR_ROWS(COMPARISON_CONDITIONS, XrHirComparisonCondition) + id - 1;
}

static bool require_field_operator(HirTyper *t, XrHirDefId owner, XrHirComparisonCondition condition) {
    if (!healthy(t) || !condition.receiver || !xr_xir_type_span(&t->tree->pool, xr_hir_type_of(condition.receiver)))
        return false;
    const uint32_t signature = def_at(t, owner)->signature;
    XrHirSignature *decl = &HIR_ROWS(SIGNATURES, XrHirSignature)[signature - 1];
    for (uint32_t i = decl->comparison_conditions; i;) {
        XrHirComparisonCondition *known = comparison_condition(t, i);
        if (known->receiver == condition.receiver && known->less == condition.less) {
            if (!known->order_only || condition.order_only) return false;
            known->order_only = false;
            return true;
        }
        i = known->next;
    }
    XrHirComparisonCondition *added = xr_hir_tree_append(t->tree, XR_HIR_TABLE_COMPARISON_CONDITIONS, 1);
    if (!added) return false;
    condition.next = decl->comparison_conditions;
    *added = condition;
    decl->comparison_conditions = HIR_COUNT(COMPARISON_CONDITIONS);
    return true;
}

/* Carry a requirement through a wrapper in the wrapper's argument order.
 * A forward declaration can acquire more requirements on the next pass. */
static bool project_field_operators(HirTyper *t, XrHirDefId owner, XrHirTypeId type, bool order, bool less) {
    const XrHirDefId inner = xr_hir_pool_definition(t->tree, type);
    const XrHirSignature *signature = signature_of(t, inner);
    const XrHirDefId method = less ? signature->comparisons.less : signature->comparisons.equal;
    bool changed = false;
    if (method && conditional_operator(t, method))
        changed = require_field_operator(t, owner, (XrHirComparisonCondition){type, 0, less, order});
    if (!signature->comparison_conditions) return changed;
    const HirBinder binder = declaration_binder(t, inner, type);
    bool identity = true;
    for (uint32_t i = 0; i < binder.count; ++i)
        if (binder.with[i] != scalar((XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + i))) identity = false;
    for (uint32_t i = signature->comparison_conditions; i && healthy(t);) {
        XrHirComparisonCondition condition = *comparison_condition(t, i);
        i = condition.next;
        if (condition.order_only && !less) continue;
        condition.order_only = order;
        if (!identity) condition.receiver = substitute_with(t, condition.receiver, &binder);
        changed |= require_field_operator(t, owner, condition);
    }
    return changed;
}

static bool mark_compared_parameters(HirTyper *t, XrHirDefId owner, XrHirTypeId type, bool order, uint8_t need,
    uint32_t depth) {
    if (!type || !healthy(t) || !xr_xir_type_span(&t->tree->pool, xr_hir_type_of(type))) return false;
    if (depth >= HIR_CONSTANT_DEPTH) {
        fail(t, XR_COMPILE_RESOURCE_OVERFLOW);
        return false;
    }
    if (xr_xir_type_is_parameter(xr_hir_type_of(type))) {
        const uint32_t at = (uint32_t)xr_hir_type_of(type) - XR_XIR_TYPE_PARAMETER_BASE;
        const XrHirSignature *signature = signature_of(t, owner);
        if (at >= signature->type_parameter_count) return false;
        XrHirDefinition *parameter = def_at(t, signature->first_type_parameter + at);
        uint8_t *known = order ? &parameter->order_need : &parameter->equal_need;
        if (*known >= need) return false;
        *known = need;
        return true;
    }
    const XrXirTypeNode *row = xr_hir_pool_node(t->tree, type);
    if (!row) return false;
    if (row->kind == XR_XIR_TYPE_ARRAY || row->kind == XR_XIR_TYPE_NULLABLE)
        return need == XR_HIR_COMPARE_EQUAL &&
            mark_compared_parameters(t, owner, xr_hir_type_id(row->element), order, need, depth + 1);
    /* Projecting a field can append to the type pool. Member vectors
     * belong to the pool's stable storage, the row itself does not. */
    const XrXirTypeNode field = *row;
    bool changed = false;
    if (field.kind == XR_XIR_TYPE_TUPLE) {
        /* A tuple calls < on its members. The special field order of
         * bool and rune applies only to the field of a derived type. */
        const uint8_t member = need >= XR_HIR_COMPARE_ORDER ? XR_HIR_COMPARE_LESS : XR_HIR_COMPARE_EQUAL;
        for (uint32_t i = 0; i < field.parameter_count && healthy(t); ++i)
            changed |= mark_compared_parameters(t, owner, xr_hir_type_id(field.parameters[i].type), order, member, depth + 1);
    }
    if (field.kind == XR_XIR_TYPE_NOMINAL) {
        const XrHirDefId inner = xr_hir_pool_definition(t->tree, type);
        changed = project_field_operators(t, owner, type, order, need >= XR_HIR_COMPARE_ORDER);
        for (uint32_t i = 0; i < field.nominal.argument_count && healthy(t); ++i) {
            const uint8_t argument = field_parameter_need(t, inner, i, need >= XR_HIR_COMPARE_ORDER);
            if (argument)
                changed |= mark_compared_parameters(t, owner, xr_hir_type_id(field.nominal.arguments[i]), order, argument, depth + 1);
        }
    }
    return changed;
}

/* Fields may refer to later declarations or back to the same type. Each
 * pass adds a requirement to a parameter or finishes the new declarations. */
static void infer_comparison_parameters(HirTyper *t) {
    const uint32_t first = t->comparison_parameters + 1, last = t->definitions;
    t->comparison_parameters = last;
    bool changed;
    do {
        changed = false;
        for (XrHirDefId d = first; d <= last && healthy(t); ++d) {
            const uint8_t kind = def_at(t, d)->kind, flags = def_at(t, d)->comparisons;
            if ((kind != XR_HIR_DEF_STRUCT && kind != XR_HIR_DEF_CLASS && kind != XR_HIR_DEF_ENUM) ||
                !(flags & XR_HIR_DERIVES_EQUAL) || !own_parameters(t, d)) continue;
            const bool variants = kind == XR_HIR_DEF_ENUM;
            for (XrHirDefId v = variants ? def_at(t, d)->first : d; v && healthy(t);
                 v = variants ? def_at(t, v)->next : 0) {
                if (variants && def_at(t, v)->kind != XR_HIR_DEF_VARIANT) continue;
                for (XrHirDefId f = next_field(t, v, 0); f && healthy(t); f = next_field(t, v, f)) {
                    const XrHirTypeId type = value_type(t, f);
                    changed |= mark_compared_parameters(t, d, type, false, XR_HIR_COMPARE_EQUAL, 0);
                    if (flags & XR_HIR_DERIVES_LESS)
                        changed |= mark_compared_parameters(t, d, type, true, XR_HIR_COMPARE_ORDER, 0);
                }
            }
        }
    } while (changed && healthy(t));
}

#include "xhir_tree_infer_field_comparison.inc.c"

static XrHirTypeId comparison_element(HirTyper *t, XrHirTypeId type) {
    return type ? xr_hir_type_id(xr_xir_comparison_element(&t->tree->pool, xr_hir_type_of(type))) : 0;
}

/* The built-in equality of a payloadless enum compares its tags. An
 * array of these values uses the library's ordinary element selector. */
static bool plain_enum(HirTyper *t, XrHirDefId owner) {
    return owner && owner <= t->definitions && def_at(t, owner)->kind == XR_HIR_DEF_ENUM &&
        !def_at(t, owner)->comparisons && !(t->forms[owner] & HIR_ENUM_PAYLOAD);
}

/* A single enum or its optional has a direct tag comparison. */
static bool array_operand(HirTyper *t, XrHirTypeId type) {
    if (xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_NULLABLE))
        type = xr_hir_pool_element(t->tree, type);
    return xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_ARRAY);
}

/* Whether the operator visits the elements with the library's selector: they
 * have a comparison of their own, their type is not known here, or the one
 * operation on whole arrays cannot read them. */
static bool compares_elements(HirTyper *t, XrHirTypeId type) {
    if (!type) return false;
    const XrHirTypeId element = comparison_element(t, type);
    if (element == type) return false;
    if (xr_hir_pool_is(t->tree, element, XR_XIR_TYPE_TUPLE)) return true;
    if (xr_xir_type_is_parameter(xr_hir_type_of(element)))
        return has_builtin_bound(t, element, "Equal") || has_builtin_bound(t, element, "Comparable") ||
            has_builtin_bound(t, element, "Hashable");
    if ((uint32_t)xr_hir_type_of(element) < XR_XIR_CONSTRUCTED_TYPE_BASE)
        return xr_xir_comparison_optional_arrays(&t->tree->pool, xr_hir_type_of(type));
    const XrHirDefId owner = xr_hir_pool_definition(t->tree, element);
    return owner && ((def_at(t, owner)->comparisons & (XR_HIR_HAS_EQUAL | XR_HIR_DERIVES_EQUAL)) ||
        (array_operand(t, type) && plain_enum(t, owner)));
}

static void needs_comparison(HirTyper *, XrHirTypeId, bool, uint32_t);

/* A written equality may itself compare arguments by order. Propagate
 * the operator's requirements, including equality when ordering fields. */
static void needs_comparison_arguments(HirTyper *t, XrHirDefId owner, const XrXirTypeNode *row, bool order,
    uint32_t depth) {
    if (!row || row->kind != XR_XIR_TYPE_NOMINAL) return;
    const XrXirTypeNode field = *row;
    for (uint32_t i = 0; i < field.nominal.argument_count && healthy(t); ++i) {
        const uint8_t need = field_parameter_need(t, owner, i, order);
        if (need) needs_comparison(t, xr_hir_type_id(field.nominal.arguments[i]), need >= XR_HIR_COMPARE_ORDER, depth);
    }
}

/* A tuple may be displayed without comparing it. A handwritten operator
 * can ignore that part of its operand. Only a comparison requests Equal. */
static HirCompared *compared_type(HirTyper *t, XrHirTypeId type) {
    const uint32_t index = type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (index > t->compared_count) {
        uint32_t count = t->tree->pool.count;
        if (count <= UINT32_MAX / 2) count *= 2;
        lengthen(t, (void **)&t->compared, t->compared_count, count, sizeof(*t->compared));
        if (!healthy(t)) return NULL;
        t->compared_count = count;
    }
    return t->compared + index;
}

static HirTupleComparison *tuple_shape(HirTyper *t, XrHirTypeId type, uint32_t n) {
    const uint32_t index = type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    uint32_t *ordinal = n <= HIR_BINDER_LIMIT ? &t->tuple_arity[n] : &t->compared[index].tuple;
    if (!*ordinal) {
        if (!xr_hir_tree_reserve(t->tree, (void **)&t->comparisons, &t->comparison_capacity,
                t->comparison_count + 1, sizeof(*t->comparisons))) return NULL;
        t->comparisons[t->comparison_count] = (HirTupleComparison){.type = type};
        *ordinal = ++t->comparison_count;
    }
    t->compared[index].tuple = *ordinal;
    return &t->comparisons[*ordinal - 1];
}

/* A generic body keeps calling the same library function. Its use at a
 * concrete type asks for a row, including rows for the type arguments
 * that a derived body will compare. Writing the rows waits until every
 * declaration in the current module has been read. */
static void needs_comparison(HirTyper *t, XrHirTypeId type, bool order, uint32_t depth) {
    if (!healthy(t)) return;
    if (!order) type = comparison_element(t, type);
    const XrXirTypeNode *row = xr_hir_pool_node(t->tree, type);
    const bool tuple = row && row->kind == XR_XIR_TYPE_TUPLE && row->parameter_count > 1 &&
        row->parameter_span <= HIR_BINDER_LIMIT;
    const XrHirDefId owner = xr_hir_pool_definition(t->tree, type);
    if (!tuple && (!owner || !def_at(t, owner)->comparisons)) return;
    HirCompared *compared = compared_type(t, type);
    if (!compared) return;
    /* A nominal type may use the same argument more than once. Follow
     * each shared subtree once for each of equality and order. */
    const uint8_t request = order ? 2 : 1;
    if (compared->request >= request) return;
    compared->request = request;
    if (depth == 128) {
        fail(t, XR_COMPILE_RESOURCE_OVERFLOW);
        return;
    }
    t->bound_comparisons = true;
    if (tuple) {
        const XrXirTypeNode fields = *row;
        const uint32_t n = fields.parameter_count;
        HirTupleComparison *shape = tuple_shape(t, type, n);
        if (!shape) return;
        shape->compared = true;
        shape->order |= order;
        for (uint32_t i = 0; i < n && healthy(t); ++i)
            needs_comparison(t, xr_hir_type_id(fields.parameters[i].type), order, depth + 1);
        return;
    }
    if (!comparison_for_arguments(t, owner, type, false)) t->forms[owner] |= HIR_BOUND_EQUAL;
    if (order && !comparison_for_arguments(t, owner, type, true)) t->forms[owner] |= HIR_BOUND_ORDER;
    needs_comparison_arguments(t, owner, xr_hir_pool_node(t->tree, type), order, depth + 1);
}

/* A hash of a generic record also reaches the arguments used by its
 * fields. A type with no stored argument needs no method for that argument. */
static void needs_hash(HirTyper *t, XrHirTypeId type, uint32_t depth) {
    const XrHirDefId owner = xr_hir_pool_definition(t->tree, type);
    if (!owner || !healthy(t) || !t->tree->input.write) return;
    HirCompared *seen = compared_type(t, type);
    if (!seen || seen->hashed) return;
    seen->hashed = true;
    if (depth == 128) {
        fail(t, XR_COMPILE_RESOURCE_OVERFLOW);
        return;
    }
    request_hash(t, owner);
    const XrXirTypeNode row = *xr_hir_pool_node(t->tree, type);
    for (uint32_t i = 0; i < row.nominal.argument_count && healthy(t); ++i)
        if (field_parameter_need(t, owner, i, false))
            needs_hash(t, xr_hir_type_id(row.nominal.arguments[i]), depth + 1);
}

static void comparison_bounds(HirTyper *t, XrHirSyntaxId list, XrHirTypeId type) {
    for (uint32_t i = 0; i < listed_types(t, list); ++i) {
        const XrHirSyntaxId bound = listed_type(t, list, i);
        const uint8_t need = comparison_bound(t, bound);
        if (need && names(t, syntax_at(t, bound)->name, "Hashable")) needs_hash(t, type, 0);
        if (need) needs_comparison(t, type, need >= XR_HIR_COMPARE_ORDER, 0);
    }
}

static void binds_comparisons(HirTyper *t, XrHirDefId definition, const HirBinder *binder) {
    if (!t->tree->input.write || !binder->count) return;
    for (XrHirDefId owner = definition; owner; owner = def_at(t, owner)->parent) {
        const uint32_t count = own_parameters(t, owner), base = count ? outer_parameters(t, owner) : 0;
        for (uint32_t i = 0; i < count && base + i < binder->count && base + i < HIR_BINDER_LIMIT; ++i) {
            const XrHirDefId p = signature_of(t, owner)->first_type_parameter + i;
            comparison_bounds(t, def_at(t, p)->type, binder->with[base + i]);
        }
    }
    const XrHirSyntaxId list = signature_of(t, definition)->conditions;
    for (uint32_t i = 0; i < listed_types(t, list); ++i) {
        const XrHirSyntaxId bound = listed_type(t, list, i);
        const XrHirDefId parameter = bound ? syntax_at(t, bound)->target : 0;
        if (!parameter) continue;
        const XrHirDefId owner = def_at(t, parameter)->parent;
        const uint32_t at = outer_parameters(t, owner) + parameter - signature_of(t, owner)->first_type_parameter;
        if (at < binder->count && at < HIR_BINDER_LIMIT)
            comparison_bounds(t, bound, binder->with[at]);
    }
}

static void put_compared(HirTyper *t, HirForm *form, const char *side, XrHirDefId field, uint32_t payload) {
    put(t, form, side);
    if (!field) {
        put(t, form, "[");
        put_number(t, form, payload - 1);
        put(t, form, "]");
    } else if (payload) {
        put_number(t, form, payload);
    } else {
        put(t, form, ".");
        put(t, form, text_at(t, def_at(t, field)->name));
    }
}

static void put_collection_call(HirTyper *t, HirForm *form, XrHirLibrary target, XrHirDefId field, uint32_t payload) {
    put_declaration(t, form, t->tree->library[target]);
    put(t, form, "(");
    put_compared(t, form, "a", field, payload);
    put(t, form, ", ");
    put_compared(t, form, "b", field, payload);
    put(t, form, ")");
}

static void put_field_comparison(HirTyper *t, HirForm *form, XrHirDefId field, uint32_t payload, HirRelation relation) {
    if (relation.collection) {
        if (field) needs_comparison(t, value_type(t, field), !relation.equality, 0);
        put(t, form, "    if (!");
        put_collection_call(t, form, XR_HIR_LIBRARY_SAME, field, payload);
        put(t, form, ") { return ");
        if (relation.equality)
            put(t, form, "false");
        else
            put_collection_call(t, form, XR_HIR_LIBRARY_BEFORE, field, payload);
        put(t, form, " }\n");
        return;
    }
    /* An operator names its receiver implicitly. A generated function
     * must import that type just as the field declaration did. */
    const XrHirTypeId type = field ? form_parameter(form, value_type(t, field)) : 0;
    const XrHirDefId owner = xr_hir_pool_definition(t->tree, type);
    if (owner && def_at(t, owner)->comparisons) form_declaration(t, form, owner);
    put(t, form, "    if (");
    put_compared(t, form, "a", field, payload);
    put(t, form, " != ");
    put_compared(t, form, "b", field, payload);
    put(t, form, ") { return ");
    if (relation.equality) {
        put(t, form, "false");
    } else {
        const bool rune = is_scalar(type, XR_XIR_RUNE), boolean = is_scalar(type, XR_XIR_BOOL);
        put(t, form, rune ? "i64(" : boolean ? "!" : "");
        put_compared(t, form, "a", field, payload);
        put(t, form, rune ? ") < i64(" : boolean ? " && " : " < ");
        put_compared(t, form, "b", field, payload);
        if (rune) put(t, form, ")");
    }
    put(t, form, " }\n");
}

static void put_variant_pattern(HirTyper *t, HirForm *form, XrHirDefId variant, const char *side) {
    put(t, form, "N0.");
    put(t, form, text_at(t, def_at(t, variant)->name));
    put(t, form, " { ");
    uint32_t payload = 0;
    for (XrHirDefId f = next_field(t, variant, 0); f && healthy(t); f = next_field(t, variant, f)) {
        if (payload) put(t, form, ", ");
        put(t, form, text_at(t, def_at(t, f)->name));
        put(t, form, ": ");
        put_compared(t, form, side, f, ++payload);
    }
    put(t, form, " } => {\n");
}

static void put_enum_comparison(HirTyper *t, HirForm *form, XrHirDefId owner, HirRelation relation) {
    put(t, form, "    if (a.ordinal != b.ordinal) { return ");
    put(t, form, relation.equality ? "false" : "a.ordinal < b.ordinal");
    put(t, form, " }\n");
    bool started = false, empty = false;
    for (XrHirDefId v = def_at(t, owner)->first; v && healthy(t); v = def_at(t, v)->next) {
        if (def_at(t, v)->kind != XR_HIR_DEF_VARIANT) continue;
        if (!def_at(t, v)->first) {
            empty = true;
            continue;
        }
        put(t, form, started ? ",\n" : "    match (a) {\n");
        started = true;
        put_variant_pattern(t, form, v, "a");
        put(t, form, "    match (b) {\n");
        put_variant_pattern(t, form, v, "b");
        uint32_t payload = 0;
        for (XrHirDefId f = next_field(t, v, 0); f && healthy(t); f = next_field(t, v, f))
            put_field_comparison(t, form, f, ++payload, relation);
        put(t, form, "    }, _ => {}\n    }\n    }");
    }
    if (started) put(t, form, empty ? ", _ => {}\n    }\n" : "\n    }\n");
}

/* Only a parameter used by the field operator inherits its conditions.
 * Interface arguments are substituted too, including reordered ones. */
static void put_field_bounds(HirTyper *t, HirForm *form, XrHirDefId owner, uint32_t at, bool order, bool *any) {
    const XrHirTypeId parameter = scalar((XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + at));
    HirFieldBounds walk = {.next = signature_of(t, owner)->comparison_conditions, .order = order};
    for (XrHirSyntaxId bound; (bound = next_field_bound(t, &walk)) != 0;) {
        if (walk.subject != parameter) continue;
        put(t, form, *any ? " & " : ": ");
        put_bound(t, form, bound, &walk.receiver);
        *any = true;
    }
}

static void put_comparison_parameters(HirTyper *t, HirForm *form, XrHirDefId owner, HirRelation relation) {
    uint32_t count = own_parameters(t, owner);
    const XrHirDefId method = relation.equality ?
        (def_at(t, owner)->comparisons & XR_HIR_HAS_EQUAL ? signature_of(t, owner)->comparisons.equal : 0) :
        signature_of(t, owner)->comparisons.less;
    if (!method && count && owner > t->comparison_parameters) infer_comparison_parameters(t);
    bool started = false;
    for (uint32_t i = 0; i < count && healthy(t); ++i) {
        const XrHirTypeId parameter = scalar((XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + i));
        if (form_parameter(form, parameter) != parameter) continue;
        put(t, form, started ? ", P" : "<P");
        started = true;
        put_number(t, form, i);
        /* Two positions in a form can stand for the same parameter. It
         * inherits the declared and field bounds of both positions. */
        bool any = false;
        bool hashable = false;
        uint8_t needed = XR_HIR_COMPARE_NONE, known = XR_HIR_COMPARE_NONE;
        const uint32_t stop = form->argument_count ? count : i + 1;
        for (uint32_t at = i; at < stop && healthy(t); ++at) {
            const XrHirTypeId original = scalar((XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + at));
            if (form_parameter(form, original) != parameter) continue;
            const uint8_t need = field_parameter_need(t, owner, at, !relation.equality);
            if (need > needed) needed = need;
            HirBounds walk = {original, method ? method : owner, 0};
            for (XrHirSyntaxId list; healthy(t) && (list = next_bounds(t, &walk)) != 0;)
                for (uint32_t j = 0; j < listed_types(t, list) && healthy(t); ++j) {
                    const XrHirSyntaxId bound = listed_type(t, list, j);
                    if (!bound) continue;
                    const uint8_t strength = comparison_bound(t, bound);
                    if (strength > known) known = strength;
                    if (strength && names(t, syntax_at(t, bound)->name, "Hashable")) hashable = true;
                    put(t, form, any ? " & " : ": ");
                    put_bound(t, form, bound, NULL);
                    any = true;
                }
            put_field_bounds(t, form, owner, at, !relation.equality, &any);
        }
        if (relation.hash && needed && !hashable) {
            put(t, form, any ? " & Hashable" : ": Hashable");
        } else if (known < needed && (!method || (def_at(t, owner)->comparisons & XR_HIR_DERIVES_EQUAL))) {
            put(t, form, any ? " & " : ": ");
            put(t, form, needed >= XR_HIR_COMPARE_ORDER ? "Comparable" : "Equal");
        }
    }
    if (started) put(t, form, ">");
}

static void put_comparison_header(HirTyper *t, HirForm *form, XrHirDefId owner, HirRelation relation) {
    put_comparison_parameters(t, form, owner, relation);
    put(t, form, "(a: N0");
    put_arguments(t, form, owner);
    put(t, form, ", b: N0");
    put_arguments(t, form, owner);
    put(t, form, ") -> bool {\n");
}

static void write_comparison(HirTyper *t, HirFieldComparison shape, XrHirDefId function, XrHirDefId shared,
    HirRelation relation) {
    const XrHirDefId owner = shape.owner;
    HirForm form = field_comparison_form(t, shape, function);
    put(t, &form, "@by_type(N1, N0");
    put_arguments(t, &form, owner);
    if (shared) {
        put(t, &form, ")\n@by_type(");
        put_declaration(t, &form, shared);
        put(t, &form, ", N0");
        put_arguments(t, &form, owner);
    }
    put(t, &form, ")\nfn compare");
    put_comparison_header(t, &form, owner, relation);
    if (def_at(t, owner)->comparisons & (relation.equality ? XR_HIR_HAS_EQUAL : XR_HIR_HAS_LESS)) {
        put(t, &form, relation.equality ? "    return a == b\n}\n" :
            relation.inclusive ? "    return a <= b\n}\n" : "    return a < b\n}\n");
        close_form(t, &form);
        return;
    }
    /* Hashable needs the identity of an equality with this exact owner. */
    const bool key = relation.equality && (relation.collection || shared) && (t->forms[owner] & HIR_HASH_EQUAL);
    for (XrHirDefId f = next_field(t, owner, 0); !key && f && healthy(t); f = next_field(t, owner, f)) {
        if (!(def_at(t, f)->flags & (XR_HIR_DEF_PRIVATE | XR_HIR_DEF_PROTECTED))) continue;
        form.read = "compareFields";
        break;
    }
    if (key) form.read = "equalFields";
    if (form.read) {
        put(t, &form, "    return ");
        put(t, &form, form.read);
        put(t, &form, "(a, b)\n}\nfn ");
        put(t, &form, form.read);
        put_comparison_header(t, &form, owner, relation);
    }
    if (def_at(t, owner)->kind == XR_HIR_DEF_ENUM)
        put_enum_comparison(t, &form, owner, relation);
    else
        for (XrHirDefId f = next_field(t, owner, 0); f && healthy(t); f = next_field(t, owner, f))
            put_field_comparison(t, &form, f, 0, relation);
    put(t, &form, relation.equality || relation.inclusive ? "    return true\n}\n" : "    return false\n}\n");
    const XrHirDefId reader = close_form(t, &form);
    if (reader) {
        def_at(t, reader)->flags |= XR_HIR_DEF_COMPARE_FIELDS | XR_HIR_DEF_NO_SUSPEND;
        if (key)
            HIR_ROWS(SIGNATURES, XrHirSignature)[def_at(t, owner)->signature - 1].comparisons.equal = reader;
        /* The field reader runs in the declaring module. It tests equality
         * first and uses a strict comparison to order unequal fields. */
        const uint32_t caller = t->here.module;
        t->here.module = def_at(t, owner)->module;
        library_function(t, relation.collection ? XR_HIR_LIBRARY_SAME : XR_HIR_LIBRARY_EQUAL);
        if (!relation.equality)
            library_function(t, relation.collection ? XR_HIR_LIBRARY_BEFORE : XR_HIR_LIBRARY_LESS);
        t->here.module = caller;
    }
}

/* A user-defined operator decides its own semantics. Only generated code
 * that can reach a floating-point value needs separate collection bodies. */
static bool comparison_has_floats(HirTyper *t, XrHirDefId owner, uint32_t depth);

static bool field_has_floats(HirTyper *t, XrHirTypeId type, uint32_t depth) {
    if (!healthy(t) || depth >= 128 || !type || xr_xir_type_is_parameter(xr_hir_type_of(type))) return true;
    if (is_scalar(type, XR_XIR_F32) || is_scalar(type, XR_XIR_F64)) return true;
    const XrXirTypeNode *row = xr_hir_pool_node(t->tree, type);
    if (!row) return false;
    if (row->kind == XR_XIR_TYPE_ARRAY || row->kind == XR_XIR_TYPE_NULLABLE)
        return field_has_floats(t, xr_hir_type_id(row->element), depth + 1);
    if (row->kind == XR_XIR_TYPE_TUPLE) {
        const XrXirTypeNode tuple = *row;
        for (uint32_t p = 0; p < tuple.parameter_count; ++p)
            if (field_has_floats(t, xr_hir_type_id(tuple.parameters[p].type), depth + 1)) return true;
    }
    const XrHirDefId owner = xr_hir_pool_definition(t->tree, type);
    return owner && (def_at(t, owner)->comparisons & XR_HIR_DERIVES_EQUAL) && comparison_has_floats(t, owner, depth + 1);
}

static bool fields_have_floats(HirTyper *t, XrHirDefId owner, const HirForm *form, uint32_t depth) {
    const bool enumeration = def_at(t, owner)->kind == XR_HIR_DEF_ENUM;
    for (XrHirDefId item = enumeration ? def_at(t, owner)->first : owner; item && healthy(t);
         item = enumeration ? def_at(t, item)->next : 0) {
        if (enumeration && def_at(t, item)->kind != XR_HIR_DEF_VARIANT) continue;
        for (XrHirDefId field = next_field(t, item, 0); field && healthy(t); field = next_field(t, item, field)) {
            XrHirTypeId type = value_type(t, field);
            if (field_has_floats(t, form ? form_parameter(form, type) : type, depth + 1)) return true;
        }
    }
    return false;
}

static bool comparison_has_floats(HirTyper *t, XrHirDefId owner, uint32_t depth) {
    if (!healthy(t) || depth >= 128) return true;
    if (t->forms[owner] & HIR_FLOAT_CHECKED) return (t->forms[owner] & HIR_FLOAT_FIELD) != 0;
    /* A recursive reference may lead to a floating-point field not yet visited. */
    t->forms[owner] |= HIR_FLOAT_CHECKED | HIR_FLOAT_FIELD;
    if (fields_have_floats(t, owner, NULL, depth)) return true;
    t->forms[owner] &= ~HIR_FLOAT_FIELD;
    return false;
}

/* The caller uses the library. Only the implementation depends on the type,
 * so even a use in the declaring module cannot create an import cycle. */
static XrHirDefId derived_comparison(HirTyper *t, XrHirDefId owner, HirRelation relation) {
    const XrHirLibrary collection = relation.equality ? XR_HIR_LIBRARY_SAME : XR_HIR_LIBRARY_BEFORE;
    const XrHirLibrary selection = relation.collection ? collection : relation.equality ? XR_HIR_LIBRARY_EQUAL :
        relation.inclusive ? XR_HIR_LIBRARY_AT_MOST : XR_HIR_LIBRARY_LESS;
    const XrHirDefId function = library_function(t, selection);
    if (function && owner && !(t->forms[owner] & 1u << selection)) {
        t->forms[owner] |= 1u << selection;
        XrHirDefId shared = 0;
        const bool user = (def_at(t, owner)->comparisons & (relation.equality ? XR_HIR_HAS_EQUAL : XR_HIR_HAS_LESS)) != 0;
        if (!relation.inclusive && !relation.collection && (user || !comparison_has_floats(t, owner, 0))) {
            shared = library_function(t, collection);
            t->forms[owner] |= 1u << collection;
        }
        if (relation.collection && !relation.equality)
            library_function(t, XR_HIR_LIBRARY_SAME);
        if (healthy(t)) write_comparison(t, (HirFieldComparison){.owner = owner}, function, shared, relation);
    }
    return function;
}

#include "xhir_tree_infer_hash.inc.c"
#include "xhir_tree_infer_tuple_compare.inc.c"

static void write_bound_comparisons(HirTyper *t) {
    if (!t->bound_comparisons) return;
    t->bound_comparisons = false;
    write_tuple_comparisons(t);
    while (t->field_comparison_written < t->field_comparison_count && healthy(t)) {
        const HirFieldComparison shape = t->field_comparisons[t->field_comparison_written++];
        t->here = (HirPlace){.module = def_at(t, shape.owner)->module};
        const HirForm form = field_comparison_form(t, shape, 0);
        const bool separate = fields_have_floats(t, shape.owner, &form, 0);
        if (!shape.order) {
            const XrHirDefId equal = library_function(t, XR_HIR_LIBRARY_EQUAL);
            const XrHirDefId same = library_function(t, XR_HIR_LIBRARY_SAME);
            if (!equal || !same || !healthy(t)) continue;
            write_comparison(t, shape, equal, separate ? 0 : same, (HirRelation){.equality = true});
            if (separate) write_comparison(t, shape, same, 0, (HirRelation){.equality = true, .collection = true});
            continue;
        }
        const XrHirDefId less = library_function(t, XR_HIR_LIBRARY_LESS);
        const XrHirDefId inclusive = library_function(t, XR_HIR_LIBRARY_AT_MOST);
        const XrHirDefId before = library_function(t, XR_HIR_LIBRARY_BEFORE);
        if (!less || !inclusive || !before || !healthy(t)) continue;
        write_comparison(t, shape, less, separate ? 0 : before, (HirRelation){0});
        write_comparison(t, shape, inclusive, 0, (HirRelation){.inclusive = true});
        if (separate && library_function(t, XR_HIR_LIBRARY_SAME))
            write_comparison(t, shape, before, 0, (HirRelation){.collection = true});
    }
    for (XrHirDefId d = 1; d <= t->definitions && healthy(t); ++d) {
        if (!is_nominal_kind(def_at(t, d)->kind)) continue;
        const uint32_t bound = t->forms[d];
        if (!(bound & (HIR_BOUND_EQUAL | HIR_BOUND_ORDER))) continue;
        t->forms[d] &= ~(HIR_BOUND_EQUAL | HIR_BOUND_ORDER);
        t->here = (HirPlace){.module = def_at(t, d)->module};
        const uint8_t flags = def_at(t, d)->comparisons;
        if ((bound & HIR_BOUND_EQUAL) && (flags & (XR_HIR_HAS_EQUAL | XR_HIR_DERIVES_EQUAL))) {
            derived_comparison(t, d, (HirRelation){.equality = true});
            derived_comparison(t, d, (HirRelation){.equality = true, .collection = true});
        }
        if ((bound & HIR_BOUND_ORDER) && (flags & (XR_HIR_HAS_LESS | XR_HIR_DERIVES_LESS))) {
            derived_comparison(t, d, (HirRelation){0});
            derived_comparison(t, d, (HirRelation){.inclusive = true});
            derived_comparison(t, d, (HirRelation){.collection = true});
        }
    }
}
