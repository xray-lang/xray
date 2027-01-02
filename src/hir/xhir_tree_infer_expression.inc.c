/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_expression.inc.c - The type of each expression kind
 */

static XrHirTypeId closure_type(HirTyper *t, XrHirDefId callable, XrHirTypeId result, XrHirTypeId error) {
    XrXirCallableParameter rows[HIR_BINDER_LIMIT];
    HirParameters parameters = parameters_of(t, callable);
    if (parameters.count > HIR_BINDER_LIMIT || !result || !error)
        return 0;
    for (uint32_t i = 0; i < parameters.count; ++i) {
        parameters = parameters_of(t, callable);
        XrHirDefId parameter = node_at(t, parameters.nodes[i])->data;
        const XrHirDefinition row = *def_at(t, parameter);
        bool escapes = row.type && syntax_at(t, row.type)->flags & XR_HIR_SYNTAX_ESCAPING;
        if (!callable_parameter(t, value_type(t, parameter), row.mode, escapes, &rows[i]))
            return 0;
    }
    return xr_hir_pool_add(t->tree, (XrXirTypeNode){.kind = XR_XIR_TYPE_CALLABLE, .element = xr_hir_type_of(error),
        .result = xr_hir_type_of(result), .parameters = rows, .parameter_count = parameters.count,
        /* A method that says `suspend` waits, whatever its body does. One of
         * an interface has no body, so without the word it does not. */
        .flags = (def_at(t, callable)->flags & XR_HIR_DEF_SUSPENDS ? XR_XIR_CALLABLE_SUSPENDS :
                def_at(t, def_at(t, callable)->parent)->kind == XR_HIR_DEF_INTERFACE ? XR_XIR_CALLABLE_NO_SUSPEND : 0u) |
            (def_at(t, callable)->flags & XR_HIR_DEF_MAIN ? XR_XIR_CALLABLE_MAIN :
                def_at(t, callable)->flags & XR_HIR_DEF_PINNED ? XR_XIR_CALLABLE_PINNED : 0u) |
            (parameters.rest ? XR_XIR_CALLABLE_REST : 0u)});
}

/* The type of a function used as a value. */
static XrHirTypeId function_type(HirTyper *t, XrHirDefId callable) {
    return own_parameters(t, callable) ? 0 :
        closure_type(t, callable, result_of(t, callable), error_of(t, callable));
}

/* A function named as a value promises what its place asks for. Whether its
 * body keeps the promise is checked with the body. */
static XrHirTypeId named_function(HirTyper *t, XrHirTypeId type, XrHirTypeId wanted) {
    const XrXirTypeNode *from = xr_hir_pool_node(t->tree, type);
    const XrXirTypeNode *to = wanted == HIR_FREE ? NULL : xr_hir_pool_node(t->tree, without_optional(t, wanted));
    if (!from || from->kind != XR_XIR_TYPE_CALLABLE)
        return type;
    XrXirTypeNode made = *from;
    if (!to || to->kind != XR_XIR_TYPE_CALLABLE)
        return xr_hir_pool_add_value(t->tree, made, NULL);
    const uint32_t place = XR_XIR_CALLABLE_THREAD | XR_XIR_CALLABLE_SENDABLE | XR_XIR_CALLABLE_WAIT |
        XR_XIR_CALLABLE_C_ABI;
    made.flags = (made.flags & ~place) | (to->flags & place);
    return xr_hir_pool_add_value(t->tree, made, to);
}

/* `name<T>` gives the function for these types. */
static XrHirTypeId infer_specialize(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    XrHirId callee = child_of(t, node, 0);
    XrHirTypeId written[HIR_BINDER_LIMIT];
    uint32_t count = type_arguments(t, node_at(t, node)->data, written);
    XrHirDefId callable = node_at(t, callee)->kind == XR_HIR_NODE_REFERENCE ?
        subject_of(t, node_at(t, callee)->data) : 0;
    HirBinder binder = binder_for(t, callable);
    if (node_at(t, callee)->kind == XR_HIR_NODE_FIELD) {
        XrHirTypeId object = infer_child(t, callee, 0, HIR_FREE);
        XrHirMemberName *member = member_row(t, callee);
        XrHirDefId owner = xr_hir_pool_definition(t->tree, object);
        callable = !member ? 0 : owner ? find_member(t, owner, member->name) :
            constrained_member(t, object, member->name, &binder);
        if (owner && callable)
            binder = member_binder(t, callable, object);
        if (callable)
            member->target = callable;
    }
    uint32_t kind = def_at(t, callable)->kind;
    if ((kind != XR_HIR_DEF_FUNCTION && kind != XR_HIR_DEF_METHOD) || count != own_parameters(t, callable) ||
        binder.count < count)
        return 0;
    for (uint32_t i = 0; i < count; ++i)
        binder.with[binder.count - count + i] = written[i];
    binds_coded(t, callable, &binder);
    return named_function(t, substitute_with(t, closure_type(t, callable, result_of(t, callable),
        error_of(t, callable)), &binder), wanted);
}

/* The enum a named variant belongs to. Its type arguments are written before
 * the variant, or the place gives them. */
static XrHirTypeId variant_type(HirTyper *t, XrHirId node, XrHirDefId variant, XrHirTypeId wanted) {
    XrHirDefId owner = def_at(t, variant)->parent;
    if (!own_parameters(t, owner))
        return value_type(t, variant);
    uint32_t qualifier = node_at(t, child_of(t, node, 0))->kind;
    XrHirTypeId type = qualifier == XR_HIR_NODE_TYPE_NAME || qualifier == XR_HIR_NODE_SPECIALIZE ?
        qualifier_type(t, node) : without_optional(t, wanted);
    return type != HIR_FREE && xr_hir_pool_definition(t->tree, type) == owner ? type : 0;
}

static XrHirTypeId assertion_type(HirTyper *t) {
    XrXirCallableParameter parameters[] = {{.type = XR_XIR_BOOL, .mode = XR_PARAM_READ},
        {.type = XR_XIR_STRING, .mode = XR_PARAM_READ}};
    return xr_hir_pool_add(t->tree, (XrXirTypeNode){.kind = XR_XIR_TYPE_CALLABLE, .element = XR_XIR_NEVER,
        .result = XR_XIR_UNIT, .parameters = parameters, .parameter_count = 2});
}

static XrHirTypeId infer_reference(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    XrHirDefId definition = subject_of(t, node_at(t, node)->data);
    const XrHirDefinition *row = def_at(t, definition);
    switch ((XrHirDefKind)row->kind) {
    case XR_HIR_DEF_VARIANT: return variant_type(t, node, definition, wanted);
    case XR_HIR_DEF_BUILTIN_FUNCTION: {
        XrHirTextId name = row->name;
        (void)check_failure(t, name);
        return names(t, name, "assert") ? named_function(t, assertion_type(t), wanted) : 0;
    }
    case XR_HIR_DEF_FUNCTION: case XR_HIR_DEF_METHOD: {
        HirBinder binder = static_binder(t, node, definition);
        return named_function(t, substitute_with(t, function_type(t, definition), &binder), wanted);
    }
    case XR_HIR_DEF_FIELD: {
        XrHirTypeId owner = qualifier_type(t, node);
        return owner ? member_type(t, definition, owner) : value_type(t, definition);
    }
    case XR_HIR_DEF_PARAMETER: case XR_HIR_DEF_BINDING: break;
    default: return 0;
    }
    XrHirTypeId type = value_type(t, definition);
    if (!narrows(t, definition, type))
        return type;
    HirKnown known = known_of(t, t->here.facts, definition);
    t->claimed = node;
    t->claims = known.layers;
    return known_type(t, type, known);
}

/* What `x!` gives. A layer that is known to hold a value is already gone from
 * the type of the read, so `!` asks for nothing more. */
static XrHirTypeId infer_force(HirTyper *t, XrHirId node) {
    XrHirId value = child_of(t, node, 0);
    XrHirTypeId type = infer_child(t, node, 0, HIR_FREE);
    if (t->claimed == value && t->claims) {
        t->claimed = node;
        --t->claims;
        return type;
    }
    return xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_NULLABLE) ? xr_hir_pool_element(t->tree, type) : type;
}

/* `a ?? b` */
static XrHirTypeId infer_else(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    XrHirId value = child_of(t, node, 0), fallback = child_of(t, node, 1);
    XrHirTypeId type = infer_child(t, node, 0, HIR_FREE), result = type, needed;
    bool null = is_null(t, fallback);
    uint32_t facts = t->here.facts;
    bool claimed = t->claimed == value && t->claims;
    const bool runs = !claimed && xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_NULLABLE);
    if (runs) {
        XrHirTypeId element = xr_hir_pool_element(t->tree, type);
        result = wanted == type || (null && !xr_hir_pool_is(t->tree, element, XR_XIR_TYPE_NULLABLE)) ? type : element;
        needed = result;
    } else {
        if (claimed) {
            t->claimed = node;
            --t->claims;
        }
        needed = null && !xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_NULLABLE) ?
            xr_hir_pool_optional(t->tree, type) : type;
    }
    (void)infer_child(t, node, 1, needed);
    t->here.facts = runs ? joined_facts(t, facts, t->here.facts) : facts;
    return result;
}

/* A chain such as `a?.b.c`: a null at a bind leaves the scope with null. */
static XrHirTypeId infer_scope(HirTyper *t, XrHirId node) {
    XrHirTypeId type = infer_child(t, node, 0, HIR_FREE);
    return xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_NULLABLE) ? type : xr_hir_pool_optional(t->tree, type);
}

/* A function value takes what it does not write from the place it stands in,
 * and else from its own body. */
static XrHirTypeId infer_closure(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    XrHirId function = child_of(t, node, 0);
    XrHirDefId definition = node_at(t, node)->data;
    wanted = without_optional(t, wanted);
    const XrXirTypeNode *found = wanted == HIR_FREE ? NULL : xr_hir_pool_node(t->tree, wanted);
    const XrXirTypeNode place = found && found->kind == XR_XIR_TYPE_CALLABLE ? *found : (XrXirTypeNode){0};
    bool open = t->open_result && place.kind; /* the place leaves the result to this function */
    t->open_result = false;
    HirParameters parameters = parameters_of(t, definition);
    for (uint32_t i = 0; i < parameters.count && i < place.parameter_count; ++i) {
        XrHirDefinition *row = def_at(t, node_at(t, parameters_of(t, definition).nodes[i])->data);
        XrHirTypeId type = xr_hir_type_id(place.parameters[i].type);
        if (row->mode == XR_PARAM_READ)
            row->mode = (uint8_t)place.parameters[i].mode;
        if (!row->type)
            row->value = place.parameters[i].mode == XR_PARAM_REF ? xr_hir_pool_element(t->tree, type) : type;
    }
    bool written = signature_of(t, definition)->result;
    HirPlace inner = visit_function(t, function, written ? result_of(t, definition) :
        open ? HIR_FREE : place.kind ? xr_hir_type_id(place.result) : wanted == HIR_FREE ? HIR_FREE : 0);
    if (place.kind && !open)
        return wanted;
    XrHirTypeId result = written ? result_of(t, definition) :
        inner.returned == HIR_FREE ? scalar(XR_XIR_UNIT) : inner.returned;
    if (open) {
        XrXirTypeNode made = place;
        made.result = xr_hir_type_of(result);
        return result ? xr_hir_pool_add(t->tree, made) : 0;
    }
    /* The call of a generator only makes its Iterator, which names the errors. */
    XrHirTypeId error = signature_of(t, definition)->throws_type ? error_of(t, definition) :
        is_generator(t, node) ? scalar(XR_XIR_NEVER) : inner.thrown;
    return wanted == HIR_FREE ? named_function(t, closure_type(t, definition, result, error), HIR_FREE) : 0;
}

/* The class of an element that says its class by itself, or zero. */
static XrHirTypeId plain_class(HirTyper *t, XrHirId node) {
    XrHirTypeId type = node_at(t, node)->type;
    const XrHirNode row = *node_at(t, node);
    if (row.kind == XR_HIR_NODE_CALL && row.data) {
        const XrHirCall *call = &HIR_ROWS(CALLS, XrHirCall)[row.data - 1];
        if (call->form == XR_HIR_CALL_DIRECT)
            return own_parameters(t, call->target) ? 0 : type;
        if (call->form == XR_HIR_CALL_CONSTRUCT)
            return own_parameters(t, subject_of(t, call->target)) ? 0 : type;
    }
    return is_grounded(t, node) ? type : 0;
}

/* Objects of several classes stand together as the nearest class above all. */
static XrHirTypeId shared_class(HirTyper *t, XrHirId node) {
    XrHirDefId common = 0;
    for (uint32_t i = 0; i < node_at(t, node)->count; ++i) {
        XrHirDefId owner = xr_hir_pool_definition(t->tree, plain_class(t, child_of(t, node, i)));
        if (def_at(t, owner)->kind != XR_HIR_DEF_CLASS)
            return 0;
        if (!i)
            common = owner;
        for (uint32_t step = 0; common && step < XR_HIR_LINK_LIMIT; ++step, common = base_of(t, common)) {
            XrHirDefId below = owner;
            for (uint32_t up = 0; below && below != common && up < XR_HIR_LINK_LIMIT; ++up)
                below = base_of(t, below);
            if (below)
                break;
        }
        if (!common)
            return 0;
    }
    return common ? nominal_type(t, common, NULL, 0) : 0;
}

/* Nothing outside says the element: the first element that knows it does. */
static XrHirTypeId infer_loose_array(HirTyper *t, XrHirId node) {
    uint32_t count = node_at(t, node)->count;
    XrHirTypeId element = 0;
    bool apart = false, spreads = false;
    for (uint32_t i = 0; i < count; ++i) {
        XrHirId child = child_of(t, node, i);
        bool spread = node_at(t, child)->kind == XR_HIR_NODE_SPREAD;
        XrHirTypeId type = infer(t, child, !element ? HIR_FREE : spread ? array_of(t, element) : element);
        type = spread && type ? xr_hir_pool_element(t->tree, type) : type;
        element = i ? element : xr_hir_pool_settled(t->tree, type); /* an array keeps the functions in it */
        apart |= element != type;
        spreads |= spread;
    }
    if (apart && !spreads) {
        XrHirTypeId shared = shared_class(t, node);
        if (!shared)
            shared = shared_interface(t, node);
        element = shared ? shared : element;
    }
    for (uint32_t i = 0; i < count; ++i) {
        XrHirId child = child_of(t, node, i);
        XrHirTypeId place = node_at(t, child)->kind == XR_HIR_NODE_SPREAD ? array_of(t, element) : element;
        if (!place_child(t, node, i, node_at(t, child)->type, place))
            element = 0;
    }
    return array_of(t, element);
}

static XrHirTypeId infer_array(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    wanted = without_optional(t, wanted);
    if (wanted == HIR_FREE)
        return infer_loose_array(t, node);
    XrXirTypeKind kind = xr_hir_pool_is(t->tree, wanted, XR_XIR_TYPE_FIXED_ARRAY) ?
        XR_XIR_TYPE_FIXED_ARRAY : XR_XIR_TYPE_ARRAY;
    XrHirTypeId element = xr_hir_pool_is(t->tree, wanted, kind) ? xr_hir_pool_element(t->tree, wanted) : 0;
    for (uint32_t i = 0; i < node_at(t, node)->count && healthy(t); ++i) {
        bool spread = node_at(t, child_of(t, node, i))->kind == XR_HIR_NODE_SPREAD;
        (void)infer_child(t, node, i, spread && element ? wanted : element);
    }
    return element ? wanted : 0;
}

/* `[value; count]` has as many elements as the count says. */
static XrHirTypeId infer_repeat(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    wanted = without_optional(t, wanted);
    HirInteger count = {0};
    bool free = wanted == HIR_FREE;
    XrHirTypeId element = free ? HIR_FREE : xr_hir_pool_is(t->tree, wanted, XR_XIR_TYPE_FIXED_ARRAY) ?
        xr_hir_pool_element(t->tree, wanted) : 0;
    element = keep_child(t, node, 0, infer_child(t, node, 0, element));
    (void)infer_child(t, node, 1, HIR_FREE);
    if (!free)
        return element ? wanted : 0;
    return fixed_integer(t, child_of(t, node, 1), 0, 0, &count) ? fixed_type(t, element, count.value) : 0;
}

static XrHirTypeId infer_tuple(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    wanted = without_optional(t, wanted);
    HirPieces pieces = open_pieces(t, node, 0);
    for (uint32_t i = 0; i < pieces.count && healthy(t); ++i) {
        const XrXirTypeNode *place = wanted == HIR_FREE ? NULL : xr_hir_pool_node(t->tree, wanted);
        (void)place_piece(t, &pieces, pieces.first + i, wanted == HIR_FREE ? HIR_FREE :
            place && place->kind == XR_XIR_TYPE_TUPLE && i < place->parameter_count ?
            xr_hir_type_id(place->parameters[i].type) : 0);
    }
    XrHirTypeId type = pieces.known ? pieces_type(t, pieces.first, pieces.count) : 0;
    close_pieces(t, &pieces);
    return type;
}

static XrHirTypeId infer_map(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    wanted = without_optional(t, wanted);
    bool open = wanted == HIR_FREE;
    const XrXirTypeNode *place = open ? NULL : xr_hir_pool_node(t->tree, wanted);
    bool map = place && place->kind == XR_XIR_TYPE_MAP;
    XrHirTypeId key = open ? HIR_FREE : map ? xr_hir_type_id(place->element) : 0;
    XrHirTypeId value = open ? HIR_FREE : map ? xr_hir_type_id(place->result) : 0;
    uint32_t count = node_at(t, node)->count;
    for (uint32_t i = 0; i + 1 < count && healthy(t); i += 2) {
        if (!child_of(t, node, i)) {
            const XrXirTypeNode *spread = xr_hir_pool_node(t->tree, infer_child(t, node, i + 1,
                key == HIR_FREE ? HIR_FREE : xr_hir_pool_pair(t->tree, XR_XIR_TYPE_MAP, key, value)));
            bool entries = spread && spread->kind == XR_XIR_TYPE_MAP;
            key = key != HIR_FREE ? key : entries ? xr_hir_type_id(spread->element) : 0;
            value = value != HIR_FREE ? value : entries ? xr_hir_type_id(spread->result) : 0;
            continue;
        }
        XrHirTypeId a = infer_child(t, node, i, key), b = infer_child(t, node, i + 1, value);
        if (value == HIR_FREE)
            value = keep_child(t, node, i + 1, b);
        key = key == HIR_FREE ? a : key;
    }
    if (!open)
        return map ? wanted : 0;
    return count ? xr_hir_pool_pair(t->tree, XR_XIR_TYPE_MAP, key, value) : 0;
}

static XrHirTypeId infer_index(HirTyper *t, XrHirId node) {
    XrHirTypeId object = infer_child(t, node, 0, HIR_FREE);
    XrHirId index = child_of(t, node, 1);
    const XrXirTypeNode *found = xr_hir_pool_node(t->tree, object);
    const XrXirTypeNode place = found ? *found : (XrXirTypeNode){0};
    if (place.kind == XR_XIR_TYPE_MAP) {
        (void)infer_child(t, node, 1, xr_hir_type_id(place.element));
        return xr_hir_type_id(place.result);
    }
    (void)infer_child(t, node, 1, object ? HIR_FREE : 0);
    if (place.kind == XR_XIR_TYPE_TUPLE) {
        HirInteger at = {0};
        return fixed_integer(t, index, 0, 0, &at) && at.value >= 0 && at.value < place.parameter_count ?
            xr_hir_type_id(place.parameters[at.value].type) : 0;
    }
    if (is_range(t, object))
        return range_element(t, object);
    switch (place.kind) {
    case XR_XIR_TYPE_ARRAY: case XR_XIR_TYPE_FIXED_ARRAY: case XR_XIR_TYPE_SLICE: case XR_XIR_TYPE_MUT_SLICE:
    case XR_XIR_TYPE_PTR: case XR_XIR_TYPE_MUT_PTR: return xr_hir_type_id(place.element);
    default: return 0;
    }
}

/* Named values of a struct or a variant. The fields were found by name. */
static XrHirTypeId infer_fields(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    const XrHirNode row = *node_at(t, node);
    XrHirId path = child_of(t, node, 0);
    const XrHirNode *named = node_at(t, path);
    XrHirTypeId type = 0;
    XrHirTypeId arguments[HIR_BINDER_LIMIT];
    uint32_t count = 0;
    if (named->kind == XR_HIR_NODE_SPECIALIZE) {
        count = type_arguments(t, named->data, arguments);
        named = node_at(t, child_of(t, path, 0));
    }
    if (named->kind == XR_HIR_NODE_REFERENCE) {
        XrHirDefId definition = subject_of(t, named->data);
        const XrHirDefinition *subject = def_at(t, definition);
        type = subject->kind == XR_HIR_DEF_VARIANT ? variant_type(t, path, definition, wanted) :
            applied_type(t, definition, arguments, count);
    } else if (named->kind == XR_HIR_NODE_TYPE_NAME) {
        type = written_type(t, named->data);
    } else {
        offer_members(t, path, 0);
        spell_member(t, path, 0);
    }
    HirBinder binder = declaration_binder(t, xr_hir_pool_definition(t->tree, type), type);
    for (uint32_t i = 1; i < row.count && healthy(t); ++i) {
        XrHirDefId field = row.data ? HIR_ROWS(MEMBERS, XrHirMemberName)[row.data - 1 + i - 1].target : 0;
        bool spread = node_at(t, child_of(t, node, i))->kind == XR_HIR_NODE_SPREAD;
        (void)infer_child(t, node, i, spread ? HIR_FREE :
            type && field ? substitute_with(t, value_type(t, field), &binder) : 0);
    }
    return type;
}

/* A place that is written has its declared type, whatever is known of its
 * value at this point. */
static XrHirTypeId infer_place(HirTyper *t, XrHirId node, uint32_t at) {
    XrHirId place = child_of(t, node, at);
    if (node_at(t, place)->kind == XR_HIR_NODE_REFERENCE)
        return set_type(t, place, value_type(t, node_at(t, place)->data));
    return infer_child(t, node, at, HIR_FREE);
}

static void visit_assign(HirTyper *t, XrHirId node) {
    XrHirTypeId type = infer_place(t, node, 0);
    XrHirId place = child_of(t, node, 0);
    (void)infer_child(t, node, 1, type);
    if (node_at(t, place)->kind == XR_HIR_NODE_REFERENCE)
        know_value(t, node_at(t, place)->data, child_of(t, node, 1));
}

static void visit_update(HirTyper *t, XrHirId node) {
    XrHirTypeId type = infer_place(t, node, 0);
    XrHirId combined = child_of(t, node, 1);
    (void)set_type(t, child_of(t, combined, 0), type);
    if (node_at(t, node)->flags & XR_HIR_FLAG_STEP) {
        (void)infer(t, child_of(t, combined, 1), type);
        (void)set_type(t, combined, type);
        return;
    }
    const HirOperator update = {.node = combined, .hint = type ? HIR_FREE : 0};
    (void)set_type(t, combined, leave_operator(t, &update, type));
    if (node_at(t, combined)->operator_call) leave_node(t, combined);
}

/* A started call gives a task of what the call returns and throws. */
static XrHirTypeId infer_go(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    const XrXirTypeNode *place = wanted == HIR_FREE ? NULL : xr_hir_pool_node(t->tree, wanted);
    XrHirId call = child_of(t, node, 0);
    t->started = call;
    t->let_out = 0;
    XrHirTypeId result = infer(t, call, place && place->kind == XR_XIR_TYPE_TASK ? xr_hir_type_id(place->element) :
        HIR_FREE), error = t->let_out;
    t->here.children = with_error(t, t->here.children, error);
    return result && error ? xr_hir_pool_add(t->tree, (XrXirTypeNode){.kind = XR_XIR_TYPE_TASK,
        .element = xr_hir_type_of(result), .result = xr_hir_type_of(error)}) : 0;
}

/* The place of the result guides a generic call that makes the task. */
static XrHirTypeId infer_await(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    const uint32_t many = XR_HIR_FLAG_ALL | XR_HIR_FLAG_ANY | XR_HIR_FLAG_ANY_SUCCESS;
    bool plain = !(node_at(t, node)->flags & many) && !child_of(t, node, 1) && !child_of(t, node, 2);
    XrHirTypeId task = infer_child(t, node, 0, plain ? awaited_place(t, wanted) : 0);
    infer_children(t, node, 1, 0);
    const XrXirTypeNode *found = xr_hir_pool_node(t->tree, task);
    const XrXirTypeNode waited = plain && found && found->kind == XR_XIR_TYPE_TASK ? *found : (XrXirTypeNode){0};
    throws(t, waited.kind ? xr_hir_type_id(waited.result) : 0);
    return waited.kind ? xr_hir_type_id(waited.element) : 0;
}

/* Errors inside do not leave a `try`. */
static XrHirTypeId infer_try(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    XrHirTypeId thrown = t->here.thrown;
    XrHirId last = last_inside(t, node);
    t->here.facts = without_writes(t, t->here.facts, node, last);
    bool asserts = node_at(t, node)->flags & XR_HIR_FLAG_ASSERT;
    XrHirTypeId type = asserts ? infer(t, child_of(t, node, 0), wanted) :
        infer_child(t, node, 0, digits_of(t, child_of(t, node, 0)) ? without_optional(t, wanted) : HIR_FREE);
    t->here.facts = without_writes(t, t->here.facts, node, last);
    t->here.thrown = thrown;
    return asserts || xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_NULLABLE) ? type : xr_hir_pool_optional(t->tree, type);
}

/* One element of a value that names take apart. */
static XrHirTypeId infer_project(HirTyper *t, XrHirId node) {
    const XrXirTypeNode *whole = xr_hir_pool_node(t->tree, infer_child(t, node, 0, HIR_FREE));
    uint32_t at = node_at(t, node)->data;
    if (whole && whole->kind == XR_XIR_TYPE_TUPLE)
        return at < whole->parameter_count ? xr_hir_type_id(whole->parameters[at].type) : 0;
    return whole && whole->kind == XR_XIR_TYPE_ARRAY ? xr_hir_type_id(whole->element) : 0;
}

/* `Channel(capacity)` where the place says what travels through it. */
static XrHirTypeId infer_channel(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    (void)infer_child(t, node, 0, scalar(XR_XIR_I64));
    const XrXirTypeNode *ends = wanted == HIR_FREE ? NULL : xr_hir_pool_node(t->tree, wanted);
    return ends && ends->kind == XR_XIR_TYPE_TUPLE && ends->parameter_count == 2 &&
        xr_hir_pool_is(t->tree, xr_hir_type_id(ends->parameters[0].type), XR_XIR_TYPE_SENDER) ? wanted : 0;
}

/* Whether a value computed by the compiler can have this type. Any other place
 * tells the expression nothing. */
static bool is_constant_type(HirTyper *t, XrHirTypeId type, uint32_t depth) {
    const XrXirTypeNode *node = xr_hir_pool_node(t->tree, type);
    if (!node)
        return type && !is_scalar(type, XR_XIR_JSON_VALUE) && !is_scalar(type, XR_XIR_ERROR) &&
            !is_scalar(type, XR_XIR_NEVER) && !is_scalar(type, XR_XIR_BUFFER_STORAGE);
    if (depth > HIR_BINDER_LIMIT || node->kind == XR_XIR_TYPE_FIXED_ARRAY)
        return true;
    if (node->kind == XR_XIR_TYPE_NULLABLE || node->kind == XR_XIR_TYPE_ARRAY)
        return is_constant_type(t, xr_hir_type_id(node->element), depth + 1);
    if (node->kind == XR_XIR_TYPE_NOMINAL)
        return def_at(t, xr_hir_pool_definition(t->tree, type))->kind != XR_HIR_DEF_CLASS;
    for (uint32_t i = 0; node->kind == XR_XIR_TYPE_TUPLE && i < node->parameter_count; ++i)
        if (!is_constant_type(t, xr_hir_type_id(node->parameters[i].type), depth + 1))
            return false;
    return node->kind == XR_XIR_TYPE_TUPLE;
}

/* The expression is a function of its own, so nothing is known inside. */
static XrHirTypeId infer_comptime(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    HirPlace outer = t->here;
    t->here.facts = 0;
    t->here.ended = false;
    XrHirTypeId type = infer_tail(t, node, 0, wanted != HIR_FREE && !is_constant_type(t, wanted, 0) ?
        HIR_FREE : wanted);
    t->here = outer;
    return type;
}

/* Part of a sequence is a view of it, shared or not as its place asks. */
static XrHirTypeId infer_slice(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    (void)infer_child(t, node, 0, HIR_FREE);
    infer_children(t, node, 1, scalar(XR_XIR_I64));
    wanted = without_optional(t, wanted);
    return wanted != HIR_FREE && (xr_hir_pool_is(t->tree, wanted, XR_XIR_TYPE_SLICE) ||
        xr_hir_pool_is(t->tree, wanted, XR_XIR_TYPE_MUT_SLICE)) ? wanted : 0;
}

/* A copy of a view owns its elements. */
static XrHirTypeId infer_copy(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    XrHirId value = child_of(t, node, 0);
    if (node_at(t, value)->kind == XR_HIR_NODE_SLICE) {
        XrHirTypeId source = infer_child(t, value, 0, HIR_FREE);
        infer_children(t, value, 1, scalar(XR_XIR_I64));
        XrHirTypeId element = has_elements(t, source) ? xr_hir_pool_element(t->tree, source) : 0;
        (void)set_type(t, value, xr_hir_pool_of(t->tree, XR_XIR_TYPE_SLICE, element));
        return array_of(t, element);
    }
    XrHirTypeId type = infer(t, value, HIR_FREE);
    if (xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_SLICE) || xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_MUT_SLICE))
        return array_of(t, xr_hir_pool_element(t->tree, type));
    return place_child(t, node, 0, type, wanted);
}

static XrHirTypeId infer_kind(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    const XrHirNode row = *node_at(t, node);
    switch ((XrHirNodeKind)row.kind) {
    case XR_HIR_NODE_NULL:
        return wanted != HIR_FREE && (xr_hir_pool_is(t->tree, wanted, XR_XIR_TYPE_NULLABLE) ||
            is_scalar(wanted, XR_XIR_JSON_VALUE)) ? wanted : 0;
    case XR_HIR_NODE_BOOL: return scalar(XR_XIR_BOOL);
    case XR_HIR_NODE_INT: return literal_type(t, false, wanted);
    case XR_HIR_NODE_FLOAT: return literal_type(t, true, wanted);
    case XR_HIR_NODE_DURATION:
        return nominal_type(t, HIR_ROWS(LITERALS, XrHirLiteralValue)[row.data - 1].made, NULL, 0);
    case XR_HIR_NODE_RUNE: return scalar(XR_XIR_RUNE);
    case XR_HIR_NODE_STRING: return scalar(XR_XIR_STRING);
    case XR_HIR_NODE_CONCAT: case XR_HIR_NODE_FORMAT:
        infer_children(t, node, 0, HIR_FREE);
        if (row.kind == XR_HIR_NODE_FORMAT)
            shows_children(t, node, 0);
        return scalar(XR_XIR_STRING);
    case XR_HIR_NODE_BINARY: case XR_HIR_NODE_LOGICAL: return infer_operators(t, node, wanted);
    case XR_HIR_NODE_UNARY: return infer_unary(t, node, wanted);
    case XR_HIR_NODE_CONDITIONAL: return infer_conditional(t, node, wanted);
    case XR_HIR_NODE_OPTIONAL_FORCE: return infer_force(t, node);
    case XR_HIR_NODE_OPTIONAL_ELSE: return infer_else(t, node, wanted);
    case XR_HIR_NODE_OPTIONAL_SCOPE: return infer_scope(t, node);
    case XR_HIR_NODE_OPTIONAL_BIND: {
        XrHirTypeId type = infer_child(t, node, 0, HIR_FREE);
        return xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_NULLABLE) ? xr_hir_pool_element(t->tree, type) : type;
    }
    case XR_HIR_NODE_CAST: {
        /* Digits too large for i64 are read as u64 before they are cast. */
        const XrHirNode *value = node_at(t, child_of(t, node, 0));
        bool large = value->kind == XR_HIR_NODE_INT &&
            HIR_ROWS(LITERALS, XrHirLiteralValue)[value->data - 1].bits > INT64_MAX;
        (void)infer_child(t, node, 0, large ? scalar(XR_XIR_U64) : HIR_FREE);
        return written_type(t, row.data);
    }
    case XR_HIR_NODE_TYPE_TEST: {
        XrHirId read = child_of(t, node, 0);
        (void)infer_child(t, node, 0, HIR_FREE);
        set_outcomes(t, node, test_member(t, read, written_type(t, row.data)));
        return scalar(XR_XIR_BOOL);
    }
    case XR_HIR_NODE_RANGE: {
        const XrHirTypeId element = infer_ends(t, node, range_element(t, without_optional(t, wanted)));
        return element ? prelude_type(t, "Range", &element, 1) : 0;
    }
    case XR_HIR_NODE_REFERENCE: return infer_reference(t, node, wanted);
    case XR_HIR_NODE_THIS: return value_type(t, row.data);
    case XR_HIR_NODE_FIELD: {
        XrHirTypeId type = infer_field(t, node);
        if (!type)
            spell_member(t, node, node_at(t, child_of(t, node, 0))->type);
        const XrHirMemberName *member = member_row(t, node);
        return member && def_at(t, member->target)->kind == XR_HIR_DEF_METHOD ? named_function(t, type, wanted) : type;
    }
    case XR_HIR_NODE_INDEX: return infer_index(t, node);
    case XR_HIR_NODE_CALL: return infer_call(t, node, wanted);
    case XR_HIR_NODE_ARRAY: return infer_array(t, node, wanted);
    case XR_HIR_NODE_ARRAY_REPEAT: return infer_repeat(t, node, wanted);
    case XR_HIR_NODE_SPREAD: return infer_child(t, node, 0, wanted);
    case XR_HIR_NODE_COMPTIME: return infer_comptime(t, node, wanted);
    case XR_HIR_NODE_REGEX: return infer_regex(t, node);
    case XR_HIR_NODE_BYTES: {
        const XrHirLiteralValue bytes = HIR_ROWS(LITERALS, XrHirLiteralValue)[row.data - 1];
        int64_t length = bytes.text ? HIR_ROWS(TEXTS, XrHirText)[bytes.text - 1].length : 0;
        return fixed_type(t, scalar(XR_XIR_U8), length + (bytes.flags & XR_HIR_LITERAL_NUL_TERMINATED ? 1 : 0));
    }
    case XR_HIR_NODE_SPECIALIZE: return infer_specialize(t, node, wanted);
    case XR_HIR_NODE_CHANNEL: return infer_channel(t, node, wanted);
    case XR_HIR_NODE_TUPLE: return infer_tuple(t, node, wanted);
    case XR_HIR_NODE_MAP: return infer_map(t, node, wanted);
    case XR_HIR_NODE_AGGREGATE: case XR_HIR_NODE_VARIANT: return infer_fields(t, node, wanted);
    case XR_HIR_NODE_SLICE: return infer_slice(t, node, wanted);
    case XR_HIR_NODE_COPY: return infer_copy(t, node, wanted);
    case XR_HIR_NODE_GO: return infer_go(t, node, wanted);
    case XR_HIR_NODE_AWAIT: return infer_await(t, node, wanted);
    case XR_HIR_NODE_TYPE_NAME: case XR_HIR_NODE_SUPER: case XR_HIR_NODE_CONVERT: return 0;
    case XR_HIR_NODE_HELD: return node_at(t, child_of(t, row.data, 0))->type;
    case XR_HIR_NODE_PROJECT: return infer_project(t, node);
    case XR_HIR_NODE_CLOSURE: return infer_closure(t, node, wanted);
    case XR_HIR_NODE_MATCH: return infer_match(t, node, wanted);
    case XR_HIR_NODE_UNSAFE: return infer_tail(t, node, 0, wanted);
    case XR_HIR_NODE_MOVE: return infer_child(t, node, 0, HIR_FREE);
    case XR_HIR_NODE_TRY: return infer_try(t, node, wanted);
    default:
        infer_children(t, node, 0, 0);
        return 0;
    }
}

static XrHirTypeId infer(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    if (!node || !healthy(t))
        return 0;
    if (xr_hir_node_kind_class(node_at(t, node)->kind) != XR_HIR_CLASS_EXPRESSION) {
        visit(t, node);
        return 0;
    }
    if (++t->polled % HIR_INFER_POLL == 0 && t->control)
        fail(t, xr_compile_request_control_poll(t->control));
    if (++t->depth > HIR_INFER_DEPTH)
        fail(t, XR_COMPILE_RESOURCE_OVERFLOW);
    XrHirTypeId type = healthy(t) ? infer_kind(t, node, wanted) : 0;
    --t->depth;
    (void)set_type(t, node, type);
    leave_node(t, node);
    return type;
}
