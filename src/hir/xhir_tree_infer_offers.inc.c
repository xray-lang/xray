/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_offers.inc.c - The members that an unfinished name can become
 *
 * KEY CONCEPT:
 *   What stands before the dot decides them: a type has static members, and a
 *   value has those of its type that the code around it may use.
 */
static void offer_member(HirTyper *t, XrHirTextId name, XrHirDefId definition, bool aspect) {
    xr_hir_tree_offer(t->tree, (XrHirOffer){.name = name, .definition = definition, .aspect = aspect,
        .place = XR_HIR_OFFER_MEMBER});
}

static void offer_text(HirTyper *t, const char *name, XrHirDefId definition, bool aspect) {
    if (xr_hir_tree_is_like(t->tree, name))
        offer_member(t, xr_hir_tree_intern(t->tree, name, strlen(name)), definition, aspect);
}

/* Only its own type uses a private member, and a protected one is also for the
 * classes that extend it. */
static bool is_open_here(HirTyper *t, XrHirDefId member) {
    const uint32_t hidden = def_at(t, member)->flags & (XR_HIR_DEF_PRIVATE | XR_HIR_DEF_PROTECTED);
    const XrHirDefId owner = def_at(t, member)->parent;
    XrHirDefId around = t->here.owner;
    while (around && !is_nominal_kind(def_at(t, around)->kind))
        around = def_at(t, around)->parent;
    for (uint32_t step = 0; hidden & XR_HIR_DEF_PROTECTED && around && around != owner && step < XR_HIR_LINK_LIMIT; ++step)
        around = base_of(t, around);
    return !hidden || around == owner;
}

static void offer_declared(HirTyper *t, XrHirDefId owner, bool of_type) {
    for (XrHirDefId at = def_at(t, owner)->first; at; at = def_at(t, at)->next) {
        const XrHirDefinition *row = def_at(t, at);
        const bool belongs = row->kind == XR_HIR_DEF_VARIANT || row->flags & XR_HIR_DEF_STATIC;
        const bool named = row->kind == XR_HIR_DEF_VARIANT || row->kind == XR_HIR_DEF_FIELD ||
            (row->kind == XR_HIR_DEF_METHOD && !row->operator_code && !(row->flags & XR_HIR_DEF_TYPE_INIT));
        if (named && belongs == of_type && is_open_here(t, at))
            offer_member(t, row->name, at, false);
    }
}

static void offer_inherited(HirTyper *t, XrHirDefId owner) {
    for (uint32_t step = 0; owner && step < XR_HIR_LINK_LIMIT; ++step, owner = base_of(t, owner))
        offer_declared(t, owner, false);
}

static void offer_required(HirTyper *t, XrHirDefId interface, uint32_t depth) {
    const XrHirSyntaxId parents = interface ? signature_of(t, interface)->interfaces : 0;
    offer_declared(t, interface, false);
    for (uint32_t i = 0; depth < HIR_BINDER_LIMIT && i < listed_types(t, parents); ++i)
        offer_required(t, interface_of(t, listed_type(t, parents, i)), depth + 1);
}

static void offer_native(HirTyper *t, const XrNativeTypeDeclaration *native, bool of_type) {
    const bool library = t->tree->input.modules[t->here.module].library != NULL;
    for (uint32_t i = 0; native && i < native->member_count; ++i) {
        const XrNativeMemberDeclaration *member = &native->members[i];
        if (member->is_static == of_type && (member->is_public || library) && xr_hir_tree_is_like(t->tree, member->name))
            xr_hir_tree_offer(t->tree, (XrHirOffer){.name = xr_hir_tree_intern(t->tree, member->name, strlen(member->name)),
                .native_type = native->id, .native = member->id, .place = XR_HIR_OFFER_MEMBER});
    }
}

/* What is built in and has no row of its own. */
static void offer_listed(HirTyper *t, const char *const *listed, size_t count) {
    for (size_t i = 0; i < count; ++i)
        offer_text(t, listed[i], 0, false);
}

static void offer_json(HirTyper *t);

static void offer_builtin_type(HirTyper *t, XrHirDefId builtin) {
    static const char *const null[] = {"null"}, *const spawn[] = {"spawn"};
    const XrHirTextId name = def_at(t, builtin)->name;
    if (names(t, name, "JSON"))
        offer_json(t);
    else if (names(t, name, "Ptr") || names(t, name, "MutPtr"))
        offer_listed(t, null, 1);
    else if (names(t, name, "Thread"))
        offer_listed(t, spawn, 1);
    offer_native(t, xr_native_declaration_by_name(text_at(t, name)), true);
}

static void offer_of_value(HirTyper *t, XrHirTypeId object) {
    static const char *const pointer[] = {"deref", "offset", "copyFromNonOverlapping"};
    const XrHirDefId owner = xr_hir_pool_definition(t->tree, object);
    if (owner) {
        const XrHirTextId errors = xr_hir_tree_intern(t->tree, "errors", strlen("errors"));
        const XrHirDefId listed = listed_failures(t, owner, errors);
        if (listed)
            offer_member(t, errors, listed, false);
        offer_inherited(t, owner);
        if (def_at(t, owner)->kind == XR_HIR_DEF_ENUM) {
            offer_text(t, "name", owner, true);
            offer_text(t, "ordinal", owner, true);
            offer_text(t, "toString", owner, true);
        }
    } else if (object && xr_xir_type_is_parameter(xr_hir_type_of(object))) {
        HirBounds walk = {object, t->here.owner, 0};
        for (XrHirSyntaxId list; (list = next_bounds(t, &walk)) != 0;)
            for (uint32_t c = 0; c < listed_types(t, list); ++c)
                offer_required(t, interface_of(t, listed_type(t, list, c)), 0);
    } else if (xr_hir_pool_is(t->tree, object, XR_XIR_TYPE_PTR) || xr_hir_pool_is(t->tree, object, XR_XIR_TYPE_MUT_PTR)) {
        offer_listed(t, pointer, 3);
    } else {
        offer_native(t, native_of(t, object), false);
    }
}

/* The type of the program that an expression names. */
static XrHirDefId named_declaration(HirTyper *t, XrHirId node) {
    const XrHirNode *row = node_at(t, node);
    if (row->kind == XR_HIR_NODE_SPECIALIZE)
        row = node_at(t, child_of(t, node, 0));
    const XrHirDefId named = row->kind == XR_HIR_NODE_REFERENCE ? subject_of(t, row->data) :
        row->kind == XR_HIR_NODE_TYPE_NAME && row->data ? subject_of(t, syntax_at(t, row->data)->target) : 0;
    return is_nominal_kind(def_at(t, named)->kind) ? named : 0;
}

static bool is_wanted(const HirTyper *t, const XrHirMemberName *member) {
    return t->tree->wanted && member && member->name == t->tree->wanted;
}

/* FIELD is `object.name`, and OBJECT the type of what stands before the dot. */
static void list_members(HirTyper *t, XrHirId field, XrHirTypeId object) {
    const XrHirId before = child_of(t, field, 0);
    const XrHirDefId builtin = named_builtin(t, before), declared = named_declaration(t, before);
    if (builtin)
        offer_builtin_type(t, builtin);
    else if (declared)
        offer_declared(t, declared, true);
    else
        offer_of_value(t, object);
}

static void offer_members(HirTyper *t, XrHirId field, XrHirTypeId object) {
    if (is_wanted(t, member_row(t, field)))
        list_members(t, field, object);
}

/* Nothing has this member. Looks for the one that it stands for. */
static void spell_member(HirTyper *t, XrHirId field, XrHirTypeId object) {
    const XrHirMemberName *row = member_row(t, field);
    if (node_at(t, field)->kind != XR_HIR_NODE_FIELD || !row || row->target || row->native || !row->line)
        return;
    const XrHirMemberName member = *row;
    if (!xr_hir_tree_spell(t->tree, member.name))
        return;
    list_members(t, field, object);
    xr_hir_tree_spelled(t->tree, t->here.module, member.line, member.column);
}
