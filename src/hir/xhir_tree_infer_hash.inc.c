/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Licensed under the MIT License
 *
 * xhir_tree_infer_hash.inc.c - Hashable methods and their generic callers
 *
 * KEY CONCEPT:
 *   Only the method has access to private fields. A generic caller invokes the
 *   same method as a direct caller, through a plain type selection function.
 */

static void put_hash_fields(HirTyper *t, HirForm *form, XrHirDefId owner, bool variant) {
    uint32_t payload = 0;
    for (XrHirDefId f = next_field(t, owner, 0); f && healthy(t); f = next_field(t, owner, f)) {
        needs_hash(t, value_type(t, f), 0);
        put(t, form, "    h = N2(h, N1(");
        put_compared(t, form, "a", f, variant ? ++payload : 0);
        put(t, form, "))\n");
    }
}

static void put_enum_hash(HirTyper *t, HirForm *form, XrHirDefId owner) {
    put(t, form, "    var h = N1(a.ordinal)\n");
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
        put_hash_fields(t, form, v, true);
        put(t, form, "    }");
    }
    if (started) put(t, form, empty ? ", _ => {}\n    }\n" : "\n    }\n");
}

static void put_hash_header(HirTyper *t, HirForm *form, XrHirDefId owner) {
    put_comparison_parameters(t, form, owner, (HirRelation){.equality = true, .hash = true});
    put(t, form, "(a: N0");
    put_arguments(t, form, owner);
    put(t, form, ") -> i64 {\n");
}

static void write_hash(HirTyper *t, XrHirDefId owner) {
    t->here = (HirPlace){.module = def_at(t, owner)->module};
    const bool derived = (def_at(t, owner)->comparisons & XR_HIR_DERIVES_HASH) != 0;
    const bool ordinal = def_at(t, owner)->kind == XR_HIR_DEF_ENUM && !(t->forms[owner] & HIR_ENUM_PAYLOAD);
    if (!derived && !ordinal) {
        const XrHirDefId method = written_hash(t, owner);
        if (!method || !(def_at(t, owner)->comparisons & (XR_HIR_HAS_EQUAL | XR_HIR_DERIVES_EQUAL)) ||
            parameters_of(t, method).count || own_parameters(t, method) ||
            result_of(t, method) != scalar(XR_XIR_I64) || error_of(t, method) != scalar(XR_XIR_NEVER)) return;
    }
    const XrHirDefId selector = library_function(t, XR_HIR_LIBRARY_HASH);
    if (!selector) return;
    HirForm form = {.named = {owner, selector}, .name_count = 2};
    if (derived) {
        const XrHirDefId append = library_file(t, "prelude/hash.xr", "appendHash");
        if (!append) return;
        form.named[form.name_count++] = append;
        form.read = "hash";
        put(t, &form, "fn hash");
        put_hash_header(t, &form, owner);
        if (def_at(t, owner)->kind == XR_HIR_DEF_ENUM)
            put_enum_hash(t, &form, owner);
        else {
            put(t, &form, "    var h = 0\n");
            put_hash_fields(t, &form, owner, false);
        }
        put(t, &form, "    return h\n}\n");
    }
    put(t, &form, "@by_type(N1, N0");
    put_arguments(t, &form, owner);
    put(t, &form, ")\nfn selectedHash");
    put_hash_header(t, &form, owner);
    put(t, &form, !derived && ordinal ? "    return N1(a.ordinal)\n}\n" : "    return a.hash()\n}\n");
    const XrHirDefId reader = close_form(t, &form);
    if (reader) {
        def_at(t, reader)->flags |= XR_HIR_DEF_HASH_FIELDS | XR_HIR_DEF_NO_SUSPEND;
        HIR_ROWS(SIGNATURES, XrHirSignature)[def_at(t, owner)->signature - 1].hash = reader;
    }
}

static void write_hashes(HirTyper *t) {
    if (!t->uses_hash) return;
    while (t->hash_written < t->hash_count && healthy(t))
        write_hash(t, t->hashes[t->hash_written++]);
}
