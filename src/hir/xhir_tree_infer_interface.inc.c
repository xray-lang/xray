/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_interface.inc.c - What an interface lets a value do
 *
 * KEY CONCEPT:
 *   A value whose type is a type parameter has the members its constraints
 *   ask for and no others. An array of objects that share nothing but an
 *   interface holds that interface, which stands for one of those classes.
 */

/* The interface a bound names. */
static XrHirDefId interface_of(HirTyper *t, XrHirSyntaxId syntax) {
    XrHirDefId named = syntax ? subject_of(t, syntax_at(t, syntax)->target) : 0;
    return def_at(t, named)->kind == XR_HIR_DEF_INTERFACE ? named : 0;
}

/* Reads one entry of a list of types; zero when there is none. */
static XrHirSyntaxId listed_type(HirTyper *t, XrHirSyntaxId list, uint32_t at) {
    return list && at < syntax_at(t, list)->count ? HIR_ROWS(LINKS, uint32_t)[syntax_at(t, list)->first + at] : 0;
}

static uint32_t listed_types(HirTyper *t, XrHirSyntaxId list) {
    return list ? syntax_at(t, list)->count : 0;
}

/* A method an interface asks for, itself or through one it extends. */
static XrHirDefId required_member(HirTyper *t, XrHirDefId interface, XrHirTextId name, uint32_t depth) {
    XrHirDefId found = interface ? xr_hir_tree_name_find(t->tree, interface, name) : 0;
    XrHirSyntaxId parents = interface ? signature_of(t, interface)->interfaces : 0;
    for (uint32_t i = 0; !found && depth < HIR_BINDER_LIMIT && i < listed_types(t, parents); ++i)
        found = required_member(t, interface_of(t, listed_type(t, parents, i)), name, depth + 1);
    return found;
}

/* The bound that gives `name`. An interface it extends must need no types of
 * its own, for those are not worked out here. */
static XrHirDefId bound_member(HirTyper *t, XrHirSyntaxId bound, XrHirTextId name, HirBinder *binder) {
    XrHirDefId interface = interface_of(t, bound), found = required_member(t, interface, name, 0);
    XrHirDefId owner = def_at(t, found)->parent;
    XrHirTypeId arguments[HIR_BINDER_LIMIT];
    if (!found || (owner != interface && own_parameters(t, owner)))
        return 0;
    *binder = binder_for(t, found);
    uint32_t count = owner == interface ? type_arguments(t, bound, arguments) : 0, first = outer_parameters(t, owner);
    if (count != own_parameters(t, owner))
        return 0;
    for (uint32_t i = 0; i < count && first + i < binder->count; ++i)
        binder->with[first + i] = arguments[i];
    return found;
}

/* The bounds of a type parameter, list by list. They stand on the parameter or
 * on a method that asks for more. */
typedef struct HirBounds {
    XrHirTypeId type;
    XrHirDefId owner;
    uint32_t at;
} HirBounds;

static XrHirSyntaxId next_bounds(HirTyper *t, HirBounds *walk) {
    for (; walk->owner; walk->owner = def_at(t, walk->owner)->parent, walk->at = 0) {
        const XrHirSyntaxId conditions = signature_of(t, walk->owner)->conditions;
        const uint32_t asked = listed_types(t, conditions), own = own_parameters(t, walk->owner);
        while (walk->at < asked + own) {
            const uint32_t i = walk->at++;
            const XrHirSyntaxId row = i < asked ? listed_type(t, conditions, i) : 0;
            const XrHirDefId parameter = i < asked ? row ? syntax_at(t, row)->target : 0 :
                signature_of(t, walk->owner)->first_type_parameter + i - asked;
            const XrHirSyntaxId bounds = i < asked ? row : def_at(t, parameter)->type;
            if (bounds && parameter_type(t, parameter) == walk->type)
                return bounds;
        }
    }
    return 0;
}

/* The member `name` that the constraints of a type parameter ask for. */
static XrHirDefId constrained_member(HirTyper *t, XrHirTypeId type, XrHirTextId name, HirBinder *binder) {
    HirBounds walk = {type, t->here.owner, 0};
    XrHirDefId found = 0;
    for (XrHirSyntaxId list; !found && (list = next_bounds(t, &walk)) != 0;)
        for (uint32_t c = 0; !found && c < listed_types(t, list); ++c)
            found = bound_member(t, listed_type(t, list, c), name, binder);
    return found;
}

/* Check the bound's identity so a parameter name cannot supply a predicate. */
static bool has_builtin_bound(HirTyper *t, XrHirTypeId type, const char *name) {
    HirBounds walk = {type, t->here.owner, 0};
    if (!xr_xir_type_is_parameter(xr_hir_type_of(type)))
        return false;
    for (XrHirSyntaxId list; (list = next_bounds(t, &walk)) != 0;)
        for (uint32_t c = 0; c < listed_types(t, list); ++c) {
            const XrHirSyntaxId bound = listed_type(t, list, c);
            const XrHirDefId target = bound ? syntax_at(t, bound)->target : 0;
            if (target && def_at(t, target)->module == UINT32_MAX && names(t, def_at(t, target)->name, name))
                return true;
        }
    return false;
}
static bool is_integer_parameter(HirTyper *t, XrHirTypeId type) {
    return has_builtin_bound(t, type, "Integer");
}

static bool implements(HirTyper *t, XrHirDefId owner, XrHirDefId interface) {
    XrHirSyntaxId list = signature_of(t, owner)->interfaces;
    for (uint32_t i = 0; i < listed_types(t, list); ++i)
        if (interface_of(t, listed_type(t, list, i)) == interface)
            return true;
    return false;
}

/* Whether a class may stand in a place that holds an interface. */
static bool is_implemented(HirTyper *t, XrHirTypeId actual, XrHirTypeId wanted) {
    XrHirDefId interface = xr_hir_pool_definition(t->tree, wanted);
    return def_at(t, interface)->kind == XR_HIR_DEF_INTERFACE &&
        implements(t, xr_hir_pool_definition(t->tree, actual), interface);
}

/* The one interface that all these classes implement, or zero. */
static XrHirTypeId shared_interface(HirTyper *t, XrHirId node) {
    XrHirDefId first = xr_hir_pool_definition(t->tree, node_at(t, child_of(t, node, 0))->type), only = 0;
    XrHirSyntaxId list = signature_of(t, first)->interfaces;
    for (uint32_t i = 0; i < listed_types(t, list); ++i) {
        XrHirDefId interface = interface_of(t, listed_type(t, list, i));
        bool shared = interface && !own_parameters(t, interface);
        for (uint32_t e = 0; shared && e < node_at(t, node)->count; ++e) {
            XrHirDefId owner = xr_hir_pool_definition(t->tree, node_at(t, child_of(t, node, e))->type);
            shared = def_at(t, owner)->kind == XR_HIR_DEF_CLASS && implements(t, owner, interface);
        }
        if (shared && only)
            return 0;
        only = shared ? interface : only;
    }
    return only ? xr_hir_pool_nominal(t->tree, only, XR_XIR_NOMINAL_ENUM, NULL, 0) : 0;
}
