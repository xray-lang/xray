/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_calls.inc.c - What a call runs and which parameter each argument fills
 *
 * KEY CONCEPT:
 *   Arguments keep their written order, which is the order of evaluation. A
 *   parameter no argument names takes its default.
 */


static XrHirDefId base_of(HirTyper *t, XrHirDefId definition) {
    XrHirSyntaxId base = signature_of(t, definition)->base;
    return base ? subject_of(t, syntax_at(t, base)->target) : 0;
}

/* `init` or the method `name` of a type, or of the nearest base that has it. */
static XrHirDefId member_to_run(HirTyper *t, XrHirDefId type, XrHirTextId name) {
    for (uint32_t step = 0; type && step < XR_HIR_LINK_LIMIT; ++step) {
        for (XrHirDefId at = def_at(t, type)->first; at; at = def_at(t, at)->next) {
            const XrHirDefinition *row = def_at(t, at);
            if (name ? row->kind == XR_HIR_DEF_METHOD && row->name == name : row->kind == XR_HIR_DEF_CONSTRUCTOR)
                return at;
        }
        type = base_of(t, type);
    }
    return 0;
}

/* The parameters of a function that is built in, which has no nodes. */
typedef struct HirListed {
    const char *names[HIR_LISTED_LIMIT]; /* NULL when an argument cannot name it */
    XrHirTypeId types[HIR_LISTED_LIMIT]; /* of one value when it is the rest */
    uint32_t count, required;
    bool rest;
} HirListed;

/* A function type has neither nodes nor names. */
typedef struct HirParameters {
    const XrHirId *nodes;
    const HirListed *listed;
    uint32_t count;
    bool rest; /* the last one takes every argument that is left */
} HirParameters;

static const XrHirDefinition *parameter_at(HirTyper *t, const HirParameters *parameters, uint32_t at) {
    return def_at(t, node_at(t, parameters->nodes[at])->data);
}

static bool parameter_is_named(HirTyper *t, const HirParameters *parameters, uint32_t at, XrHirTextId label) {
    if (parameters->listed)
        return parameters->listed->names[at] && names(t, label, parameters->listed->names[at]);
    return parameters->nodes && parameter_at(t, parameters, at)->name == label;
}

/* Whether a call may leave the parameter out. */
static bool parameter_has_default(HirTyper *t, const HirParameters *parameters, uint32_t at) {
    if (parameters->listed)
        return at >= parameters->listed->required;
    return parameters->nodes && HIR_ROWS(LINKS, XrHirId)[node_at(t, parameters->nodes[at])->first] != 0;
}

static HirParameters parameters_of(HirTyper *t, XrHirDefId callable) {
    const XrHirNode *function = node_at(t, def_at(t, callable)->node);
    if (function->kind != XR_HIR_NODE_FUNCTION || function->count < 2)
        return (HirParameters){0};
    HirParameters parameters = {.nodes = HIR_ROWS(LINKS, XrHirId) + function->first + 2, .count = function->count - 2};
    parameters.rest = parameters.count &&
        parameter_at(t, &parameters, parameters.count - 1)->flags & XR_HIR_DEF_REST;
    return parameters;
}

