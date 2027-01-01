/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_tree_facts_language.inc.c - Names that the language has and no text declares
 */

static const struct FactFunction {
    const char *name, *signature;
} fact_functions[] = {
    {"assert", "(cond: bool, msg?: string) -> ()"},
    {"expect", "(cond: bool, msg?: string) throws(TestFailure) -> ()"},
    {"expectEqual", "<T>(a: T, b: T, msg?: string) throws(TestFailure) -> ()"},
    {"expectThrows", "(action: fn(), msg?: string) throws(TestFailure) -> ()"},
    {"print", "(...values) -> ()"},
    {"len", "(value) -> i64"},
    {"typeName", "(value) -> string"},
    {"produce", "<T>(capacity: i64, source: Iterator<T>) -> Receiver<T>"},
    {"merge", "<T>(sources: Array<Receiver<T>>) -> Receiver<T>"},
};
/* Those that a native declaration describes have their row from that. */
static const struct FactWord {
    const char *name, *is;
    uint32_t arity;
} fact_words[] = {
#define XR_BUILTIN_PRELUDE_TYPE(name, arity) {name, "type", arity},
#define XR_BUILTIN_TYPE(name, arity) {name, "type", arity},
#define XR_BUILTIN_IFACE(name, arity) {name, "interface", arity},
#define XR_BUILTIN_PREDICATE(name, arity, identity) {name, "interface", arity},
#define XR_BUILTIN_NAMESPACE_TYPE(owner, name, arity) {owner "." name, "type", arity},
#include "../../stdlib/prelude/builtin_symbols.def"
    {"Channel", "type", 1}, {"MutSlice", "type", 1}, {"Never", "type", 0}, {"Sendable", "interface", 0},
    {"JSON", "namespace", 0}, {"JSON.PathError", "type", 0},
};
/* What the editor shows of the definition. */
static const char *facts_language_text(SourceFacts *f, XrHirDefId definition) {
    const XrHirDefinition *row = facts_def(f, definition), *owner = facts_def(f, row->parent);
    const char *name = facts_text(f, row->name);
    for (size_t i = 0; row->kind == XR_HIR_DEF_BUILTIN_FUNCTION && i < XR_COUNTOF(fact_functions); ++i)
        if (!strcmp(fact_functions[i].name, name)) return fact_functions[i].signature;
    char full[64], shown[96];
    snprintf(full, sizeof(full), "%s%s%s", row->parent ? facts_text(f, owner->name) : "", row->parent ? "." : "", name);
    for (size_t i = 0; i < XR_COUNTOF(fact_words); ++i) {
        const struct FactWord *word = &fact_words[i];
        if (strcmp(word->name, full)) continue;
        snprintf(shown, sizeof(shown), "%s %s%s", word->is, full,
            word->arity > 1 ? "<T, E>" : word->arity ? "<T>" : "");
        return facts_copy_text(f, shown);
    }
    return NULL;
}
static bool facts_is_language(const XrHirDefinition *row) {
    return row->module == UINT32_MAX && row->kind >= XR_HIR_DEF_BUILTIN_FUNCTION && row->kind <= XR_HIR_DEF_BUILTIN_NAMESPACE;
}
static uint32_t facts_extra_module(SourceFacts *f, XrXirSourceQueryModule wanted);
static void facts_fill_language(SourceFacts *f, uint32_t id, XrHirDefId definition) {
    const XrHirDefinition *d = facts_def(f, definition);
    XrXirTreeFactsDeclaration row = {.id = id, .name = facts_text(f, d->name), .exported = true,
        .parent = facts_declaration(f, d->parent)};
    const XrCoreIntrinsicDesc *known = d->kind == XR_HIR_DEF_BUILTIN_FUNCTION ?
        xr_core_intrinsic_by_source_name(row.name, facts_text_length(f, d->name)) : NULL;
    row.kind = d->kind == XR_HIR_DEF_BUILTIN_FUNCTION ? XR_XIR_SOURCE_INTRINSIC :
        d->kind == XR_HIR_DEF_BUILTIN_NAMESPACE ? XR_XIR_SOURCE_MODULE : XR_XIR_SOURCE_TYPE;
    row.signature = facts_language_text(f, definition);
    row.native_identity = known ? known->id : definition;
    row.range.module = facts_extra_module(f, (XrXirSourceQueryModule){.identity = "xray-core:prelude"});
    if (known) row.parameter_names = xr_core_intrinsic_parameter_names(known->id, &row.parameter_count);
    row.parameters = facts_take(f, row.parameter_count, sizeof(XrXirSourceType));
    row.parameter_modes = facts_take(f, row.parameter_count, sizeof(uint32_t));
    if (!facts_ok(f)) return;
    *FACT_AT(f, declarations, XrXirTreeFactsDeclaration, id) = row;
    *FACT_AT(f, syntax, XrXirSourceDeclarationSyntax, id) =
        (XrXirSourceDeclarationSyntax){.role = XR_XIR_SOURCE_SYNTAX_NONE};
}
