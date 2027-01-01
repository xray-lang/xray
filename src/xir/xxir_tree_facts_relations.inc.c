/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_tree_facts_relations.inc.c - Which declarations stand for the same promise
 *
 * KEY CONCEPT:
 *   A type gives what the types above it ask for, and a method of it can be the
 *   method that one of them names. An editor follows these pairs both ways.
 */
static void facts_relate(SourceFacts *f, XrHirDefId from, XrHirDefId to) {
    const uint32_t lower = facts_declaration(f, from), upper = facts_declaration(f, to);
    XrXirSourceRelation *row = lower && upper && lower != upper ? facts_row(f, &f->relations, sizeof(*row)) : NULL;
    if (row) *row = (XrXirSourceRelation){lower, upper};
}
static XrHirDefId facts_written_target(const SourceFacts *f, XrHirSyntaxId syntax) {
    return syntax ? facts_subject(f, f->view->types[syntax - 1].target) : 0;
}
static XrHirDefId facts_base(const SourceFacts *f, XrHirDefId type) {
    return facts_written_target(f, facts_signature(f, type)->base);
}
/* The member that a type has under this name, or the nearest class above it. */
static XrHirDefId facts_find_member(const SourceFacts *f, XrHirDefId type, XrHirTextId name) {
    for (uint32_t step = 0; type && step < 64; ++step, type = facts_base(f, type))
        for (XrHirDefId d = facts_def(f, type)->first; d; d = facts_def(f, d)->next)
            if (facts_def(f, d)->name == name && facts_def(f, d)->kind != XR_HIR_DEF_TYPE_PARAMETER) return d;
    return 0;
}
/* Every member that the interface names, and what the type has for it. */
static void facts_relate_members(SourceFacts *f, XrHirDefId type, XrHirDefId interface, uint32_t depth) {
    for (XrHirDefId d = facts_def(f, interface)->first; d && facts_ok(f); d = facts_def(f, d)->next)
        if (facts_def(f, d)->kind == XR_HIR_DEF_METHOD)
            facts_relate(f, facts_find_member(f, type, facts_def(f, d)->name), d);
    const XrHirSyntaxId list = facts_signature(f, interface)->interfaces;
    for (uint32_t i = 0; list && depth < 64 && i < f->view->types[list - 1].count; ++i)
        facts_relate_members(f, type, facts_written_target(f, f->view->links[f->view->types[list - 1].first + i]), depth + 1);
}
static void facts_relate_type(SourceFacts *f, XrHirDefId type) {
    const XrHirDefId base = facts_base(f, type);
    const XrHirSyntaxId list = facts_signature(f, type)->interfaces;
    facts_relate(f, type, base);
    for (XrHirDefId d = base ? facts_def(f, type)->first : 0; d; d = facts_def(f, d)->next)
        if (facts_def(f, d)->kind == XR_HIR_DEF_METHOD) facts_relate(f, d, facts_find_member(f, base, facts_def(f, d)->name));
    for (uint32_t i = 0; list && i < f->view->types[list - 1].count; ++i) {
        const XrHirDefId interface = facts_written_target(f, f->view->links[f->view->types[list - 1].first + i]);
        if (facts_def(f, interface)->kind != XR_HIR_DEF_INTERFACE) continue;
        facts_relate(f, type, interface);
        facts_relate_members(f, type, interface, 0);
    }
}
static void facts_relations(SourceFacts *f) {
    for (XrHirDefId d = 1; d <= f->view->definition_count && facts_ok(f); ++d) {
        const uint32_t kind = facts_def(f, d)->kind;
        if (kind >= XR_HIR_DEF_CLASS && kind <= XR_HIR_DEF_INTERFACE && facts_has_text(f, facts_def(f, d)->module))
            facts_relate_type(f, d);
    }
}
