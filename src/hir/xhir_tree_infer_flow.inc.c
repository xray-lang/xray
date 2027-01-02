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
 *   handler, passes nothing it learned to what follows it. A name is never
 *   known better than declared where another function or a deferred block may
 *   write it in between. What a function knows of an outer name that it writes
 *   itself holds until the next call, which may run the function once more. A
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

/* A subtree has consecutive ids, so its last node has the greatest one. A
 * conversion was put around its value later, so it has no place among them. */
static XrHirId last_inside(HirTyper *t, XrHirId node) {
    for (XrHirId next = node; next; node = next ? next : node) {
        next = 0;
        for (uint32_t c = 0; c < node_at(t, node)->count; ++c) {
            XrHirId child = child_of(t, node, c);
            while (node_at(t, child)->kind == XR_HIR_NODE_CONVERT)
                child = child_of(t, child, 0);
            next = child > next ? child : next;
        }
    }
    return node;
}

static bool is_region(uint32_t kind) {
    return kind == XR_HIR_NODE_FUNCTION || kind == XR_HIR_NODE_DEFER;
}

static void add_write(HirTyper *t, XrHirDefId definition, HirWrite write) {
    if (!healthy(t) || !xr_hir_tree_reserve(t->tree, (void **)&t->writes, &t->write_capacity,
            t->write_count + 1, sizeof(*t->writes)))
        return;
    write.earlier = t->last_write[definition];
    write.home = def_at(t, definition)->node >= write.function;
    t->writes[t->write_count] = write;
    t->last_write[definition] = ++t->write_count;
}

static void lend_json_root(HirTyper *, XrHirId call);

/* Every write of a name in program order, with the function and the deferred
 * block it stands in. */
static void find_writes(HirTyper *t, uint32_t m) {
    const XrHirModule module = HIR_ROWS(MODULES, XrHirModule)[m];
    XrHirId regions[HIR_REGION_LIMIT], functions[HIR_REGION_LIMIT], ends[HIR_REGION_LIMIT];
    uint32_t depth = 0;
    for (XrHirId node = module.first_node; node < module.first_node + module.node_count && healthy(t); ++node) {
        const XrHirNode row = *node_at(t, node);
        while (depth && node > ends[depth - 1])
            --depth;
        const HirWrite write = {.node = node, .region = depth ? regions[depth - 1] : module.root,
            .function = depth ? functions[depth - 1] : module.root};
        if (is_region(row.kind)) {
            if (depth == HIR_REGION_LIMIT) {
                fail(t, XR_COMPILE_RESOURCE_OVERFLOW);
                return;
            }
            regions[depth] = node;
            functions[depth] = row.kind == XR_HIR_NODE_FUNCTION ? node : write.function;
            ends[depth++] = last_inside(t, node);
        } else if (row.kind == XR_HIR_NODE_ASSIGN || row.kind == XR_HIR_NODE_UPDATE) {
            const XrHirNode *place = node_at(t, child_of(t, node, 0));
            if (place->kind == XR_HIR_NODE_REFERENCE)
                add_write(t, place->data, write);
        } else if (row.kind == XR_HIR_NODE_BREAK) {
            add_write(t, 0, write); /* the row of no name keeps where loops are left */
        } else if (row.kind == XR_HIR_NODE_CALL && row.data) {
            uint32_t first = HIR_ROWS(CALLS, XrHirCall)[row.data - 1].first_argument;
            lend_json_root(t, node);
            for (uint32_t a = 0; a + 1 < row.count; ++a) {
                XrHirDefId name = xr_call_arg_access_lends(HIR_ROWS(ARGUMENTS, XrHirArgument)[first + a].access) ?
                    lent_name(t, child_of(t, node, a + 1)) : 0;
                if (name)
                    add_write(t, name, write);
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

/* ---- Calls ---- */

/* The type of a value that may not have been read yet, or zero. */
static XrHirTypeId seen_type(HirTyper *t, XrHirId node) {
    const XrHirNode *row = node_at(t, node);
    return !row->type && row->kind == XR_HIR_NODE_REFERENCE ? def_at(t, subject_of(t, row->data))->value : row->type;
}

/* Whether a value of this type may be a map that asks functions of the program
 * about its keys. */
static bool has_own_keys(HirTyper *t, XrHirTypeId type) {
    if (type && !xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_MAP))
        return false;
    XrHirTypeId key = xr_hir_pool_element(t->tree, type);
    return !key || xr_xir_type_is_parameter(xr_hir_type_of(key)) || (xr_hir_pool_node(t->tree, key) &&
        def_at(t, xr_hir_pool_definition(t->tree, key))->kind != XR_HIR_DEF_ENUM);
}

/* Whether a value of this struct may run the initial values of its fields. */
static bool has_initial_values(HirTyper *t, XrHirTypeId type) {
    XrHirDefId owner = xr_hir_pool_definition(t->tree, type);
    for (XrHirDefId at = def_at(t, owner)->first; at; at = def_at(t, at)->next)
        if (def_at(t, at)->kind == XR_HIR_DEF_FIELD && (def_at(t, at)->flags & XR_HIR_DEF_OPTIONAL ||
                child_of(t, def_at(t, at)->node, 0)))
            return true;
    return !owner;
}

/* Whether a call may run a function of the program. */
static bool calls_program(HirTyper *t, XrHirId node) {
    const XrHirNode *row = node_at(t, node);
    if (!row->data)
        return true;
    const XrHirCall *call = &HIR_ROWS(CALLS, XrHirCall)[row->data - 1];
    const XrHirDefinition *target = def_at(t, subject_of(t, call->target));
    if (call->form == XR_HIR_CALL_CONSTRUCT) /* a set asks about its elements */
        return target->kind != XR_HIR_DEF_BUILTIN_TYPE || names(t, target->name, "Set");
    if (call->form != XR_HIR_CALL_BUILTIN)
        return true;
    const char *name = text_at(t, target->name);
    const XrCoreIntrinsicDesc *known = xr_core_intrinsic_by_source_name(name, strlen(name));
    return known ? known->id == XR_CORE_BUILTIN_EXPECT_THROWS : strcmp(name, "typeName") != 0;
}

/* Whether this node itself, apart from what is inside it, may run a function
 * of the program or let another one go on. What is not known yet counts. */
static bool runs_program(HirTyper *t, XrHirId node) {
    const XrHirNode row = *node_at(t, node);
    switch ((XrHirNodeKind)row.kind) {
    case XR_HIR_NODE_CALL: return calls_program(t, node);
    case XR_HIR_NODE_UNARY: case XR_HIR_NODE_BINARY: return row.operator_call != 0;
    case XR_HIR_NODE_AWAIT: case XR_HIR_NODE_YIELD: case XR_HIR_NODE_SELECT: case XR_HIR_NODE_TASK_SCOPE: return true;
    case XR_HIR_NODE_AGGREGATE: return has_initial_values(t, row.type);
    case XR_HIR_NODE_FOR_IN: {
        XrHirId collection = child_of(t, node, 2);
        XrHirTypeId type = seen_type(t, collection);
        return node_at(t, collection)->kind != XR_HIR_NODE_RANGE && !is_scalar(type, XR_XIR_STRING) &&
            !has_elements(t, type) && !xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_MAP);
    }
    case XR_HIR_NODE_INDEX: return has_own_keys(t, seen_type(t, child_of(t, node, 0)));
    case XR_HIR_NODE_MAP: return row.count && has_own_keys(t, row.type);
    case XR_HIR_NODE_ASSIGN: case XR_HIR_NODE_UPDATE: return runs_program(t, child_of(t, node, 0));
    default: return false;
    }
}

/* A function that is only written there does not run there. */
static bool runs_program_inside(HirTyper *t, XrHirId first, XrHirId last) {
    for (XrHirId node = first; node && node <= last; ++node) {
        if (node_at(t, node)->kind == XR_HIR_NODE_FUNCTION)
            node = last_inside(t, node);
        else if (runs_program(t, node))
            return true;
    }
    return false;
}

/* Whether the function at this place writes a name of an outer one. Whatever
 * it calls may run it once more, on the same name. */
static bool is_shared(HirTyper *t, XrHirDefId definition) {
    if (def_at(t, definition)->node >= t->here.function)
        return false;
    for (uint32_t at = t->last_write[definition]; at; at = t->writes[at - 1].earlier)
        if (t->writes[at - 1].function == t->here.function)
            return true;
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

/* What still holds once this part of the program has run. */
static uint32_t without_writes(HirTyper *t, uint32_t facts, XrHirId first, XrHirId last) {
    uint32_t result = facts;
    for (uint32_t at = facts; at && healthy(t); at = t->facts[at - 1].earlier) {
        XrHirDefId definition = t->facts[at - 1].definition;
        if (written_inside(t, definition, first, last) ||
            (is_shared(t, definition) && runs_program_inside(t, first, last)))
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

/* A node has run, and with it the functions it runs by itself. */
static void leave_node(HirTyper *t, XrHirId node) {
    for (uint32_t at = t->here.facts; at && healthy(t); at = t->facts[at - 1].earlier) {
        XrHirDefId definition = t->facts[at - 1].definition;
        if (is_shared(t, definition) && runs_program(t, node))
            t->here.facts = with_fact(t, t->here.facts, definition, (HirKnown){0, 0});
    }
}

/* The deferred blocks of a block run where it is left. */
static void leave_block(HirTyper *t, XrHirId node) {
    for (uint32_t i = 0; t->here.facts && i < node_at(t, node)->count; ++i)
        if (node_at(t, child_of(t, node, i))->kind == XR_HIR_NODE_DEFER)
            t->here.facts = without_writes(t, t->here.facts, child_of(t, node, i),
                last_inside(t, child_of(t, node, i)));
}

static bool is_generator(HirTyper *t, XrHirId function) {
    return def_at(t, node_at(t, function)->data)->flags & XR_HIR_DEF_GENERATOR;
}

/* Whether a place may know more of a name than its declaration says. Another
 * function that writes the name may run in the middle of this one. The one that
 * declares it does not: it waits until the functions it calls return, unless
 * one of the two is a generator, which stops at each value it gives. */
static bool narrows(HirTyper *t, XrHirDefId definition, XrHirTypeId declared) {
    const XrHirDefinition *row = def_at(t, definition);
    if (!is_local_name(row->kind) || (!xr_hir_pool_is(t->tree, declared, XR_XIR_TYPE_NULLABLE) &&
            !xr_hir_pool_is(t->tree, declared, XR_XIR_TYPE_DATA_UNION)))
        return false;
    if (row->flags & XR_HIR_DEF_MODULE_LEVEL)
        return !(row->flags & XR_HIR_DEF_MUTABLE) && row->module == t->here.module;
    for (uint32_t at = t->last_write[definition]; at; at = t->writes[at - 1].earlier) {
        const HirWrite *write = &t->writes[at - 1];
        if (write->function != t->here.function) {
            if (!write->home || is_generator(t, write->function) || is_generator(t, t->here.function))
                return false;
        } else if (write->region > t->here.region && write->region <= t->here.region_last) {
            return false;
        }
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
