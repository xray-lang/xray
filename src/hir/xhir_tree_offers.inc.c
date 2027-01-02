/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_offers.inc.c - What an unfinished name can become
 *
 * KEY CONCEPT:
 *   The lookup of a name knows where the name stands. When it is asked for the
 *   name in question, it lists all that it would have found there.
 */

/* A place for a type takes the types, and what can have one of them in it. */
static void offer_one(HirBuilder *b, XrHirTextId name, XrHirDefId definition, bool type, XrHirOfferPlace place) {
    const uint32_t kind = def_at(b, subject_of(b, definition))->kind;
    const bool holds = kind == XR_HIR_DEF_MODULE || kind == XR_HIR_DEF_BUILTIN_NAMESPACE || kind == XR_HIR_DEF_IMPORT;
    const bool fits = type ? names_type(kind) || holds :
        kind != XR_HIR_DEF_TYPE_PARAMETER && kind != XR_HIR_DEF_INTERFACE && kind != XR_HIR_DEF_RECEIVER;
    /* An import that finds nothing has a misspelled name itself. */
    if (definition && fits && !(b->tree->misspelled && kind == XR_HIR_DEF_IMPORT))
        xr_hir_tree_offer(b->tree, (XrHirOffer){.name = name, .definition = definition, .place = (uint8_t)place});
}

static void offer_declared(HirBuilder *b, XrHirDefId owner, uint32_t asked, bool type, XrHirOfferPlace place) {
    for (XrHirDefId at = def_at(b, owner)->first; at; at = def_at(b, at)->next) {
        const XrHirDefinition *row = def_at(b, at);
        if ((row->flags & asked) == asked && row->kind != XR_HIR_DEF_CONSTRUCTOR &&
            (place == XR_HIR_OFFER_MEMBER || (!(row->flags & XR_HIR_DEF_FORWARD) && row->kind != XR_HIR_DEF_NATIVE)))
            offer_one(b, row->name, at, type, place);
    }
}

/* Names that the language keeps for itself and that no program can use yet. */
static bool is_reserved(const char *name) {
    static const char *const reserved[] = {"Callable", "Closeable", "CoroLocal", "EnumPayloadField", "EnumPayloads",
        "EnumVariant", "EnumVariants", "Indexable", "Iterable", "Lengthable", "Never"};
    for (size_t i = 0; i < AMBIENT_COUNT(reserved); ++i)
        if (!strcmp(name, reserved[i]))
            return true;
    return false;
}

/* These are only there when the program has the module that declares them. */
static bool is_absent(HirBuilder *b, const char *name, XrHirDefId found) {
    static const char *const declared[] = {
#define XR_BUILTIN_PRELUDE_DECLARATION(name, module) name,
#include "../../stdlib/prelude/builtin_symbols.def"
    };
    for (size_t i = 0; i < AMBIENT_COUNT(declared); ++i)
        if (!strcmp(name, declared[i]))
            return def_at(b, found)->kind == XR_HIR_DEF_BUILTIN_TYPE;
    return false;
}

static void offer_ambient(HirBuilder *b, const char *name, bool type) {
    if (!xr_hir_tree_is_like(b->tree, name))
        return;
    const XrHirTextId text = text_of(b, name);
    const XrHirDefId found = is_reserved(name) ? 0 : find_ambient(b, text, type);
    if (!is_absent(b, name, found))
        offer_one(b, text, found, type, XR_HIR_OFFER_LANGUAGE);
}

/* Names of the library that the tree learns when somebody uses them. */
static const char *const library_names[] = {
#define XR_BUILTIN_ENUM(name, arity, variants) name,
#include "../../stdlib/prelude/builtin_symbols.def"
    "Regex", "RegexError", "TaskFailure", "TaskFailures"
};

/* `this`, and `super` in a class that extends another one. */
static void offer_receiver(HirBuilder *b) {
    if (!b->receiver)
        return;
    xr_hir_tree_offer(b->tree, (XrHirOffer){.name = text_of(b, "this"), .definition = b->receiver});
    if (b->base)
        xr_hir_tree_offer(b->tree, (XrHirOffer){.name = text_of(b, "super"), .definition = b->base});
}

static void offer_names(HirBuilder *b, bool type) {
    for (uint32_t i = b->shadow_count; i; --i)
        offer_one(b, b->shadows[i - 1].name, b->shadows[i - 1].definition, type, XR_HIR_OFFER_LOCAL);
    if (!type)
        offer_receiver(b);
    offer_declared(b, b->module_def, 0, type, XR_HIR_OFFER_MODULE);
    for (size_t i = 0; i < xr_core_intrinsic_count() && !type; ++i)
        offer_ambient(b, xr_core_intrinsic_at(i)->source_name, type);
    for (size_t i = 0; i < AMBIENT_COUNT(ambient_names) && healthy(b); ++i)
        if (!ambient_names[i].owner && (type || !ambient_names[i].constraint))
            offer_ambient(b, ambient_names[i].name, type);
    for (size_t i = 0; i < AMBIENT_COUNT(library_names) && healthy(b); ++i)
        offer_ambient(b, library_names[i], type);
}

static void offer_exports(HirBuilder *b, XrHirDefId module, bool type) {
    offer_declared(b, module, XR_HIR_DEF_EXPORTED, type, XR_HIR_OFFER_MEMBER);
}

/* The types of a namespace of the language. Its functions are known later. */
static void offer_space(HirBuilder *b, XrHirDefId space) {
    for (size_t i = 0; i < AMBIENT_COUNT(ambient_names) && healthy(b); ++i) {
        if (!xr_hir_tree_is_like(b->tree, ambient_names[i].name))
            continue;
        const XrHirTextId name = text_of(b, ambient_names[i].name);
        if (ambient_names[i].owner && text_of(b, ambient_names[i].owner) == def_at(b, space)->name)
            offer_one(b, name, find_in_space(b, space, name), true, XR_HIR_OFFER_MEMBER);
    }
}

/* The fields that the other names do not give yet. */
static void offer_fields(HirBuilder *b, XrHirDefId owner, uint32_t first, int count) {
    for (XrHirDefId at = def_at(b, owner)->first; at; at = def_at(b, at)->next) {
        const XrHirMemberName *given = (const XrHirMemberName *)b->tree->tables[XR_HIR_TABLE_MEMBERS].rows + first - 1;
        const XrHirDefinition *row = def_at(b, at);
        bool missing = row->kind == XR_HIR_DEF_FIELD && !(row->flags & XR_HIR_DEF_STATIC);
        for (int i = 0; i < count && missing; ++i)
            missing = given[i].name != row->name;
        if (missing)
            offer_one(b, row->name, at, false, XR_HIR_OFFER_MEMBER);
    }
}

/* Looks for the name that an unknown one stands for: in OWNER when that is
 * written before it, and else in the scope. */
static void spell(HirBuilder *b, XrHirDefId owner, XrHirTextId name, bool type, XrHirSpan at) {
    const uint32_t kind = def_at(b, owner)->kind;
    if ((owner && kind != XR_HIR_DEF_MODULE && kind != XR_HIR_DEF_BUILTIN_NAMESPACE) || !xr_hir_tree_spell(b->tree, name))
        return;
    if (!owner)
        offer_names(b, type);
    else if (kind == XR_HIR_DEF_MODULE)
        offer_exports(b, owner, type);
    else
        offer_space(b, owner);
    xr_hir_tree_spelled(b->tree, b->module, at.line, at.column);
}
