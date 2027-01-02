/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_statement.inc.c - Statements, patterns and declarations
 */
static void visit_children(HirTyper *t, XrHirId node, uint32_t from) {
    for (uint32_t i = from; i < node_at(t, node)->count && healthy(t); ++i)
        visit(t, child_of(t, node, i));
}

/* ---- Names ---- */

/* A name takes its written type, or else the type of its first value. */
static void visit_binding(HirTyper *t, XrHirId node) {
    XrHirDefId definition = node_at(t, node)->data;
    XrHirSyntaxId written = def_at(t, definition)->type;
    if (t->states[definition] == HIR_STATE_DONE)
        return;
    t->states[definition] = HIR_STATE_DONE;
    XrHirTypeId type = written ? written_type(t, written) : HIR_FREE;
    if (written)
        def_at(t, definition)->value = type;
    XrHirTypeId initial = infer_child(t, node, 0, type);
    /* A module variable outlives the code that sets it, and what a `ref` names
     * is also written elsewhere. The function type of both is settled like any
     * other that is kept. */
    if (!written && def_at(t, definition)->flags & (XR_HIR_DEF_MODULE_LEVEL | XR_HIR_DEF_REFERRED))
        initial = keep_child(t, node, 0, initial);
    if (!written)
        def_at(t, definition)->value = initial;
    forget(t, definition); /* only an assignment tells more than the declaration */
}

static HirPlace module_place(HirTyper *t, uint32_t m) {
    const XrHirModule *module = &HIR_ROWS(MODULES, XrHirModule)[m];
    return (HirPlace){.module = m, .region = module->root, .region_last = module->first_node + module->node_count - 1,
        .function = module->root, .result = 0, .returned = HIR_FREE};
}

static XrHirTypeId visit_early(HirTyper *t, XrHirId node) {
    XrHirDefId definition = node_at(t, node)->data;
    XrHirId value = child_of(t, node, 0);
    HirPlace outer = t->here;
    t->here = module_place(t, def_at(t, definition)->module);
    t->states[definition] = HIR_STATE_NEW;
    while (node_at(t, value)->kind == XR_HIR_NODE_PROJECT)
        value = node_at(t, child_of(t, value, 0))->data, node = value, value = child_of(t, node, 0);
    visit(t, node);
    t->here = outer;
    return def_at(t, definition)->value;
}

/* An initial value runs for each call or object that does not give its own, so
 * what it throws leaves there and not where it is written. */
static XrHirTypeId initial_error(HirTyper *t, XrHirDefId definition) {
    XrHirId node = def_at(t, definition)->node;
    if (!child_of(t, node, 0))
        return scalar(XR_XIR_NEVER);
    if (t->states[definition] != HIR_STATE_NEW)
        return t->initial_errors[definition];
    XrHirTypeId type = value_type(t, definition);
    HirPlace outer = t->here;
    t->states[definition] = HIR_STATE_DONE;
    t->here = module_place(t, def_at(t, definition)->module);
    t->here.owner = def_at(t, definition)->parent;
    t->here.thrown = scalar(XR_XIR_NEVER);
    (void)infer_child(t, node, 0, type);
    t->initial_errors[definition] = t->here.thrown;
    t->here = outer;
    return t->initial_errors[definition];
}

static void name_type(HirTyper *t, XrHirId node, XrHirTypeId type) {
    if (node && (node_at(t, node)->kind == XR_HIR_NODE_BIND || node_at(t, node)->kind == XR_HIR_NODE_NAME))
        def_at(t, node_at(t, node)->data)->value = type;
}

/* ---- Patterns ---- */

/* A pattern says what its parts are from what the whole value is. */
static void visit_pattern(HirTyper *t, XrHirId node, XrHirTypeId type) {
    if (!node || !healthy(t))
        return;
    if (++t->depth > HIR_INFER_DEPTH)
        fail(t, XR_COMPILE_RESOURCE_OVERFLOW);
    const XrHirNode row = *node_at(t, node);
    switch ((XrHirNodeKind)row.kind) {
    case XR_HIR_NODE_NAME: name_type(t, node, type); break;
    case XR_HIR_NODE_VALUE: case XR_HIR_NODE_INTERVAL: infer_children(t, node, 0, type); break;
    case XR_HIR_NODE_ALTERNATIVES:
        for (uint32_t i = 0; i < row.count; ++i)
            visit_pattern(t, child_of(t, node, i), type);
        break;
    case XR_HIR_NODE_TUPLE_SHAPE:
        for (uint32_t i = 0; i < row.count; ++i) {
            const XrXirTypeNode *whole = xr_hir_pool_node(t->tree, type);
            visit_pattern(t, child_of(t, node, i), whole && whole->kind == XR_XIR_TYPE_TUPLE &&
                i < whole->parameter_count ? xr_hir_type_id(whole->parameters[i].type) : 0);
        }
        break;
    case XR_HIR_NODE_ARRAY_SHAPE: {
        XrHirTypeId element = xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_ARRAY) ?
            xr_hir_pool_element(t->tree, type) : 0;
        for (uint32_t i = 0; i < row.count; ++i)
            visit_pattern(t, child_of(t, node, i), row.flags & XR_HIR_FLAG_REST && i + 1 == row.count ?
                (element ? type : 0) : element);
        break;
    }
    case XR_HIR_NODE_VARIANT_SHAPE: {
        XrHirDefId owner = xr_hir_pool_definition(t->tree, type);
        HirBinder binder = declaration_binder(t, owner, type);
        offer_members(t, child_of(t, node, 0), 0);
        spell_member(t, child_of(t, node, 0), 0);
        for (uint32_t i = 1; i < row.count; ++i) {
            XrHirDefId field = row.data ? HIR_ROWS(MEMBERS, XrHirMemberName)[row.data - 1 + i - 1].target : 0;
            visit_pattern(t, child_of(t, node, i), owner && field ?
                substitute_with(t, value_type(t, field), &binder) : 0);
        }
        break;
    }
    case XR_HIR_NODE_TYPE_SHAPE: visit_pattern(t, child_of(t, node, 0), written_type(t, row.data)); break;
    default: break;
    }
    --t->depth;
}

/* ---- Functions ---- */

/* The errors `before` and one more. Zero stands for errors nobody knows. */
static XrHirTypeId with_error(HirTyper *t, XrHirTypeId before, XrHirTypeId error) {
    if (!before || is_scalar(error, XR_XIR_NEVER) || before == error)
        return before;
    if (is_scalar(before, XR_XIR_NEVER) || !error)
        return error;
    if (is_scalar(before, XR_XIR_ERROR) || is_scalar(error, XR_XIR_ERROR))
        return scalar(XR_XIR_ERROR);
    XrXirType members[] = {xr_hir_type_of(before), xr_hir_type_of(error)};
    return xr_hir_pool_union(t->tree, XR_XIR_TYPE_UNION, members, 2);
}

/* Adds what one part of a place may throw. */
static void throws(HirTyper *t, XrHirTypeId error) {
    t->here.thrown = with_error(t, t->here.thrown, error);
}

/* Reads a body in a place of its own and tells what it was like there. */
static HirPlace visit_body(HirTyper *t, XrHirId region, XrHirId body, XrHirTypeId result, XrHirTypeId yielded,
    uint32_t facts) {
    HirPlace outer = t->here;
    uint32_t mark = t->fact_count;
    const bool is_function = node_at(t, region)->kind == XR_HIR_NODE_FUNCTION;
    t->here = (HirPlace){.module = outer.module, .owner = outer.owner, .region = region,
        .region_last = last_inside(t, region), .function = is_function ? region : outer.function, .result = result,
        .yielded = yielded, .returned = HIR_FREE, .thrown = scalar(XR_XIR_NEVER), .facts = facts};
    visit(t, body);
    HirPlace inner = t->here;
    t->here = outer;
    t->fact_count = mark;
    return inner;
}

/* What a generator gives one by one is the element of its iterator. */
static HirPlace visit_function(HirTyper *t, XrHirId node, XrHirTypeId result) {
    HirPlace outer = t->here;
    bool generates = def_at(t, node_at(t, node)->data)->flags & XR_HIR_DEF_GENERATOR;
    XrHirTypeId yielded = generates && result != HIR_FREE && xr_hir_pool_is(t->tree, result, XR_XIR_TYPE_ITERATOR) ?
        xr_hir_pool_element(t->tree, result) : 0;
    t->here.facts = 0;
    for (uint32_t i = 2; i < node_at(t, node)->count && healthy(t); ++i) {
        XrHirId parameter = child_of(t, node, i);
        if (!parameter)
            continue;
        (void)initial_error(t, node_at(t, parameter)->data);
        visit(t, child_of(t, parameter, 1));
    }
    (void)infer_child(t, node, 1, HIR_FREE);
    t->here = outer;
    t->here.owner = node_at(t, node)->data;
    HirPlace inner = visit_body(t, node, child_of(t, node, 0), generates ? 0 : result, yielded, 0);
    t->here.owner = outer.owner;
    return inner;
}

/* Compare resolved type identities, including the enclosing type's own
 * parameters. Unknown names keep their own diagnostic. */
static XrHirOperatorIssue comparison_issue(HirTyper *t, XrHirDefId method, XrHirTypeId result) {
    const XrHirDefinition row = *def_at(t, method);
    if (row.operator_issue) return (XrHirOperatorIssue)row.operator_issue;
    if (row.operator_code == XR_HIR_LESS + 1 &&
        !(def_at(t, row.parent)->comparisons & (XR_HIR_HAS_EQUAL | XR_HIR_DERIVES_EQUAL)))
        return XR_HIR_OPERATOR_NEEDS_EQUAL;
    if (result && !is_scalar(result, XR_XIR_BOOL))
        return XR_HIR_OPERATOR_WRONG_RESULT;
    const XrHirTypeId owner = self_type(t, row.parent);
    /* A type with more parameters than the binder holds has no pool row
     * here. A known operand still cannot be a different type. */
    for (uint32_t i = 0; i < 2 && healthy(t); ++i) {
        XrHirId operand = child_of(t, row.node, i + 2);
        XrHirTypeId type = value_type(t, node_at(t, operand)->data);
        if (type && (owner ? type != owner : xr_hir_pool_definition(t->tree, type) != row.parent))
            return XR_HIR_OPERATOR_WRONG_OPERANDS;
    }
    return XR_HIR_OPERATOR_OK;
}

static void visit_declared_function(HirTyper *t, XrHirId node) {
    const XrHirDefId method = node_at(t, node)->data;
    const XrHirTypeId result = result_of(t, method);
    if (def_at(t, method)->operator_code) {
        uint32_t code = def_at(t, method)->operator_code - 1;
        XrHirOperatorIssue issue = code == XR_HIR_EQUAL || code == XR_HIR_LESS ?
            comparison_issue(t, method, result) : arithmetic_issue(t, method, result);
        def_at(t, method)->operator_issue = (uint8_t)issue;
    }
    (void)visit_function(t, node, result);
}

/* ---- Control flow ---- */

static void visit_block(HirTyper *t, XrHirId node) {
    bool ended = false;
    for (uint32_t i = 0; i < node_at(t, node)->count && healthy(t); ++i) {
        t->here.ended = false;
        visit(t, child_of(t, node, i));
        ended |= t->here.ended;
    }
    t->here.ended = ended;
    leave_block(t, node);
}

static void visit_if(HirTyper *t, XrHirId node) {
    XrHirId condition = child_of(t, node, 0);
    (void)infer_child(t, node, 0, HIR_FREE);
    HirOutcomes outcomes = outcomes_of(t, condition);
    uint32_t facts[2];
    bool ended[2];
    for (uint32_t way = 2; way--;) {
        t->here.facts = outcomes.facts[way];
        t->here.ended = false;
        visit(t, child_of(t, node, way ? 1 : 2));
        facts[way] = t->here.facts;
        ended[way] = t->here.ended;
    }
    t->here.ended = ended[0] && ended[1];
    t->here.facts = ended[0] ? facts[1] : ended[1] ? facts[0] : joined_facts(t, facts[0], facts[1]);
}

/* The head is reached from the entry and from the end of the body, so nothing
 * the loop writes is known there. */
static void visit_loop(HirTyper *t, XrHirId node) {
    XrHirId condition = child_of(t, node, 0), body = child_of(t, node, 1), last = last_inside(t, node);
    t->here.facts = without_writes(t, t->here.facts, node, last);
    uint32_t head = t->here.facts;
    (void)infer_child(t, node, 0, HIR_FREE);
    HirOutcomes outcomes = condition ? outcomes_of(t, condition) : (HirOutcomes){{head, head}};
    t->here.facts = outcomes.facts[1];
    visit(t, body);
    t->here.facts = head;
    visit(t, child_of(t, node, 2));
    t->here.facts = body && written_inside(t, 0, body, last_inside(t, body)) ? head : outcomes.facts[0];
    t->here.ended = false;
}

typedef struct HirRegion {
    XrHirId first, last;
    uint32_t facts;
} HirRegion;

/* Enters a region that may not run, or may run again. */
static HirRegion enter_alternatives(HirTyper *t, XrHirId node) {
    HirRegion region = {node, last_inside(t, node), 0};
    t->here.facts = region.facts = without_writes(t, t->here.facts, region.first, region.last);
    ++t->here.alternatives;
    return region;
}

static void leave_alternatives(HirTyper *t, HirRegion region) {
    t->here.facts = region.facts;
    --t->here.alternatives;
}

/* What one turn of a loop over this collection gives its names. */
static void iterated_types(HirTyper *t, XrHirTypeId collection, bool pair, XrHirTypeId *first, XrHirTypeId *second) {
    const XrXirTypeNode *node = xr_hir_pool_node(t->tree, collection);
    XrHirTypeId iterator = 0;
    XrHirTypeId element = 0, index = 0;
    if (is_scalar(collection, XR_XIR_STRING)) {
        element = scalar(XR_XIR_RUNE);
        index = scalar(XR_XIR_I64);
    } else if (node && node->kind == XR_XIR_TYPE_MAP) {
        index = xr_hir_type_id(node->element);
        element = pair ? xr_hir_type_id(node->result) : index; /* one name takes the key */
    } else if (node && node->kind == XR_XIR_TYPE_SET) {
        element = xr_hir_type_id(node->element);
    } else if (node && (node->kind == XR_XIR_TYPE_ARRAY || node->kind == XR_XIR_TYPE_ITERATOR ||
                   node->kind == XR_XIR_TYPE_RECEIVER)) {
        element = xr_hir_type_id(node->element);
        index = scalar(XR_XIR_I64);
        iterator = node->kind == XR_XIR_TYPE_ITERATOR ? collection : 0;
        if (node->kind == XR_XIR_TYPE_RECEIVER) /* each turn receives */
            (void)prelude_type(t, "Recv", &element, 1);
    } else if (is_range(t, collection)) {
        element = range_element(t, collection);
    } else if (node && node->kind == XR_XIR_TYPE_NOMINAL) {
        XrHirDefId method = find_member(t, xr_hir_pool_definition(t->tree, collection),
            xr_hir_tree_intern(t->tree, "iterator", 8));
        HirBinder binder = member_binder(t, method, collection);
        iterator = method ? substitute_with(t, result_of(t, method), &binder) : 0;
        element = xr_hir_pool_is(t->tree, iterator, XR_XIR_TYPE_ITERATOR) ? xr_hir_pool_element(t->tree, iterator) : 0;
        throws(t, method ? substitute_with(t, error_of(t, method), &binder) : 0);
    }
    if (xr_hir_pool_is(t->tree, iterator, XR_XIR_TYPE_ITERATOR))
        throws(t, xr_hir_type_id(xr_hir_pool_node(t->tree, iterator)->result));
    else if (!element)
        throws(t, 0);
    *first = pair ? index : element;
    *second = element;
}

static void visit_for_in(HirTyper *t, XrHirId node) {
    HirRegion region = enter_alternatives(t, node);
    XrHirId range = node_at(t, child_of(t, node, 2))->kind == XR_HIR_NODE_RANGE ? child_of(t, node, 2) : 0;
    XrHirTypeId first, second;
    if (range) { /* counts by itself, without a Range value */
        second = infer_ends(t, range, 0);
        first = node_at(t, node)->flags & XR_HIR_FLAG_PAIR ? 0 : second;
    } else {
        iterated_types(t, infer_child(t, node, 2, HIR_FREE), node_at(t, node)->flags & XR_HIR_FLAG_PAIR, &first,
            &second);
    }
    name_type(t, child_of(t, node, 0), first);
    name_type(t, child_of(t, node, 1), second);
    visit(t, child_of(t, node, 3));
    leave_alternatives(t, region);
    t->here.ended = false;
}

/* ---- Handlers ---- */

typedef enum HirAnswer { HIR_NO, HIR_UNKNOWN, HIR_YES } HirAnswer;

static bool matches_all(HirTyper *t, XrHirId pattern) {
    uint32_t kind = node_at(t, pattern)->kind;
    return !pattern || kind == XR_HIR_NODE_ANY || kind == XR_HIR_NODE_NAME;
}

/* The errors a handler takes: the enum it writes, or the one its pattern names.
 * A handler that says neither takes every error. */
static XrHirTypeId handled_type(HirTyper *t, XrHirId handler) {
    const XrHirNode clause = *node_at(t, handler);
    XrHirId head = child_of(t, handler, 0);
    if (node_at(t, head)->kind == XR_HIR_NODE_ALTERNATIVES)
        head = child_of(t, head, 0);
    if (node_at(t, head)->kind != XR_HIR_NODE_VARIANT_SHAPE)
        return clause.data ? error_type(t, clause.data) :
            node_at(t, head)->kind == XR_HIR_NODE_BIND || !head ? scalar(XR_XIR_ERROR) : 0;
    XrHirId named = child_of(t, head, 0);
    XrHirDefId variant = subject_of(t, node_at(t, named)->data);
    return def_at(t, variant)->kind == XR_HIR_DEF_VARIANT ? variant_type(t, named, variant, HIR_FREE) : 0;
}

/* Whether a pattern takes every value of one variant. Only names and `_` in
 * the place of its fields are looked at. */
static HirAnswer takes_variant(HirTyper *t, XrHirId pattern, XrHirDefId variant) {
    if (node_at(t, pattern)->kind == XR_HIR_NODE_ALTERNATIVES) {
        HirAnswer best = HIR_NO;
        for (uint32_t i = 0; i < node_at(t, pattern)->count; ++i) {
            HirAnswer one = takes_variant(t, child_of(t, pattern, i), variant);
            best = one > best ? one : best;
        }
        return best;
    }
    if (node_at(t, pattern)->kind != XR_HIR_NODE_VARIANT_SHAPE ||
        subject_of(t, node_at(t, child_of(t, pattern, 0))->data) != variant)
        return HIR_NO;
    for (uint32_t i = 1; i < node_at(t, pattern)->count; ++i)
        if (!matches_all(t, child_of(t, pattern, i)))
            return HIR_UNKNOWN;
    return HIR_YES;
}

/* Whether the handlers before child `end` take every error of one type. */
static HirAnswer takes_error(HirTyper *t, XrHirId node, uint32_t end, XrHirTypeId error) {
    bool patterns = false;
    for (uint32_t i = 1; i < end; ++i) {
        XrHirTypeId type = handled_type(t, child_of(t, node, i));
        if (!type)
            return HIR_UNKNOWN;
        uint32_t head = node_at(t, child_of(t, child_of(t, node, i), 0))->kind;
        bool narrow = head == XR_HIR_NODE_VARIANT_SHAPE || head == XR_HIR_NODE_ALTERNATIVES;
        if (is_scalar(type, XR_XIR_ERROR) || (type == error && !narrow))
            return HIR_YES;
        patterns |= type == error;
    }
    XrHirDefId owner = xr_hir_pool_definition(t->tree, error);
    HirAnswer all = patterns && owner ? HIR_YES : HIR_NO;
    for (XrHirDefId at = def_at(t, owner)->first; at && all; at = def_at(t, at)->next) {
        HirAnswer best = def_at(t, at)->kind == XR_HIR_DEF_VARIANT ? HIR_NO : HIR_YES;
        for (uint32_t i = 1; i < end; ++i) {
            XrHirId handler = child_of(t, node, i);
            HirAnswer one = handled_type(t, handler) == error ? takes_variant(t, child_of(t, handler, 0), at) : HIR_NO;
            best = one > best ? one : best;
        }
        all = best < all ? best : all;
    }
    return all;
}

/* What is left of `errors` after the handlers before child `end`. */
static XrHirTypeId errors_left(HirTyper *t, XrHirId node, uint32_t end, XrHirTypeId errors) {
    const XrXirTypeNode *found = xr_hir_pool_node(t->tree, errors);
    bool several = found && found->kind == XR_XIR_TYPE_UNION;
    XrHirTypeId left = errors ? scalar(XR_XIR_NEVER) : 0;
    if (!errors || is_scalar(errors, XR_XIR_NEVER))
        return errors;
    for (uint32_t i = 0; i < (several ? xr_hir_pool_node(t->tree, errors)->parameter_count : 1); ++i) {
        XrHirTypeId error = several ? xr_hir_type_id(xr_hir_pool_node(t->tree, errors)->parameters[i].type) : errors;
        HirAnswer taken = takes_error(t, node, end, error);
        if (taken != HIR_YES)
            left = with_error(t, left, taken == HIR_NO ? error : 0);
    }
    return left;
}

/* The first part is protected; every other part is a handler. The first
 * `catch (e)` holds the one enum that can still reach it. When there may be
 * more, and in every later one, it holds any error. */
static void visit_handle(HirTyper *t, XrHirId node) {
    HirRegion region = enter_alternatives(t, node);
    XrHirTypeId outer = t->here.thrown, never = scalar(XR_XIR_NEVER);
    const uint32_t count = node_at(t, node)->count;
    t->here.thrown = never;
    t->here.ended = false;
    visit(t, child_of(t, node, 0));
    XrHirTypeId incoming = t->here.thrown;
    bool ended = t->here.ended, open = true;
    t->here.thrown = outer;
    throws(t, errors_left(t, node, count, incoming));
    outer = t->here.thrown;
    for (uint32_t i = 1; i < count && healthy(t); ++i) {
        XrHirId handler = child_of(t, node, i);
        t->here.facts = region.facts;
        t->here.ended = false;
        XrHirTypeId type = handled_type(t, handler);
        if (open && is_scalar(type, XR_XIR_ERROR) && child_of(t, handler, 0)) {
            XrHirTypeId left = errors_left(t, node, i, incoming);
            const XrXirTypeNode *found = xr_hir_pool_node(t->tree, left);
            type = !left || (found && found->kind == XR_XIR_TYPE_NOMINAL) ? left : type;
            open = false;
        }
        name_type(t, child_of(t, handler, 0), type);
        visit_pattern(t, child_of(t, handler, 0), type);
        visit(t, child_of(t, handler, 1));
        ended &= t->here.ended;
    }
    /* A handler that nothing reaches lets nothing out, but a function around
     * it still counts its errors: the two do not agree. */
    if (incoming == never && t->here.thrown != outer)
        t->here.thrown = 0;
    leave_alternatives(t, region);
    t->here.ended = ended;
}

/* The end of the scope waits for the calls it started and passes their errors
 * on, an isolated one all of them together. */
static void visit_task_scope(HirTyper *t, XrHirId node) {
    XrHirTypeId outer = t->here.children;
    t->here.children = scalar(XR_XIR_NEVER);
    visit_children(t, node, 0);
    XrHirTypeId error = t->here.children;
    if (error && error != scalar(XR_XIR_NEVER) && node_at(t, node)->data == XR_SOURCE_SCOPE_ISOLATED)
        error = prelude_type(t, "TaskFailures", &error, 1);
    throws(t, error);
    t->here.children = outer;
}

static void visit_select(HirTyper *t, XrHirId node) {
    HirRegion region = enter_alternatives(t, node);
    bool ended = true;
    for (uint32_t i = 0; i < node_at(t, node)->count && healthy(t); ++i) {
        XrHirId arm = child_of(t, node, i);
        t->here.facts = region.facts;
        t->here.ended = false;
        XrHirTypeId channel = infer_child(t, arm, 0, HIR_FREE);
        const XrXirTypeNode *found = xr_hir_pool_node(t->tree, channel);
        bool ends = found && (found->kind == XR_XIR_TYPE_SENDER || found->kind == XR_XIR_TYPE_RECEIVER);
        XrHirTypeId element = ends ? xr_hir_type_id(found->element) : child_of(t, arm, 0) ? 0 : scalar(XR_XIR_I64);
        (void)infer_child(t, arm, 1, element);
        name_type(t, child_of(t, arm, 2), element);
        visit(t, child_of(t, arm, 3));
        ended &= t->here.ended;
    }
    leave_alternatives(t, region);
    t->here.ended = ended;
}

/* The value of this expression goes nowhere. A match then has none. */
static void infer_dropped(HirTyper *t, XrHirId parent, uint32_t index) {
    const uint32_t kind = node_at(t, child_of(t, parent, index))->kind;
    t->dropped = kind == XR_HIR_NODE_MATCH || kind == XR_HIR_NODE_UNSAFE;
    (void)infer_child(t, parent, index, HIR_FREE);
}

/* Reads a block whose last statement gives its value, or a plain value. */
static XrHirTypeId infer_tail(HirTyper *t, XrHirId node, uint32_t at, XrHirTypeId wanted) {
    const bool dropped = t->dropped;
    t->dropped = false;
    XrHirId body = child_of(t, node, at);
    if (node_at(t, body)->kind != XR_HIR_NODE_BLOCK)
        return infer_child(t, node, at, wanted);
    uint32_t count = node_at(t, body)->count;
    XrHirId last = count ? child_of(t, body, count - 1) : 0;
    bool ended = false;
    for (uint32_t i = 0; i + 1 < count && healthy(t); ++i) {
        t->here.ended = false;
        visit(t, child_of(t, body, i));
        ended |= t->here.ended;
    }
    t->here.ended = false;
    XrHirTypeId type = scalar(XR_XIR_UNIT);
    if (node_at(t, last)->kind == XR_HIR_NODE_EVALUATE && dropped)
        infer_dropped(t, last, 0);
    else if (node_at(t, last)->kind == XR_HIR_NODE_EVALUATE)
        type = infer_child(t, last, 0, wanted);
    else
        visit(t, last);
    t->here.ended |= ended;
    leave_block(t, body);
    return type;
}

/* An arm whose only pattern is a type test knows the value it tests. */
static XrHirTypeId infer_match(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    const bool dropped = t->dropped;
    t->dropped = false;
    HirRegion region = enter_alternatives(t, node);
    XrHirId read = child_of(t, node, 0);
    XrHirTypeId value = infer_child(t, node, 0, HIR_FREE), result = HIR_FREE;
    region.facts = t->here.facts;
    bool ended = true;
    for (uint32_t i = 1; i < node_at(t, node)->count && healthy(t); ++i) {
        XrHirId arm = child_of(t, node, i), pattern = child_of(t, arm, 0);
        t->here.facts = region.facts;
        t->here.ended = false;
        if (node_at(t, pattern)->kind == XR_HIR_NODE_TYPE_SHAPE) {
            const HirOutcomes outcomes = test_member(t, read, written_type(t, node_at(t, pattern)->data));
            t->here.facts = outcomes.facts[1];
        }
        visit_pattern(t, pattern, value);
        (void)infer_child(t, arm, 1, HIR_FREE);
        if (dropped) {
            infer_dropped(t, arm, 2);
        } else {
            XrHirTypeId type = infer_tail(t, arm, 2, wanted);
            if (!t->here.ended)
                result = result == HIR_FREE || result == type ? type : 0;
        }
        ended &= t->here.ended;
    }
    leave_alternatives(t, region);
    t->here.ended = ended;
    return result == HIR_FREE ? scalar(XR_XIR_UNIT) : result;
}

static void visit_return(HirTyper *t, XrHirId node) {
    uint32_t count = node_at(t, node)->count;
    XrHirTypeId type = scalar(XR_XIR_UNIT);
    if (count == 1)
        type = keep_child(t, node, 0, infer_child(t, node, 0, t->here.result));
    else if (count)
        infer_children(t, node, 0, 0), type = 0;
    t->here.returned = t->here.returned == HIR_FREE || t->here.returned == type ? type : 0;
    t->here.ended = true;
}

/* Names on the left take the parts of the value on the right. A name of a
 * module may have been asked for before the walk came here. */
static void visit_destructure(HirTyper *t, XrHirId node) {
    if (node_at(t, child_of(t, node, 0))->type)
        return;
    const XrHirSyntaxId written = node_at(t, node)->data;
    (void)infer_child(t, node, 0, written ? written_type(t, written) : HIR_FREE);
    ++t->here.alternatives;
    visit_children(t, node, 1);
    --t->here.alternatives;
}

static void visit(HirTyper *t, XrHirId node) {
    if (!node || !healthy(t))
        return;
    const XrHirNode row = *node_at(t, node);
    if (xr_hir_node_kind_class(row.kind) == XR_HIR_CLASS_EXPRESSION) {
        (void)infer(t, node, HIR_FREE);
        return;
    }
    if (++t->depth > HIR_INFER_DEPTH)
        fail(t, XR_COMPILE_RESOURCE_OVERFLOW);
    switch ((XrHirNodeKind)row.kind) {
    case XR_HIR_NODE_BIND: visit_binding(t, node); break;
    case XR_HIR_NODE_BLOCK: visit_block(t, node); break;
    case XR_HIR_NODE_IF: visit_if(t, node); break;
    case XR_HIR_NODE_LOOP: visit_loop(t, node); break;
    case XR_HIR_NODE_FOR_IN: visit_for_in(t, node); break;
    case XR_HIR_NODE_HANDLE: visit_handle(t, node); break;
    case XR_HIR_NODE_TASK_SCOPE: visit_task_scope(t, node); break;
    case XR_HIR_NODE_SELECT: visit_select(t, node); break;
    case XR_HIR_NODE_DESTRUCTURE: visit_destructure(t, node); break;
    case XR_HIR_NODE_DEFER: {
        uint32_t mark = t->fact_count;
        (void)visit_body(t, node, child_of(t, node, 0), 0, 0, lasting_facts(t));
        t->fact_count = mark;
        break;
    }
    case XR_HIR_NODE_FUNCTION: visit_declared_function(t, node); break;
    case XR_HIR_NODE_MEMBER: (void)initial_error(t, row.data); break;
    case XR_HIR_NODE_TYPE:
        if (def_at(t, row.data)->flags & XR_HIR_DEF_DERIVES_JSON && def_at(t, row.data)->kind == XR_HIR_DEF_CLASS)
            (void)making_of(t, row.data);
        visit_children(t, node, 0);
        break;
    case XR_HIR_NODE_EVALUATE: infer_dropped(t, node, 0); break;
    case XR_HIR_NODE_DISCARD: (void)infer_child(t, node, 0, HIR_FREE); break;
    case XR_HIR_NODE_ASSIGN: visit_assign(t, node); break;
    case XR_HIR_NODE_UPDATE: visit_update(t, node); break;
    case XR_HIR_NODE_RETURN: visit_return(t, node); break;
    case XR_HIR_NODE_THROW:
        throws(t, infer_child(t, node, 0, HIR_FREE));
        t->here.ended = true;
        break;
    case XR_HIR_NODE_BREAK: case XR_HIR_NODE_CONTINUE: t->here.ended = true; break;
    case XR_HIR_NODE_YIELD: (void)infer_child(t, node, 0, t->here.yielded); break;
    case XR_HIR_NODE_PROVIDE:
        visit_children(t, node, 1);
        visit(t, child_of(t, node, 0));
        break;
    case XR_HIR_NODE_VARIANT_SHAPE: case XR_HIR_NODE_VALUE: case XR_HIR_NODE_INTERVAL:
        infer_children(t, node, 0, 0);
        break;
    default: visit_children(t, node, 0); break;
    }
    --t->depth;
    leave_node(t, node);
}

static void infer_module(HirTyper *t, uint32_t m) {
    t->here = module_place(t, m);
    visit(t, HIR_ROWS(MODULES, XrHirModule)[m].root);
}
