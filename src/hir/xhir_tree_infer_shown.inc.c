/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_shown.inc.c - Values of a failed equality assertion
 *
 * KEY CONCEPT:
 *   The assertion borrows the same members as an ordinary read. A row
 *   belongs only to the failure printer, never to conversions to string.
 */
static void bind_shown(HirTyper *t, XrHirTypeId type) {
    if (!healthy(t) || !type) return;
    const XrHirDefId d = xr_hir_pool_definition(t->tree, comparison_element(t, type));
    if (d && d <= t->definitions && (def_at(t, d)->kind == XR_HIR_DEF_ENUM ||
            (def_at(t, d)->comparisons & (XR_HIR_HAS_EQUAL | XR_HIR_DERIVES_EQUAL))))
        t->forms[d] |= HIR_FORM_BOUND;
}

static void binds_shown(HirTyper *t, const HirBinder *binder) {
    for (uint32_t i = 0; i < binder->count; ++i)
        bind_shown(t, binder->with[i]);
}

/* A user operator need not compare every public field. Follow the
 * value types independently, including arguments not bound by Equal. */
static void needs_shown(HirTyper *t, XrHirTypeId type, uint32_t depth) {
    if (!healthy(t) || !type) return;
    type = comparison_element(t, type);
    const XrXirTypeNode *known = xr_hir_pool_node(t->tree, type);
    if (!known || (known->kind != XR_XIR_TYPE_NOMINAL && known->kind != XR_XIR_TYPE_TUPLE)) return;
    HirCompared *compared = compared_type(t, type);
    if (!compared || compared->shown) return;
    compared->shown = true;
    if (depth >= HIR_CONSTANT_DEPTH) {
        fail(t, XR_COMPILE_RESOURCE_OVERFLOW);
        return;
    }
    const XrXirTypeNode row = *known;
    if (row.kind == XR_XIR_TYPE_TUPLE) {
        if (row.parameter_count < 2 || row.parameter_span > HIR_BINDER_LIMIT ||
            !tuple_shape(t, type, row.parameter_count)) return;
        for (uint32_t i = 0; i < row.parameter_count && healthy(t); ++i)
            needs_shown(t, xr_hir_type_id(row.parameters[i].type), depth + 1);
    } else {
        bind_shown(t, type);
        for (uint32_t i = 0; i < row.nominal.argument_count && healthy(t); ++i)
            needs_shown(t, xr_hir_type_id(row.nominal.arguments[i]), depth + 1);
    }
}

static void shows_unequal(HirTyper *t, XrHirTypeId type) {
    if (!library_function(t, XR_HIR_LIBRARY_UNEQUAL) || !type) return;
    const XrHirTypeId leaf = comparison_element(t, type);
    if (xr_xir_type_is_parameter(xr_hir_type_of(leaf)) ||
        xr_hir_pool_is(t->tree, leaf, XR_XIR_TYPE_TUPLE) || xr_hir_pool_definition(t->tree, leaf))
        t->shown_by = t->here.module + 1;
    needs_shown(t, type, 0);
}

/* Bind each value only for the call that reads it, including move-only fields. */
static void put_shown_member(HirTyper *t, HirForm *form, XrHirDefId field, uint32_t payload, bool comma) {
    put(t, form, "    out += \"");
    if (comma) put(t, form, ", ");
    if (field) {
        put(t, form, text_at(t, def_at(t, field)->name));
        put(t, form, ": ");
    }
    put(t, form, field ? "\" + N1(" : "\" + N0(");
    put_compared(t, form, "value", field, payload);
    put(t, form, ", ref left)\n");
}

/* Tuples of the same shape also share the function that displays them. */
static void write_shown_tuple(HirTyper *t, HirTupleComparison *row, XrHirDefId function) {
    row->shown = true;
    if (!row->shape) row->shape = tuple_comparison_shape(t, row->type);
    const XrHirTypeId type = row->shape;
    if (!type || !healthy(t)) return;
    const XrXirTypeNode tuple = *xr_hir_pool_node(t->tree, type);
    HirForm form = {.named = {function}, .name_count = 1,
        .host = naming_host(t, type, def_at(t, function)->module, 0) + 1};
    put(t, &form, "@by_type(N0, ");
    put_type(t, &form, type);
    put(t, &form, ")\nnosuspend fn describe");
    put_tuple_binders(t, &form, tuple.parameter_span, "");
    put(t, &form, "(value: ");
    put_type(t, &form, type);
    put_shown_body(t, &form);
    put(t, &form, "    var out = \"(\"\n");
    for (uint32_t i = 0; i < tuple.parameter_count && healthy(t); ++i)
        put_shown_member(t, &form, 0, i + 1, i != 0);
    put(t, &form, "    return out + \")\"\n}\n");
    close_form(t, &form);
}

static void put_shown_fields(HirTyper *t, HirForm *form, XrHirDefId owner, XrHirDefId variant) {
    const bool tag = variant && !next_field(t, variant, 0);
    put(t, form, tag ? "    return \"" : "    var out = \"");
    put(t, form, text_at(t, def_at(t, owner)->name));
    if (variant) {
        put(t, form, ".");
        put(t, form, text_at(t, def_at(t, variant)->name));
        if (tag) {
            put(t, form, "\"\n");
            return;
        }
    }
    put(t, form, "{\"\n");
    /* A class can compare an inherited field. Visit base declarations
     * first, and respect the visibility of the original declaration. */
    XrHirDefId chain[XR_HIR_LINK_LIMIT];
    uint32_t count = 0, payload = 0;
    for (XrHirDefId d = variant ? variant : owner; d && count < XR_HIR_LINK_LIMIT;) {
        chain[count++] = d;
        d = def_at(t, d)->kind == XR_HIR_DEF_CLASS ? base_of(t, d) : 0;
    }
    bool any = false, hidden = false;
    while (count && healthy(t)) {
        const XrHirDefId d = chain[--count];
        for (XrHirDefId f = next_field(t, d, 0); f && healthy(t); f = next_field(t, d, f)) {
            if (variant) ++payload;
            if (is_hidden(t, f)) {
                hidden = true;
                continue;
            }
            needs_shown(t, value_type(t, f), 0);
            put_shown_member(t, form, f, payload, any);
            any = true;
        }
    }
    put(t, form, "    return out + \"");
    if (hidden) put(t, form, any ? ", ..." : "...");
    put(t, form, "}\"\n");
}

static void write_shown_record(HirTyper *t, XrHirDefId owner, XrHirDefId function) {
    t->forms[owner] |= 1u << XR_HIR_LIBRARY_UNEQUAL;
    HirForm form = {.named = {owner, function}, .name_count = 2};
    put(t, &form, "@by_type(N1, N0");
    put_arguments(t, &form, owner);
    put(t, &form, ")\nnosuspend fn describe");
    put_parameters(t, &form, owner, 0);
    put(t, &form, "(value: N0");
    put_arguments(t, &form, owner);
    put_shown_body(t, &form);
    if (def_at(t, owner)->kind == XR_HIR_DEF_ENUM) {
        put(t, &form, "    match (value) {\n");
        bool any = false;
        for (XrHirDefId v = def_at(t, owner)->first; v && healthy(t); v = def_at(t, v)->next) {
            if (def_at(t, v)->kind != XR_HIR_DEF_VARIANT) continue;
            if (any) put(t, &form, ",\n");
            if (next_field(t, v, 0))
                put_variant_pattern(t, &form, v, "value");
            else {
                put(t, &form, "N0.");
                put(t, &form, text_at(t, def_at(t, v)->name));
                put(t, &form, " => {\n");
            }
            put_shown_fields(t, &form, owner, v);
            put(t, &form, "    }");
            any = true;
        }
        put(t, &form, "\n    }\n");
    } else
        put_shown_fields(t, &form, owner, 0);
    put(t, &form, "}\n");
    close_form(t, &form);
}

/* A checked module does not say whether its generic functions show values. */
static void write_shown(HirTyper *t) {
    for (uint32_t m = 0; !t->shown_by && m < t->modules; ++m)
        if (t->tree->input.modules[m].outline) t->shown_by = m + 1;
    if (t->shown_by && healthy(t)) {
        /* The dependency belongs to the assertion. The last module read may
         * itself be a dependency of the printer, such as prelude/text.xr. */
        t->here = (HirPlace){.module = t->shown_by - 1};
        for (uint32_t i = 1; i <= t->tree->pool.count && i <= t->compared_count && healthy(t); ++i)
            if (t->compared[i].request && !t->compared[i].shown)
                needs_shown(t, XR_XIR_CONSTRUCTED_TYPE_BASE + i, 0);
    }
    const uint32_t written = 1u << XR_HIR_LIBRARY_UNEQUAL;
    XrHirDefId function = 0;
    for (uint32_t i = 0; i < t->enum_text_count && healthy(t); ++i) {
        const XrHirDefId d = t->enum_text[i];
        const bool both = t->shown_by && (t->forms[d] & (HIR_FORM_BOUND | written)) == HIR_FORM_BOUND;
        if (both) {
            if (!function) function = library_file(t, "prelude/unequal.xr", "shown");
            if (!healthy(t)) return;
            if (function) t->forms[d] |= written;
        }
        write_names(t, d, t->tree->library[XR_HIR_LIBRARY_TEXT], true, both ? function : 0);
    }
    t->enum_text_count = 0;
    if (!t->shown_by || !healthy(t)) return;
    for (XrHirDefId d = 1; d <= t->definitions && healthy(t); ++d) {
        if (!is_nominal_kind(def_at(t, d)->kind)) continue;
        if ((t->forms[d] & (HIR_FORM_BOUND | written)) != HIR_FORM_BOUND) continue;
        if (!function) function = library_file(t, "prelude/unequal.xr", "shown");
        if (function && healthy(t)) write_shown_record(t, d, function);
    }
    for (uint32_t i = 0; i < t->comparison_count && healthy(t); ++i) {
        if (t->comparisons[i].shown) continue;
        if (!function) function = library_file(t, "prelude/unequal.xr", "shown");
        if (function && healthy(t)) write_shown_tuple(t, &t->comparisons[i], function);
    }
}
