/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_field_comparison.inc.c - Arguments fixed by a field comparison
 *
 * KEY CONCEPT:
 *   A comparison normally has one generic implementation. A field may
 *   determine some arguments of this implementation. Keep the rest open.
 */
typedef struct HirFieldBounds {
    uint32_t next, at, item;
    bool order;
    XrHirSyntaxId conditions, list;
    XrHirDefId first;
    HirBinder receiver;
    XrHirTypeId subject;
} HirFieldBounds;

/* Visit the bounds in the original method, with the receiver as it
 * appears in the type that derives the comparison. */
static XrHirSyntaxId next_field_bound(HirTyper *t, HirFieldBounds *walk) {
    while (healthy(t)) {
        if (walk->item < listed_types(t, walk->list)) {
            const XrHirSyntaxId bound = listed_type(t, walk->list, walk->item++);
            if (extra_comparison_bound(t, bound)) return bound;
            continue;
        }
        if (walk->at < listed_types(t, walk->conditions)) {
            const XrHirSyntaxId list = listed_type(t, walk->conditions, walk->at++);
            if (!list) continue;
            const uint32_t index = syntax_at(t, list)->target - walk->first;
            if (index >= walk->receiver.count) continue;
            walk->subject = walk->receiver.with[index];
            walk->list = list;
            walk->item = 0;
            continue;
        }
        if (!walk->next) break;
        const XrHirComparisonCondition condition = *comparison_condition(t, walk->next);
        walk->next = condition.next;
        if (condition.order_only && !walk->order) continue;
        const XrHirDefId inner = xr_hir_pool_definition(t->tree, condition.receiver);
        const XrHirSignature *signature = signature_of(t, inner);
        const XrHirDefId method = condition.less ? signature->comparisons.less : signature->comparisons.equal;
        walk->receiver = member_binder(t, method, condition.receiver);
        walk->conditions = signature_of(t, method)->conditions;
        walk->first = signature->first_type_parameter;
        walk->at = 0;
    }
    return 0;
}

/* A bound on a type parameter is written on the comparison itself.
 * With a nominal subject, match the required application against the
 * applications the subject declares. A type may implement several. */
static bool match_field_interface(HirTyper *t, const HirFieldBounds *walk, XrHirSyntaxId bound,
    const HirBinder *arguments, HirBinder *fixed) {
    const XrHirDefId concrete = xr_hir_pool_definition(t->tree, walk->subject);
    if (!concrete || !listed_types(t, bound)) return true;
    const XrHirDefId target = interface_of(t, bound);
    if (!target) return true;
    const XrHirSyntaxId interfaces = signature_of(t, concrete)->interfaces;
    const HirBinder implementation = declaration_binder(t, concrete, walk->subject);
    bool declared = false;
    for (uint32_t i = 0; i < listed_types(t, interfaces) && healthy(t); ++i) {
        const XrHirSyntaxId applied = listed_type(t, interfaces, i);
        if (interface_of(t, applied) != target || listed_types(t, applied) != listed_types(t, bound)) continue;
        declared = true;
        HirBinder candidate = *fixed;
        uint32_t p = 0;
        for (; p < listed_types(t, bound) && healthy(t); ++p) {
            const XrHirTypeId formal = type_argument(t, listed_type(t, bound, p));
            const XrHirTypeId actual = type_argument(t, listed_type(t, applied, p));
            const XrHirTypeId wanted = substitute_with(t, formal, &walk->receiver);
            const XrHirTypeId offered = substitute_with(t, actual, &implementation);
            if (wanted && wanted == offered) continue;
            const XrHirTypeId known = substitute_with(t, wanted, arguments);
            if (!known || known != substitute_with(t, offered, arguments)) break;
            match_types(t, &candidate, wanted, known);
            match_types(t, &candidate, offered, known);
        }
        if (p == listed_types(t, bound)) {
            *fixed = candidate;
            return true;
        }
    }
    return !declared;
}

/* Rename an open argument into the comparison's own parameters. For
 * Row<T, T> the first position binds T. Row<T, Array<T>> can use that
 * same parameter inside the second argument. */
static void rename_field_arguments(HirTyper *t, HirBinder *fixed) {
    HirBinder names = {.count = HIR_BINDER_LIMIT};
    for (uint32_t i = 0; i < fixed->count; ++i) {
        const XrHirTypeId type = fixed->with[i];
        if (!type || !xr_xir_type_is_parameter(xr_hir_type_of(type))) continue;
        const uint32_t index = (uint32_t)xr_hir_type_of(type) - XR_XIR_TYPE_PARAMETER_BASE;
        if (index < names.count && !names.with[index])
            names.with[index] = scalar((XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + i));
    }
    for (uint32_t i = 0; i < fixed->count; ++i) {
        const XrHirTypeId type = fixed->with[i];
        if (!type || !xr_xir_type_span(&t->tree->pool, xr_hir_type_of(type))) continue;
        fixed->with[i] = substitute_with(t, type, &names);
    }
}

/* A boolean or rune has a field order without operator <. A condition
 * such as Score: Ranked<V> can also determine V. Queue only a requested
 * form, leaving a missing implementation for the ordinary caller proof. */
static bool comparison_for_arguments(HirTyper *t, XrHirDefId owner, XrHirTypeId type, bool order) {
    const uint8_t flags = def_at(t, owner)->comparisons;
    if (!(flags & (order ? XR_HIR_DERIVES_LESS | XR_HIR_DERIVES_EQUAL : XR_HIR_DERIVES_EQUAL)) ||
        !own_parameters(t, owner) || !healthy(t)) return false;
    if (owner > t->comparison_parameters) infer_comparison_parameters(t);
    const uint32_t conditions = signature_of(t, owner)->comparison_conditions;
    const bool scalars = order && (flags & XR_HIR_DERIVES_LESS);
    if (!conditions && !scalars) return false;
    const XrXirTypeNode *row = xr_hir_pool_node(t->tree, type);
    if (!row || row->kind != XR_XIR_TYPE_NOMINAL || !row->nominal.argument_count ||
        row->nominal.argument_count > HIR_BINDER_LIMIT) return false;
    const XrXirTypeNode shape = *row;
    HirBinder fixed = {.count = shape.nominal.argument_count};
    if (conditions) {
        const HirBinder arguments = declaration_binder(t, owner, type);
        HirFieldBounds walk = {.next = conditions, .order = order};
        for (XrHirSyntaxId bound; (bound = next_field_bound(t, &walk)) != 0;)
            if (!match_field_interface(t, &walk, bound, &arguments, &fixed)) return true;
        rename_field_arguments(t, &fixed);
    }
    XrXirType parts[HIR_BINDER_LIMIT];
    bool changed = false;
    for (uint32_t i = 0; i < fixed.count; ++i) {
        const XrXirType parameter = (XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + i);
        const XrXirType argument = shape.nominal.arguments[i];
        parts[i] = fixed.with[i] ? xr_hir_type_of(fixed.with[i]) : parameter;
        if (scalars && (argument == XR_XIR_BOOL || argument == XR_XIR_RUNE) &&
            field_parameter_need(t, owner, i, true) == XR_HIR_COMPARE_ORDER)
            parts[i] = argument;
        changed |= parts[i] != parameter;
    }
    if (!changed) return false;
    const XrHirTypeId form = xr_hir_pool_add(t->tree, (XrXirTypeNode){.kind = XR_XIR_TYPE_NOMINAL,
        .nominal = {.declaration = shape.nominal.declaration, .arguments = parts, .argument_count = fixed.count}});
    for (uint32_t i = 0; i < t->field_comparison_count; ++i) {
        const HirFieldComparison *known = &t->field_comparisons[i];
        if (known->type == form && known->order == order) return true;
    }
    if (xr_hir_tree_reserve(t->tree, (void **)&t->field_comparisons, &t->field_comparison_capacity,
            t->field_comparison_count + 1, sizeof(*t->field_comparisons))) {
        t->field_comparisons[t->field_comparison_count++] = (HirFieldComparison){owner, form, order};
        t->bound_comparisons = true;
    }
    return true;
}

static HirForm field_comparison_form(HirTyper *t, HirFieldComparison shape, XrHirDefId function) {
    HirForm form = {.named = {shape.owner, function}, .name_count = 2};
    if (shape.type) {
        const XrXirTypeNode *row = xr_hir_pool_node(t->tree, shape.type);
        form.arguments = row->nominal.arguments;
        form.argument_count = row->nominal.argument_count;
    }
    return form;
}
