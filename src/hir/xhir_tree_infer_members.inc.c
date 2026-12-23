/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_members.inc.c - Members of a value and the calls that use them
 *
 * KEY CONCEPT:
 *   A declared type finds its members by name, its own before those of its
 *   base. A built-in type has the members its native declaration lists.
 */

/* ---- Built-in members ---- */

static const XrNativeTypeDeclaration *native_of(HirTyper *t, XrHirTypeId type) {
    static const struct { uint8_t kind, id; } kinds[] = {
        {XR_XIR_TYPE_ARRAY, XR_NATIVE_DECLARATION_ARRAY}, {XR_XIR_TYPE_MAP, XR_NATIVE_DECLARATION_MAP},
        {XR_XIR_TYPE_SET, XR_NATIVE_DECLARATION_SET}, {XR_XIR_TYPE_ATOMIC, XR_NATIVE_DECLARATION_ATOMIC},
        {XR_XIR_TYPE_ITERATOR, XR_NATIVE_DECLARATION_ITERATOR}, {XR_XIR_TYPE_SENDER, XR_NATIVE_DECLARATION_SENDER},
        {XR_XIR_TYPE_RECEIVER, XR_NATIVE_DECLARATION_RECEIVER},
    };
    const XrXirTypeNode *node = xr_hir_pool_node(t->tree, type);
    uint32_t id = 0;
    for (size_t i = 0; node && i < sizeof(kinds) / sizeof(*kinds); ++i)
        if (kinds[i].kind == node->kind)
            id = kinds[i].id;
    if (node && node->kind == XR_XIR_TYPE_TASK)
        id = node->flags & XR_XIR_TASK_THREAD ? XR_NATIVE_DECLARATION_THREAD : XR_NATIVE_DECLARATION_TASK;
    if (type && !node) {
        XrXirType plain = xr_hir_type_of(type);
        id = plain == XR_XIR_STRING ? XR_NATIVE_DECLARATION_STRING :
            plain == XR_XIR_BOOL ? XR_NATIVE_DECLARATION_BOOLEAN :
            plain == XR_XIR_RUNE ? XR_NATIVE_DECLARATION_RUNE : xr_xir_type_is_integer(plain) ?
            XR_NATIVE_DECLARATION_INTEGER : xr_xir_float_bits(plain) ? XR_NATIVE_DECLARATION_FLOAT : 0;
    }
    return id ? xr_native_declaration_by_id(id) : NULL;
}

/* The member of a value of a built-in type, which `member` then names. */
static const XrNativeMemberDeclaration *native_member(HirTyper *t, XrHirTypeId type, XrHirMemberName *member) {
    const XrNativeTypeDeclaration *native = native_of(t, type);
    const XrNativeMemberDeclaration *found =
        native ? xr_native_declaration_member(native, text_at(t, member->name)) : NULL;
    if (!found || !found->is_public || found->is_static)
        return NULL;
    member->native_type = native->id;
    member->native = found->id;
    return found;
}

static XrHirTypeId array_of(HirTyper *t, XrHirTypeId element) {
    return xr_hir_pool_of(t->tree, XR_XIR_TYPE_ARRAY, element);
}

/* What a native declaration writes, for this receiver. */
static XrHirTypeId term_type(HirTyper *t, XrHirTypeId self, XrNativeTypeTerm term) {
    const XrXirTypeNode *node = xr_hir_pool_node(t->tree, self);
    XrHirTypeId element = node ? xr_hir_type_id(node->element) : 0, value = node ? xr_hir_type_id(node->result) : 0;
    switch (term) {
    case XR_NATIVE_TERM_UNIT: return scalar(XR_XIR_UNIT);
    case XR_NATIVE_TERM_I64: return scalar(XR_XIR_I64);
    case XR_NATIVE_TERM_F64: return scalar(XR_XIR_F64);
    case XR_NATIVE_TERM_U32: return scalar(XR_XIR_U32);
    case XR_NATIVE_TERM_BOOL: return scalar(XR_XIR_BOOL);
    case XR_NATIVE_TERM_RUNE: return scalar(XR_XIR_RUNE);
    case XR_NATIVE_TERM_STRING: return scalar(XR_XIR_STRING);
    case XR_NATIVE_TERM_SELF: return self;
    case XR_NATIVE_TERM_ELEMENT: case XR_NATIVE_TERM_KEY: case XR_NATIVE_TERM_TASK_ELEMENT: return element;
    case XR_NATIVE_TERM_VALUE: return value;
    case XR_NATIVE_TERM_NULLABLE_SELF: return xr_hir_pool_optional(t->tree, self);
    case XR_NATIVE_TERM_NULLABLE_ELEMENT: return xr_hir_pool_optional(t->tree, element);
    case XR_NATIVE_TERM_NULLABLE_VALUE: return xr_hir_pool_optional(t->tree, value);
    case XR_NATIVE_TERM_NULLABLE_I64: return xr_hir_pool_optional(t->tree, scalar(XR_XIR_I64));
    case XR_NATIVE_TERM_NULLABLE_F64: return xr_hir_pool_optional(t->tree, scalar(XR_XIR_F64));
    case XR_NATIVE_TERM_NULLABLE_BOOL: return xr_hir_pool_optional(t->tree, scalar(XR_XIR_BOOL));
    case XR_NATIVE_TERM_ARRAY_ELEMENT: case XR_NATIVE_TERM_ARRAY_KEY: return array_of(t, element);
    case XR_NATIVE_TERM_ARRAY_VALUE: return array_of(t, value);
    case XR_NATIVE_TERM_ARRAY_U8: return array_of(t, scalar(XR_XIR_U8));
    case XR_NATIVE_TERM_ARRAY_STRING: return array_of(t, scalar(XR_XIR_STRING));
    case XR_NATIVE_TERM_ARRAY_KEY_VALUE: return array_of(t, pair_type(t, element, value));
    case XR_NATIVE_TERM_ARRAY_INDEX_ELEMENT: return array_of(t, pair_type(t, scalar(XR_XIR_I64), element));
    case XR_NATIVE_TERM_TUPLE_ELEMENT_BOOL: return pair_type(t, element, scalar(XR_XIR_BOOL));
    case XR_NATIVE_TERM_SELF_OVERFLOW: return pair_type(t, self, scalar(XR_XIR_BOOL));
    case XR_NATIVE_TERM_SET_ELEMENT: return xr_hir_pool_of(t->tree, XR_XIR_TYPE_SET, element);
    case XR_NATIVE_TERM_SLICE_U8: return xr_hir_pool_of(t->tree, XR_XIR_TYPE_SLICE, scalar(XR_XIR_U8));
    case XR_NATIVE_TERM_MUT_SLICE_U8: return xr_hir_pool_of(t->tree, XR_XIR_TYPE_MUT_SLICE, scalar(XR_XIR_U8));
    case XR_NATIVE_TERM_PTR_U8: return xr_hir_pool_of(t->tree, XR_XIR_TYPE_PTR, scalar(XR_XIR_U8));
    case XR_NATIVE_TERM_MUT_PTR_U8: return xr_hir_pool_of(t->tree, XR_XIR_TYPE_MUT_PTR, scalar(XR_XIR_U8));
    case XR_NATIVE_TERM_ATOMIC_BOOL: return xr_hir_pool_of(t->tree, XR_XIR_TYPE_ATOMIC, scalar(XR_XIR_BOOL));
    case XR_NATIVE_TERM_BUFFER_STORAGE: return scalar(XR_XIR_BUFFER_STORAGE);
    case XR_NATIVE_TERM_NULLABLE_PTR_U8:
        return xr_hir_pool_optional(t->tree, xr_hir_pool_of(t->tree, XR_XIR_TYPE_PTR, scalar(XR_XIR_U8)));
    case XR_NATIVE_TERM_ITERATOR_RUNE:
        return xr_hir_pool_pair(t->tree, XR_XIR_TYPE_ITERATOR, scalar(XR_XIR_RUNE), scalar(XR_XIR_NEVER));
    case XR_NATIVE_TERM_ORDERING: return prelude_type(t, "Ordering", NULL, 0);
    case XR_NATIVE_TERM_SEND_RESULT: return prelude_type(t, "SendResult", NULL, 0);
    case XR_NATIVE_TERM_RECV_ELEMENT: return prelude_type(t, "Recv", &element, 1);
    case XR_NATIVE_TERM_PATH: return prelude_type(t, "Path", NULL, 0);
    case XR_NATIVE_TERM_TASK_RESULT: case XR_NATIVE_TERM_NULLABLE_TASK_RESULT: {
        XrHirTypeId arguments[] = {element, value};
        XrHirTypeId result = prelude_type(t, "TaskResult", arguments, 2);
        return term == XR_NATIVE_TERM_TASK_RESULT ? result : xr_hir_pool_optional(t->tree, result);
    }
    default: return 0;
    }
}

/* ---- Declared members ---- */

/* The member `name` of a type or of the nearest base that has it. */
static XrHirDefId find_member(HirTyper *t, XrHirDefId owner, XrHirTextId name) {
    for (uint32_t step = 0; owner && step < XR_HIR_LINK_LIMIT; ++step, owner = base_of(t, owner)) {
        XrHirDefId found = xr_hir_tree_name_find(t->tree, owner, name);
        if (found)
            return found;
    }
    return 0;
}

/* Fills in the arguments a type gives the declaration it is made of. */
static void apply_arguments(HirTyper *t, HirBinder *binder, XrHirTypeId type) {
    const XrXirTypeNode *node = xr_hir_pool_node(t->tree, type);
    uint32_t first = outer_parameters(t, xr_hir_pool_definition(t->tree, type));
    for (uint32_t i = 0; node && i < node->nominal.argument_count && first + i < binder->count; ++i)
        binder->with[first + i] = xr_hir_type_id(node->nominal.arguments[i]);
}

/* What the type parameters of a declaration stand for in this type of it. */
static HirBinder declaration_binder(HirTyper *t, XrHirDefId owner, XrHirTypeId type) {
    HirBinder binder = binder_for(t, owner);
    apply_arguments(t, &binder, type);
    return binder;
}

/* The same for one of its members. Only a type without parameters can extend
 * another, so a member found in a base needs nothing. */
static HirBinder member_binder(HirTyper *t, XrHirDefId member, XrHirTypeId receiver) {
    HirBinder binder = binder_for(t, member);
    if (xr_hir_pool_definition(t->tree, receiver) == def_at(t, member)->parent)
        apply_arguments(t, &binder, receiver);
    return binder;
}

/* The type written before the dot of a member that belongs to the type. */
static XrHirTypeId qualifier_type(HirTyper *t, XrHirId node) {
    const XrHirNode qualifier = *node_at(t, child_of(t, node, 0));
    XrHirTypeId arguments[HIR_BINDER_LIMIT];
    if (qualifier.kind == XR_HIR_NODE_TYPE_NAME)
        return written_type(t, qualifier.data);
    if (qualifier.kind != XR_HIR_NODE_SPECIALIZE)
        return 0;
    uint32_t count = type_arguments(t, qualifier.data, arguments);
    return applied_type(t, subject_of(t, node_at(t, child_of(t, child_of(t, node, 0), 0))->data), arguments, count);
}

/* The type parameters of the type are solved with those of the call unless it
 * is written with arguments or the call stands inside of it. */
static HirBinder static_binder(HirTyper *t, XrHirId callee, XrHirDefId callable) {
    HirBinder binder = binder_for(t, callable);
    XrHirDefId owner = def_at(t, callable)->parent, around = t->here.owner;
    if (def_at(t, callable)->kind != XR_HIR_DEF_METHOD || !own_parameters(t, owner))
        return binder;
    XrHirTypeId type = qualifier_type(t, callee);
    if (type) {
        apply_arguments(t, &binder, type);
        return binder;
    }
    while (around && around != owner)
        around = def_at(t, around)->parent;
    for (uint32_t i = outer_parameters(t, owner); !around && i < outer_parameters(t, callable); ++i)
        binder.with[i] = 0;
    return binder;
}

static XrHirTypeId function_type(HirTyper *t, XrHirDefId callable);
static XrHirTypeId json_value(HirTyper *t, XrHirTextId name);
static XrHirDefId named_builtin(HirTyper *t, XrHirId node);

static XrHirTypeId member_type(HirTyper *t, XrHirDefId member, XrHirTypeId receiver) {
    const XrHirDefinition *row = def_at(t, member);
    HirBinder binder = member_binder(t, member, receiver);
    if (row->kind == XR_HIR_DEF_FIELD || row->kind == XR_HIR_DEF_PROPERTY)
        return substitute_with(t, value_type(t, member), &binder);
    if (row->kind == XR_HIR_DEF_METHOD)
        return substitute_with(t, row->flags & XR_HIR_DEF_GETTER ? result_of(t, member) : function_type(t, member),
            &binder);
    return 0;
}

static XrHirMemberName *member_row(HirTyper *t, XrHirId node) {
    uint32_t row = node_at(t, node)->member;
    return row ? HIR_ROWS(MEMBERS, XrHirMemberName) + row - 1 : NULL;
}

/* A property may run code, and that may throw. */
static void reads_member(HirTyper *t, XrHirDefId member, XrHirTypeId receiver) {
    if (!(def_at(t, member)->flags & XR_HIR_DEF_GETTER))
        return;
    HirBinder binder = member_binder(t, member, receiver);
    throws(t, substitute_with(t, error_of(t, member), &binder));
}

/* `object.name` once the object has a type. */
static XrHirTypeId infer_field(HirTyper *t, XrHirId node) {
    XrHirTypeId object = infer_child(t, node, 0, HIR_FREE);
    XrHirMemberName *member = member_row(t, node);
    XrHirDefId owner = xr_hir_pool_definition(t->tree, object);
    if (member && names(t, def_at(t, named_builtin(t, child_of(t, node, 0)))->name, "JSON"))
        return json_value(t, member->name);
    if (!object || !member)
        return 0;
    if (!owner) {
        const XrNativeMemberDeclaration *native = native_member(t, object, member);
        HirBinder binder;
        XrHirDefId required = xr_xir_type_is_parameter(xr_hir_type_of(object)) ?
            constrained_member(t, object, member->name, &binder) : 0;
        member->target = required;
        return required ? substitute_with(t, function_type(t, required), &binder) :
            native && !native->is_method ? term_type(t, object, native->result) : 0;
    }
    XrHirDefId found = find_member(t, owner, member->name);
    member->target = found;
    reads_member(t, found, object);
    if (!found && def_at(t, owner)->kind == XR_HIR_DEF_ENUM)
        return names(t, member->name, "ordinal") ? scalar(XR_XIR_I64) :
            names(t, member->name, "name") ? scalar(XR_XIR_STRING) : 0;
    return found ? member_type(t, found, object) : 0;
}

/* ---- Calls ---- */

/* The parameter an argument names, or how many there are. */
static uint32_t named_parameter(HirTyper *t, const HirParameters *parameters, XrHirTextId label) {
    uint32_t at = 0;
    while (at < parameters->count && !parameter_is_named(t, parameters, at, label))
        ++at;
    return at;
}

/* Gives every piece its parameter. False when the call does not fit. */
static bool bind_pieces(HirTyper *t, const HirPieces *pieces, const HirParameters *parameters,
    XrHirArgument *arguments, uint32_t count) {
    uint32_t next = 0, at = pieces->first, end = at + pieces->count;
    uint32_t fixed = parameters->count - parameters->rest;
    bool named = false;
    for (uint32_t a = 0; a < count; ++a) {
        if (arguments[a].label) {
            uint32_t p = named_parameter(t, parameters, arguments[a].label);
            bool spreads = node_at(t, child_of(t, pieces->node, pieces->from + a))->kind == XR_HIR_NODE_SPREAD;
            if (spreads || p >= fixed || p < next)
                return false;
            for (uint32_t before = 0; before < a; ++before)
                if (arguments[before].label == arguments[a].label)
                    return false;
            named = true;
            piece_at(t, at++)->parameter = arguments[a].parameter = p + 1;
            continue;
        }
        if (named)
            return false;
        for (; at < end && piece_at(t, at)->argument == a; ++at) {
            HirPiece *piece = piece_at(t, at);
            uint32_t p = next < fixed && !piece->whole ? next++ : fixed;
            if (p >= parameters->count || (piece->whole && at + 1 != end))
                return false;
            piece->parameter = p + 1;
            if (!arguments[a].parameter)
                arguments[a].parameter = p + 1;
        }
    }
    for (uint32_t p = next; p < fixed; ++p) {
        bool given = parameter_has_default(t, parameters, p);
        for (uint32_t a = 0; a < count && !given; ++a)
            given = arguments[a].parameter == p + 1;
        if (!given)
            return false;
    }
    return true;
}

/* Notes which parameter each argument of a call fills. */
static bool bind_arguments(HirTyper *t, const HirPieces *pieces, const HirParameters *parameters) {
    const XrHirNode row = *node_at(t, pieces->node);
    XrHirCall *call = &HIR_ROWS(CALLS, XrHirCall)[row.data - 1];
    XrHirArgument *arguments = row.count > 1 ? HIR_ROWS(ARGUMENTS, XrHirArgument) + call->first_argument : NULL;
    call->fits = pieces->known && bind_pieces(t, pieces, parameters, arguments, row.count - 1);
    for (uint32_t a = 0; !call->fits && a + 1 < row.count; ++a)
        arguments[a].parameter = 0;
    for (uint32_t i = pieces->first; !call->fits && i < pieces->first + pieces->count; ++i)
        piece_at(t, i)->parameter = 0;
    return call->fits;
}

/* `callable` is what the call runs. Each piece then knows what the declaration
 * asks for in its place. */
static void bind_call(HirTyper *t, XrHirId node, XrHirDefId callable, const HirPieces *pieces) {
    HIR_ROWS(CALLS, XrHirCall)[node_at(t, node)->data - 1].callable = callable;
    if (!callable || !healthy(t))
        return;
    HirParameters parameters = parameters_of(t, callable);
    bool fits = bind_arguments(t, pieces, &parameters);
    for (uint32_t i = pieces->first; fits && i < pieces->first + pieces->count; ++i) {
        parameters = parameters_of(t, callable);
        const HirPiece piece = *piece_at(t, i);
        XrHirTypeId type = value_type(t, node_at(t, parameters.nodes[piece.parameter - 1])->data);
        piece_at(t, i)->formal = parameters.rest && piece.parameter == parameters.count && !piece.whole ?
            xr_hir_pool_element(t->tree, type) : type;
    }
}

/* The same for a function that is built in. */
static HirPieces open_listed(HirTyper *t, XrHirId node, const HirListed *listed) {
    HirPieces pieces = open_pieces(t, node, 1);
    HirParameters parameters = {.listed = listed, .count = listed->count, .rest = listed->rest};
    bool fits = healthy(t) && bind_arguments(t, &pieces, &parameters);
    for (uint32_t i = pieces.first; fits && i < pieces.first + pieces.count; ++i) {
        const HirPiece piece = *piece_at(t, i);
        XrHirTypeId type = listed->types[piece.parameter - 1];
        piece_at(t, i)->formal = piece.whole && type != HIR_FREE ? array_of(t, type) : type;
    }
    return pieces;
}

/* Reads the arguments of a built-in function and gives the type of the one for
 * the parameter `which`, or zero. */
static XrHirTypeId read_listed(HirTyper *t, XrHirId node, const HirListed *listed, uint32_t which) {
    HirPieces pieces = open_listed(t, node, listed);
    XrHirTypeId found = 0;
    for (uint32_t i = pieces.first; i < pieces.first + pieces.count && healthy(t); ++i) {
        XrHirTypeId type = place_piece(t, &pieces, i, piece_at(t, i)->formal);
        if (piece_at(t, i)->parameter == which + 1)
            found = type;
    }
    close_pieces(t, &pieces);
    return found;
}

/* Reads the arguments of a call that tells them nothing, or the same type each. */
static void infer_arguments(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    HirPieces pieces = open_pieces(t, node, 1);
    for (uint32_t i = 0; i < pieces.count && healthy(t); ++i)
        (void)place_piece(t, &pieces, pieces.first + i, wanted);
    close_pieces(t, &pieces);
}

static bool json_is_generic(HirTyper *t, XrHirTextId name);

#include "xhir_tree_infer_solve.inc.c"

/* What the default values throw that this call leaves to the declaration. */
static XrHirTypeId defaults_error(HirTyper *t, XrHirDefId callable, const HirPieces *pieces) {
    XrHirTypeId error = scalar(XR_XIR_NEVER);
    for (uint32_t p = 0; p < parameters_of(t, callable).count; ++p) {
        bool given = false;
        for (uint32_t i = pieces->first; i < pieces->first + pieces->count && !given; ++i)
            given = piece_at(t, i)->parameter == p + 1;
        if (!given)
            error = with_error(t, error, initial_error(t, node_at(t, parameters_of(t, callable).nodes[p])->data));
    }
    return error;
}

/* Gives the call what it runs and types its arguments. */
static XrHirTypeId call_declared(HirTyper *t, XrHirId node, XrHirDefId callable, HirBinder *binder,
    XrHirTypeId wanted) {
    const XrHirCall call = HIR_ROWS(CALLS, XrHirCall)[node_at(t, node)->data - 1];
    XrHirTypeId written[HIR_BINDER_LIMIT];
    const XrHirNode *callee = node_at(t, child_of(t, node, 0));
    bool named_type = call.form == XR_HIR_CALL_DIRECT && callee->kind == XR_HIR_NODE_TYPE_NAME;
    uint32_t count = type_arguments(t, named_type ? callee->data : call.arguments, written);
    uint32_t own = own_parameters(t, callable);
    for (uint32_t i = 0; i < count && count == own && binder->count >= own; ++i)
        binder->with[binder->count - own + i] = written[i];
    HirPieces pieces = open_pieces(t, node, 1);
    bind_call(t, node, callable, &pieces);
    if (!settled(binder))
        solve_pieces(t, &pieces, binder, result_of(t, callable), wanted);
    else
        for (uint32_t i = pieces.first; i < pieces.first + pieces.count && healthy(t); ++i)
            (void)place_piece(t, &pieces, i, substitute_with(t, piece_at(t, i)->formal, binder));
    XrHirTypeId error = substitute_with(t, error_of(t, callable), binder);
    if (HIR_ROWS(CALLS, XrHirCall)[node_at(t, node)->data - 1].fits)
        error = with_error(t, error, substitute_with(t, defaults_error(t, callable, &pieces), binder));
    close_pieces(t, &pieces);
    t->raised = error;
    return substitute_with(t, result_of(t, callable), binder);
}

static XrHirTypeId call_value(HirTyper *t, XrHirId node, XrHirTypeId callee);
static XrHirTypeId call_native(HirTyper *t, XrHirId node, XrHirTypeId self, const XrNativeMemberDeclaration *member);
static XrHirTypeId call_on_pointer(HirTyper *t, XrHirId node, XrHirTypeId self, XrHirTextId name);
static XrHirTypeId call_static(HirTyper *t, XrHirId node, XrHirDefId owner, XrHirTypeId wanted);
static XrHirTypeId call_built(HirTyper *t, XrHirId node, XrHirDefId target, XrHirTypeId type, XrHirTypeId wanted);

/* `object.name(...)` */
static XrHirTypeId call_method(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    XrHirId callee = child_of(t, node, 0);
    XrHirDefId builtin = named_builtin(t, child_of(t, callee, 0));
    if (builtin && member_row(t, callee))
        return call_static(t, node, builtin, wanted);
    XrHirTypeId object = infer_child(t, callee, 0, HIR_FREE);
    XrHirMemberName *member = member_row(t, callee);
    XrHirDefId owner = xr_hir_pool_definition(t->tree, object);
    XrHirDefId found = owner && member ? find_member(t, owner, member->name) : 0;
    if (found)
        member->target = found;
    if (def_at(t, found)->kind == XR_HIR_DEF_METHOD && !(def_at(t, found)->flags & XR_HIR_DEF_GETTER)) {
        HirBinder binder = member_binder(t, found, object);
        return call_declared(t, node, found, &binder, wanted);
    }
    if (found) {
        XrHirTypeId held = set_type(t, callee, member_type(t, found, object));
        reads_member(t, found, object);
        return call_value(t, node, held);
    }
    HirBinder required;
    found = !owner && member && xr_xir_type_is_parameter(xr_hir_type_of(object)) ?
        constrained_member(t, object, member->name, &required) : 0;
    if (found) {
        member->target = found;
        return call_declared(t, node, found, &required, wanted);
    }
    const XrNativeMemberDeclaration *native = !owner && member ? native_member(t, object, member) : NULL;
    if (native && native->is_method)
        return call_native(t, node, object, native);
    if (xr_hir_pool_is(t->tree, object, XR_XIR_TYPE_PTR) || xr_hir_pool_is(t->tree, object, XR_XIR_TYPE_MUT_PTR))
        return call_on_pointer(t, node, object, member ? member->name : 0);
    if (!found && def_at(t, owner)->kind == XR_HIR_DEF_ENUM && names(t, member->name, "toString") &&
        node_at(t, node)->count == 1) {
        t->raised = scalar(XR_XIR_NEVER);
        return scalar(XR_XIR_STRING);
    }
    infer_arguments(t, node, 0);
    return 0;
}

/* `Type(...)` runs the `init` of the type, when it has one. */
/* An object without `init` throws what the initial values of its fields do. */
static XrHirTypeId implicit_error(HirTyper *t, XrHirDefId type) {
    XrHirTypeId error = scalar(XR_XIR_NEVER);
    for (uint32_t step = 0; type && step < XR_HIR_LINK_LIMIT; ++step, type = base_of(t, type)) {
        XrHirDefId callable = step ? member_to_run(t, type, 0) : 0;
        if (callable)
            return with_error(t, error, error_of(t, callable));
        for (XrHirDefId at = def_at(t, type)->first; at; at = def_at(t, at)->next)
            if (def_at(t, at)->kind == XR_HIR_DEF_FIELD && !(def_at(t, at)->flags & XR_HIR_DEF_STATIC))
                error = with_error(t, error, initial_error(t, at));
    }
    return error;
}

static XrHirTypeId call_construct(HirTyper *t, XrHirId node, XrHirDefId target, XrHirTypeId wanted) {
    XrHirId callee = child_of(t, node, 0);
    const XrHirCall call = HIR_ROWS(CALLS, XrHirCall)[node_at(t, node)->data - 1];
    XrHirTypeId arguments[HIR_BINDER_LIMIT];
    uint32_t count = type_arguments(t, call.arguments, arguments);
    XrHirTypeId type = node_at(t, callee)->kind == XR_HIR_NODE_TYPE_NAME && !count ?
        written_type(t, node_at(t, callee)->data) : applied_type(t, target, arguments, count);
    XrHirDefId subject = subject_of(t, target);
    XrHirDefId callable = member_to_run(t, subject, 0);
    if (!callable && !is_nominal_kind(def_at(t, subject)->kind))
        return call_built(t, node, subject, type, wanted);
    HirBinder binder = binder_for(t, callable);
    uint32_t own = own_parameters(t, subject), first = binder.count - own_parameters(t, callable) - own;
    if (!callable || (own && def_at(t, callable)->parent != subject)) {
        infer_arguments(t, node, 0);
        t->raised = callable ? 0 : implicit_error(t, subject);
        return type;
    }
    for (uint32_t i = 0; i < own; ++i)
        binder.with[first + i] = 0;
    apply_arguments(t, &binder, type);
    if (!type)
        match_types(t, &binder, self_type(t, subject), without_optional(t, wanted));
    (void)call_declared(t, node, callable, &binder, HIR_FREE);
    return type ? type : substitute_with(t, self_type(t, subject), &binder);
}

/* A call of a function value of type `callee`. */
static XrHirTypeId call_value(HirTyper *t, XrHirId node, XrHirTypeId callee) {
    const XrXirTypeNode *found = xr_hir_pool_node(t->tree, callee);
    if (!found || found->kind != XR_XIR_TYPE_CALLABLE) {
        infer_arguments(t, node, 0);
        return 0;
    }
    const XrXirTypeNode signature = *found;
    HirPieces pieces = open_pieces(t, node, 1);
    HirParameters parameters = {.count = signature.parameter_count, .rest = signature.flags & XR_XIR_CALLABLE_REST};
    bool fits = bind_arguments(t, &pieces, &parameters);
    for (uint32_t i = pieces.first; i < pieces.first + pieces.count && healthy(t); ++i) {
        const HirPiece piece = *piece_at(t, i);
        const XrXirCallableParameter *place = fits ? &signature.parameters[piece.parameter - 1] : NULL;
        XrHirTypeId type = place ? xr_hir_type_id(place->type) : 0;
        if (place && (place->mode == XR_PARAM_REF ||
                (parameters.rest && piece.parameter == parameters.count && !piece.whole)))
            type = xr_hir_pool_element(t->tree, type);
        (void)place_piece(t, &pieces, i, type);
    }
    close_pieces(t, &pieces);
    t->raised = xr_hir_type_id(signature.element);
    return xr_hir_type_id(signature.result);
}

#include "xhir_tree_infer_builtin.inc.c"

static XrHirTypeId call_result(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    const XrHirNode row = *node_at(t, node);
    if (!row.data || !row.count)
        return 0;
    const XrHirCall call = HIR_ROWS(CALLS, XrHirCall)[row.data - 1];
    XrHirId callee = child_of(t, node, 0);
    switch ((XrHirCallForm)call.form) {
    case XR_HIR_CALL_DIRECT: {
        HirBinder binder = static_binder(t, callee, call.target);
        XrHirTypeId type = call_declared(t, node, call.target, &binder, wanted);
        if (node_at(t, callee)->kind == XR_HIR_NODE_REFERENCE)
            (void)set_type(t, callee, function_type(t, call.target));
        return type;
    }
    case XR_HIR_CALL_CONSTRUCT: return call_construct(t, node, call.target, wanted);
    case XR_HIR_CALL_METHOD: return call_method(t, node, wanted);
    case XR_HIR_CALL_BUILTIN: return call_builtin(t, node, call.target);
    case XR_HIR_CALL_INDIRECT: return call_supplied(t, node);
    case XR_HIR_CALL_SUPER: {
        XrHirMemberName *member = member_row(t, callee);
        XrHirDefId callable = member_to_run(t, base_of(t, call.target), member ? member->name : 0);
        HirBinder binder = binder_for(t, callable);
        if (callable)
            return call_declared(t, node, callable, &binder, wanted);
        if (member || !base_of(t, call.target))
            break;
        infer_arguments(t, node, 0);
        t->raised = implicit_error(t, base_of(t, call.target));
        return scalar(XR_XIR_UNIT);
    }
    default: break;
    }
    infer_arguments(t, node, 0);
    return 0;
}

/* Whether the call may have written the object it was made on. */
static bool writes_receiver(HirTyper *t, XrHirDefId callable) {
    for (XrHirDefId at = def_at(t, callable)->first; at; at = def_at(t, at)->next)
        if (def_at(t, at)->kind == XR_HIR_DEF_RECEIVER)
            return def_at(t, at)->mode == XR_PARAM_REF;
    return false;
}

static XrHirTypeId infer_call(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    XrHirTypeId type = call_result(t, node, wanted), error = t->raised;
    t->raised = 0;
    t->let_out = error;
    const XrHirNode row = *node_at(t, node);
    if (!row.data || !healthy(t))
        return type;
    const XrHirCall call = HIR_ROWS(CALLS, XrHirCall)[row.data - 1];
    for (uint32_t a = 0; a + 1 < row.count; ++a)
        if (HIR_ROWS(ARGUMENTS, XrHirArgument)[call.first_argument + a].access == XR_CALL_ARG_REF)
            forget(t, place_root(t, child_of(t, node, a + 1)));
    if (call.form == XR_HIR_CALL_METHOD && writes_receiver(t, call.callable))
        forget(t, place_root(t, child_of(t, child_of(t, node, 0), 0)));
    if (t->started == node)
        return type;
    throws(t, error);
    if (is_scalar(type, XR_XIR_NEVER))
        t->here.ended = true;
    return type;
}
