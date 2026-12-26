/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_flow.inc.c - What a place in the program knows of a name
 *
 * KEY CONCEPT:
 *   A comparison with null or a type test tells the two outcomes different
 *   things about the name it reads. What is known holds until a write, and a
 *   region that may run again or not at all, a loop body, a match arm or a
 *   handler, passes nothing it learned to what follows it. A name that a nested
 *   function or a deferred block writes is never known better than declared. A
 *   nested function starts with nothing known, a deferred block with what is
 *   known of the names that keep their value until it runs.
 */

/* ---- Writes ---- */

static bool is_local_name(uint32_t kind) {
    return kind == XR_HIR_DEF_PARAMETER || kind == XR_HIR_DEF_BINDING;
}

/* The name that a `ref` argument lends whole, so the call may replace its value.
 * A call that is lent a part of it cannot make it null or another member. */
static XrHirDefId lent_name(HirTyper *t, XrHirId node) {
    const XrHirNode *row = node_at(t, node);
    return row->kind == XR_HIR_NODE_REFERENCE && is_local_name(def_at(t, row->data)->kind) ? row->data : 0;
}

/* A subtree has consecutive ids, so its last node has the greatest one. */
static XrHirId last_inside(HirTyper *t, XrHirId node) {
    for (XrHirId next = node; next; node = next ? next : node) {
        next = 0;
        for (uint32_t c = 0; c < node_at(t, node)->count; ++c)
            if (child_of(t, node, c) > next)
                next = child_of(t, node, c);
    }
    return node;
}

static bool is_region(uint32_t kind) {
    return kind == XR_HIR_NODE_FUNCTION || kind == XR_HIR_NODE_DEFER;
}

static void add_write(HirTyper *t, XrHirDefId definition, XrHirId node, XrHirId region) {
    if (!healthy(t) || !xr_hir_tree_reserve(t->tree, (void **)&t->writes, &t->write_capacity,
            t->write_count + 1, sizeof(*t->writes)))
        return;
    t->writes[t->write_count] = (HirWrite){t->last_write[definition], node, region};
    t->last_write[definition] = ++t->write_count;
}

static void lend_json_root(HirTyper *, XrHirId call);

/* Every write of a name in program order, with the function or deferred block
 * it stands in. */
static void find_writes(HirTyper *t, uint32_t m) {
    const XrHirModule module = HIR_ROWS(MODULES, XrHirModule)[m];
    XrHirId regions[HIR_REGION_LIMIT], ends[HIR_REGION_LIMIT];
    uint32_t depth = 0;
    for (XrHirId node = module.first_node; node < module.first_node + module.node_count && healthy(t); ++node) {
        const XrHirNode row = *node_at(t, node);
        while (depth && node > ends[depth - 1])
            --depth;
        XrHirId region = depth ? regions[depth - 1] : module.root;
        if (is_region(row.kind)) {
            if (depth == HIR_REGION_LIMIT) {
                fail(t, XR_COMPILE_RESOURCE_OVERFLOW);
                return;
            }
            regions[depth] = node;
            ends[depth++] = last_inside(t, node);
        } else if (row.kind == XR_HIR_NODE_ASSIGN || row.kind == XR_HIR_NODE_UPDATE) {
            const XrHirNode *place = node_at(t, child_of(t, node, 0));
            if (place->kind == XR_HIR_NODE_REFERENCE)
                add_write(t, place->data, node, region);
        } else if (row.kind == XR_HIR_NODE_BREAK) {
            add_write(t, 0, node, region); /* the row of no name keeps where loops are left */
        } else if (row.kind == XR_HIR_NODE_CALL && row.data) {
            uint32_t first = HIR_ROWS(CALLS, XrHirCall)[row.data - 1].first_argument;
            lend_json_root(t, node);
            for (uint32_t a = 0; a + 1 < row.count; ++a) {
                XrHirDefId name = xr_call_arg_access_lends(HIR_ROWS(ARGUMENTS, XrHirArgument)[first + a].access) ?
                    lent_name(t, child_of(t, node, a + 1)) : 0;
                if (name)
                    add_write(t, name, node, region);
            }
        }
    }
}

static bool written_inside(HirTyper *t, XrHirDefId definition, XrHirId first, XrHirId last) {
    for (uint32_t at = t->last_write[definition]; at; at = t->writes[at - 1].earlier) {
        if (t->writes[at - 1].node < first)
            return false;
        if (t->writes[at - 1].node <= last)
            return true;
    }
    return false;
}

/* ---- Facts ---- */

static HirKnown known_of(HirTyper *t, uint32_t facts, XrHirDefId definition) {
    for (uint32_t at = facts; at; at = t->facts[at - 1].earlier)
        if (t->facts[at - 1].definition == definition)
            return t->facts[at - 1].known;
    return (HirKnown){0, 0};
}

static uint32_t add_fact(HirTyper *t, HirFact fact) {
    if (!xr_hir_tree_reserve(t->tree, (void **)&t->facts, &t->fact_capacity, t->fact_count + 1, sizeof(*t->facts)))
        return 0;
    t->facts[t->fact_count] = fact;
    return ++t->fact_count;
}

/* A list that other places still use never changes. It holds one row for each
 * name of which something is known, so it stays as short as that. */
static uint32_t with_fact(HirTyper *t, uint32_t facts, XrHirDefId definition, HirKnown known) {
    uint32_t old = facts, result = 0;
    while (old && t->facts[old - 1].definition != definition)
        old = t->facts[old - 1].earlier;
    if (old && t->facts[old - 1].known.layers == known.layers && t->facts[old - 1].known.member == known.member)
        return facts;
    if (known.layers || known.member)
        result = add_fact(t, (HirFact){old ? 0 : facts, definition, known});
    if (!old)
        return result ? result : facts;
    uint32_t last = result;
    for (uint32_t at = facts; at != old && healthy(t); at = t->facts[at - 1].earlier) {
        HirFact kept = t->facts[at - 1];
        kept.earlier = 0;
        uint32_t copy = add_fact(t, kept);
        if (last && copy)
            t->facts[last - 1].earlier = copy;
        result = result ? result : copy;
        last = copy;
    }
    if (last && healthy(t))
        t->facts[last - 1].earlier = t->facts[old - 1].earlier;
    return result ? result : t->facts[old - 1].earlier;
}

/* What holds whichever of two ways led here. */
static uint32_t joined_facts(HirTyper *t, uint32_t a, uint32_t b) {
    if (a == b)
        return a;
    uint32_t result = 0;
    for (uint32_t at = a; at && healthy(t); at = t->facts[at - 1].earlier) {
        XrHirDefId definition = t->facts[at - 1].definition;
        HirKnown x = known_of(t, a, definition), y = known_of(t, b, definition);
        HirKnown both = {x.layers < y.layers ? x.layers : y.layers,
            x.layers == y.layers && x.member == y.member ? x.member : 0};
        result = with_fact(t, result, definition, both);
    }
    return result;
}

static uint32_t without_writes(HirTyper *t, uint32_t facts, XrHirId first, XrHirId last) {
    uint32_t result = facts;
    for (uint32_t at = facts; at && healthy(t); at = t->facts[at - 1].earlier) {
        XrHirDefId definition = t->facts[at - 1].definition;
        if (written_inside(t, definition, first, last))
            result = with_fact(t, result, definition, (HirKnown){0, 0});
    }
    return result;
}

/* What still holds when a deferred block runs: what is known of a `const` and
 * of a parameter that nothing writes, for their values stay the same. */
static uint32_t lasting_facts(HirTyper *t) {
    uint32_t result = t->here.facts;
    for (uint32_t at = result; at && healthy(t); at = t->facts[at - 1].earlier) {
        XrHirDefId definition = t->facts[at - 1].definition;
        if (def_at(t, definition)->flags & XR_HIR_DEF_MUTABLE || t->last_write[definition])
            result = with_fact(t, result, definition, (HirKnown){0, 0});
    }
    return result;
}

/* Whether a place may know more of a name than its declaration says. */
static bool narrows(HirTyper *t, XrHirDefId definition, XrHirTypeId declared) {
    const XrHirDefinition *row = def_at(t, definition);
    if (!is_local_name(row->kind) || (!xr_hir_pool_is(t->tree, declared, XR_XIR_TYPE_NULLABLE) &&
            !xr_hir_pool_is(t->tree, declared, XR_XIR_TYPE_DATA_UNION)))
        return false;
    if (row->flags & XR_HIR_DEF_MODULE_LEVEL)
        return !(row->flags & XR_HIR_DEF_MUTABLE) && row->module == t->here.module;
    for (uint32_t at = t->last_write[definition]; at; at = t->writes[at - 1].earlier) {
        const HirWrite *write = &t->writes[at - 1];
        if (write->region > t->here.region && write->region <= t->here.region_last)
            return false;
    }
    return true;
}

static XrHirTypeId known_type(HirTyper *t, XrHirTypeId declared, HirKnown known) {
    for (uint32_t layer = 0; layer < known.layers; ++layer)
        declared = xr_hir_pool_element(t->tree, declared);
    return known.member ? known.member : declared;
}

/* The layers of a value that its own conversions made. */
static uint32_t present_layers(HirTyper *t, XrHirId node) {
    uint32_t layers = 0;
    for (;; node = child_of(t, node, 0)) {
        const XrHirNode *row = node_at(t, node);
        if (row->kind != XR_HIR_NODE_CONVERT || !xr_hir_pool_is(t->tree, row->type, XR_XIR_TYPE_NULLABLE))
            return layers;
        ++layers;
    }
}

/* A name was given the value of `node`. */
static void know_value(HirTyper *t, XrHirDefId definition, XrHirId node) {
    HirKnown known = {t->here.alternatives ? 0 : present_layers(t, node), 0};
    if (!narrows(t, definition, def_at(t, definition)->value))
        known.layers = 0;
    t->here.facts = with_fact(t, t->here.facts, definition, known);
}

static void forget(HirTyper *t, XrHirDefId definition) {
    if (definition)
        t->here.facts = with_fact(t, t->here.facts, definition, (HirKnown){0, 0});
}

/* ---- Outcomes ---- */

/* What is known after a condition was false, and after it was true. */
static HirOutcomes outcomes_of(const HirTyper *t, XrHirId node) {
    if (t->tested == node)
        return t->outcomes;
    return (HirOutcomes){{t->here.facts, t->here.facts}};
}

static void set_outcomes(HirTyper *t, XrHirId node, HirOutcomes outcomes) {
    t->tested = node;
    t->outcomes = outcomes;
}

static void learn(HirTyper *t, uint32_t *facts, XrHirDefId definition, HirKnown known) {
    HirKnown now = known_of(t, *facts, definition);
    if (known.member ? now.member != known.member : now.layers < known.layers)
        *facts = with_fact(t, *facts, definition,
            (HirKnown){now.layers > known.layers ? now.layers : known.layers, known.member});
}

/* The name a test reads, when the test can teach something about it. */
static XrHirDefId tested_name(HirTyper *t, XrHirId read, HirKnown *known, XrHirTypeId *type) {
    const XrHirNode *row = node_at(t, read);
    if (row->kind != XR_HIR_NODE_REFERENCE)
        return 0;
    XrHirDefId definition = subject_of(t, row->data);
    XrHirTypeId declared = def_at(t, definition)->value;
    if (definition != row->data || !narrows(t, definition, declared))
        return 0;
    *known = known_of(t, t->here.facts, definition);
    *type = known_type(t, declared, *known);
    return definition;
}

/* `read` was compared with null; `present` is the outcome where it is not. */
static void test_null(HirTyper *t, XrHirId node, XrHirId read, uint32_t present) {
    HirKnown known;
    XrHirTypeId type;
    XrHirDefId definition = tested_name(t, read, &known, &type);
    if (!definition || !xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_NULLABLE))
        return;
    HirOutcomes outcomes = {{t->here.facts, t->here.facts}};
    learn(t, &outcomes.facts[present], definition, (HirKnown){known.layers + 1, 0});
    set_outcomes(t, node, outcomes);
}

/* `read` was tested for a member of its union. With two members the other one
 * is what remains. */
static HirOutcomes test_member(HirTyper *t, XrHirId read, XrHirTypeId member) {
    HirOutcomes outcomes = {{t->here.facts, t->here.facts}};
    HirKnown known;
    XrHirTypeId type;
    XrHirDefId definition = tested_name(t, read, &known, &type);
    if (!definition || known.member || !is_member(t, member, type))
        return outcomes;
    const XrXirTypeNode *node = xr_hir_pool_node(t->tree, type);
    XrHirTypeId members[] = {xr_hir_type_id(node->parameters[0].type), xr_hir_type_id(node->parameters[1].type)};
    uint32_t count = node->parameter_count;
    learn(t, &outcomes.facts[1], definition, (HirKnown){known.layers, member});
    if (count == 2)
        learn(t, &outcomes.facts[0], definition, (HirKnown){known.layers, members[members[0] == member]});
    return outcomes;
}
