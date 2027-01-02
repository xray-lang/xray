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
        {XR_XIR_TYPE_RECEIVER, XR_NATIVE_DECLARATION_RECEIVER}, {XR_XIR_TYPE_SLICE, XR_NATIVE_DECLARATION_SLICE},
        {XR_XIR_TYPE_MUT_SLICE, XR_NATIVE_DECLARATION_MUT_SLICE},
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

/* The member of a value of a built-in type, which `member` then names. Only
 * the library uses a private one. */
static XrHirTypeId declared_type(HirTyper *t, XrHirTypeId self, XrHirTypeId own, uint32_t type);
static const XrNativeMemberDeclaration *native_member(HirTyper *t, XrHirTypeId type, XrHirMemberName *member) {
    const XrNativeTypeDeclaration *native = native_of(t, type);
    const XrNativeMemberDeclaration *found =
        native ? xr_native_declaration_member(native, text_at(t, member->name)) : NULL;
    if (!found || found->is_static || (!found->is_public && !t->tree->input.modules[t->here.module].library))
        return NULL;
    if (found->element && xr_hir_pool_element(t->tree, type) != declared_type(t, 0, 0, found->element))
        return NULL;
    member->native_type = native->id;
    member->native = found->id;
    return found;
}

static XrHirTypeId array_of(HirTyper *t, XrHirTypeId element) {
    return xr_hir_pool_of(t->tree, XR_XIR_TYPE_ARRAY, element);
}

/* A type as a native declaration writes it, for this receiver. `own` is what a
 * callback says for the type parameter of the member. Zero when it is unknown. */
static XrHirTypeId declared_type(HirTyper *t, XrHirTypeId self, XrHirTypeId own, uint32_t type) {
    static const uint8_t plain[] = {
        [XR_NATIVE_SHAPE_UNIT] = XR_XIR_UNIT, [XR_NATIVE_SHAPE_NEVER] = XR_XIR_NEVER, [XR_NATIVE_SHAPE_BOOL] = XR_XIR_BOOL,
        [XR_NATIVE_SHAPE_I64] = XR_XIR_I64, [XR_NATIVE_SHAPE_I32] = XR_XIR_I32, [XR_NATIVE_SHAPE_I16] = XR_XIR_I16,
        [XR_NATIVE_SHAPE_U64] = XR_XIR_U64, [XR_NATIVE_SHAPE_U32] = XR_XIR_U32, [XR_NATIVE_SHAPE_U16] = XR_XIR_U16,
        [XR_NATIVE_SHAPE_U8] = XR_XIR_U8,
        [XR_NATIVE_SHAPE_F64] = XR_XIR_F64, [XR_NATIVE_SHAPE_RUNE] = XR_XIR_RUNE, [XR_NATIVE_SHAPE_STRING] = XR_XIR_STRING,
    };
    static const uint8_t made[] = {
        [XR_NATIVE_SHAPE_ARRAY] = XR_XIR_TYPE_ARRAY, [XR_NATIVE_SHAPE_SET] = XR_XIR_TYPE_SET,
        [XR_NATIVE_SHAPE_SLICE] = XR_XIR_TYPE_SLICE, [XR_NATIVE_SHAPE_PTR] = XR_XIR_TYPE_PTR,
        [XR_NATIVE_SHAPE_MUT_PTR] = XR_XIR_TYPE_MUT_PTR, [XR_NATIVE_SHAPE_ITERATOR] = XR_XIR_TYPE_ITERATOR,
        [XR_NATIVE_SHAPE_TASK] = XR_XIR_TYPE_TASK,
    };
    const XrNativeShape *row = xr_native_shape(type);
    const XrXirTypeNode *node = xr_hir_pool_node(t->tree, self);
    XrHirTypeId parts[XR_NATIVE_SHAPE_PARTS] = {0};
    if (row->kind == XR_NATIVE_SHAPE_SELF || row->kind == XR_NATIVE_SHAPE_OWN)
        return row->kind == XR_NATIVE_SHAPE_SELF ? self : own;
    if (row->kind == XR_NATIVE_SHAPE_PARAMETER)
        return node ? xr_hir_type_id(row->detail ? node->result : node->element) : 0;
    if (row->kind >= XR_NATIVE_SHAPE_UNIT && row->kind <= XR_NATIVE_SHAPE_STRING)
        return scalar(plain[row->kind]);
    if (row->kind == XR_NATIVE_SHAPE_NONE || row->kind == XR_NATIVE_SHAPE_FUNCTION)
        return 0;
    for (uint32_t i = 0; i < row->count; ++i)
        parts[i] = declared_type(t, self, own, row->parts[i]);
    switch (row->kind) {
    case XR_NATIVE_SHAPE_NAMED: return prelude_type(t, row->name, parts, row->count);
    case XR_NATIVE_SHAPE_NULLABLE: return xr_hir_pool_optional(t->tree, parts[0]);
    case XR_NATIVE_SHAPE_TUPLE: return pair_type(t, parts[0], parts[1]);
    case XR_NATIVE_SHAPE_UNION: {
        const XrXirType errors[] = {xr_hir_type_of(parts[0]), xr_hir_type_of(parts[1])};
        return parts[0] && parts[1] ? xr_hir_pool_union(t->tree, XR_XIR_TYPE_UNION, errors, 2) : 0;
    }
    default:
        return row->count == 2 ? xr_hir_pool_pair(t->tree, made[row->kind], parts[0], parts[1]) :
            xr_hir_pool_of(t->tree, made[row->kind], parts[0]);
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

/* What `TaskFailures<E>` lists, which is the only thing it can hold. Zero for
 * every other declaration and name. */
static XrHirDefId listed_failures(HirTyper *t, XrHirDefId owner, XrHirTextId name) {
    if (!names(t, name, "errors") || !names(t, def_at(t, owner)->name, "TaskFailures") ||
        library_definition(t, "TaskFailures") != owner)
        return 0;
    return def_at(t, def_at(t, owner)->first)->first;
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
static XrHirTypeId json_value(HirTyper *t, XrHirId node);
static XrHirDefId named_builtin(HirTyper *t, XrHirId node);
static XrHirMemberName *member_row(HirTyper *t, XrHirId node);

static XrHirTypeId member_type(HirTyper *t, XrHirDefId member, XrHirTypeId receiver) {
    const XrHirDefinition *row = def_at(t, member);
    HirBinder binder = member_binder(t, member, receiver);
    if (row->kind == XR_HIR_DEF_FIELD)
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

#include "xhir_tree_infer_offers.inc.c"

/* A property may run code, and that may throw. */
static void reads_member(HirTyper *t, XrHirDefId member, XrHirTypeId receiver) {
    if (!(def_at(t, member)->flags & XR_HIR_DEF_GETTER))
        return;
    HirBinder binder = member_binder(t, member, receiver);
    throws(t, substitute_with(t, error_of(t, member), &binder));
}

/* Resolve the Hashable method identically as a value and in a call. */
static XrHirTypeId hash_member(HirTyper *t, XrHirId node, XrHirDefId owner, XrHirTypeId object) {
    XrHirMemberName *member = member_row(t, node);
    if (!member || !names(t, member->name, "hash")) return 0;
    if (owner) {
        if (!(def_at(t, owner)->comparisons & XR_HIR_DERIVES_HASH)) return 0;
        needs_hash(t, object, 0);
    } else {
        if (!has_builtin_bound(t, object, "Hashable") && !is_integer_parameter(t, object)) return 0;
        t->uses_hash = true;
        const XrHirDefId selector = library_function(t, XR_HIR_LIBRARY_HASH);
        member_row(t, node)->target = selector;
    }
    return xr_hir_pool_add(t->tree, (XrXirTypeNode){.kind = XR_XIR_TYPE_CALLABLE, .result = XR_XIR_I64,
        .element = XR_XIR_NEVER, .flags = XR_XIR_CALLABLE_NO_SUSPEND});
}

/* `object.name` once the object has a type. */
static XrHirTypeId infer_field(HirTyper *t, XrHirId node) {
    XrHirTypeId object = infer_child(t, node, 0, HIR_FREE);
    XrHirMemberName *member = member_row(t, node);
    XrHirDefId owner = xr_hir_pool_definition(t->tree, object);
    offer_members(t, node, object);
    if (member && names(t, def_at(t, named_builtin(t, child_of(t, node, 0)))->name, "JSON"))
        return json_value(t, node);
    if (!object || !member)
        return 0;
    XrHirTypeId hash = hash_member(t, node, owner, object);
    if (hash) return hash;
    if (!owner) {
        const XrNativeMemberDeclaration *native = native_member(t, object, member);
        HirBinder binder;
        XrHirDefId required = xr_xir_type_is_parameter(xr_hir_type_of(object)) ?
            constrained_member(t, object, member->name, &binder) : 0;
        member->target = required;
        return required ? substitute_with(t, function_type(t, required), &binder) :
            native && !native->is_method ? declared_type(t, object, 0, native->result) : 0;
    }
    XrHirDefId found = find_member(t, owner, member->name);
    member->target = found;
    reads_member(t, found, object);
    if (!found && def_at(t, owner)->kind == XR_HIR_DEF_ENUM) {
        if (names(t, member->name, "ordinal"))
            return scalar(XR_XIR_I64);
        XrHirDefId listed = listed_failures(t, owner, member->name);
        if (listed) {
            HirBinder binder = declaration_binder(t, owner, object);
            member->target = listed;
            return substitute_with(t, value_type(t, listed), &binder);
        }
        if (!names(t, member->name, "name"))
            return 0;
        uses_library(t, XR_HIR_LIBRARY_NAME, object);
        return scalar(XR_XIR_STRING);
    }
    return found ? member_type(t, found, object) : 0;
}

/* ---- Calls ---- */

/* Argument labels are interned. Index the named suffix once, then visit the
 * remaining parameters in declaration order. A built-in has a short fixed
 * list of names from its signature instead of interned parameter nodes. */
static bool bind_named(HirTyper *t, const HirPieces *pieces, const HirParameters *parameters,
    XrHirCall *call, XrHirArgument *arguments, uint32_t count, uint32_t first, uint32_t at) {
    if (pieces->first + pieces->count - at != count - first)
        return false;
    if (t->named_count < HIR_COUNT(TEXTS)) {
        lengthen(t, (void **)&t->named, t->named_count, HIR_COUNT(TEXTS), sizeof(*t->named));
        if (!healthy(t))
            return false;
        t->named_count = HIR_COUNT(TEXTS);
    }
    bool fits = true;
    for (uint32_t a = first; a < count; ++a) {
        XrHirTextId label = arguments[a].label;
        if (!label || t->named[label] ||
                node_at(t, child_of(t, pieces->node, pieces->from + a))->kind == XR_HIR_NODE_SPREAD) {
            fits = false;
            break;
        }
        t->named[label] = a + 1;
    }
    uint32_t bound = 0;
    uint32_t *next = &call->first_named;
    for (uint32_t p = call->positional; fits && p < parameters->count - parameters->rest; ++p) {
        uint32_t written = 0;
        if (parameters->nodes)
            written = t->named[parameter_at(t, parameters, p)->name];
        else if (parameters->listed)
            for (uint32_t a = first; a < count && !written; ++a)
                if (parameter_is_named(t, parameters, p, arguments[a].label))
                    written = a + 1;
        if (!written) {
            fits = parameter_has_default(t, parameters, p);
            continue;
        }
        XrHirArgument *argument = &arguments[written - 1];
        t->named[argument->label] = 0;
        *next = written;
        next = &argument->next_named;
        piece_at(t, at + (written - 1 - first))->parameter = argument->parameter = p + 1;
        ++bound;
    }
    *next = 0;
    if (!fits || bound != count - first) {
        for (uint32_t a = first; a < count; ++a)
            t->named[arguments[a].label] = 0;
        return false;
    }
    return true;
}

/* Looks for the parameters that wrong argument names stand for. */
static void spell_labels(HirTyper *t, const HirParameters *parameters, const XrHirCall *call,
    const XrHirArgument *arguments, uint32_t first, uint32_t count) {
    for (uint32_t a = first; a < count; ++a) {
        const XrHirArgument argument = arguments[a];
        uint32_t known = 0;
        while (argument.label && known < parameters->count && !parameter_is_named(t, parameters, known, argument.label))
            ++known;
        if (!argument.label || known < parameters->count || !xr_hir_tree_spell(t->tree, argument.label))
            continue;
        for (uint32_t p = call->positional; p < parameters->count; ++p) {
            bool given = false;
            for (uint32_t other = first; other < count && !given; ++other)
                given = arguments[other].label && parameter_is_named(t, parameters, p, arguments[other].label);
            if (!given && parameters->listed && parameters->listed->names[p])
                offer_text(t, parameters->listed->names[p], 0, false);
            else if (!given && parameters->nodes)
                offer_member(t, parameter_at(t, parameters, p)->name, 0, false);
        }
        xr_hir_tree_spelled(t->tree, t->here.module, argument.line, argument.column);
    }
}

/* Gives every piece its parameter. False when the call does not fit. */
static bool bind_pieces(HirTyper *t, const HirPieces *pieces, const HirParameters *parameters,
    XrHirCall *call, XrHirArgument *arguments, uint32_t count) {
    uint32_t next = 0, at = pieces->first, end = at + pieces->count;
    uint32_t fixed = parameters->count - parameters->rest;
    for (uint32_t a = 0; a < count; ++a) {
        arguments[a].parameter = 0;
        arguments[a].next_named = 0;
        if (arguments[a].label) {
            call->positional = next;
            const bool fits = bind_named(t, pieces, parameters, call, arguments, count, a, at);
            if (!fits)
                spell_labels(t, parameters, call, arguments, a, count);
            return fits;
        }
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
    for (uint32_t p = next; p < fixed; ++p)
        if (!parameter_has_default(t, parameters, p))
            return false;
    call->positional = next;
    return true;
}

/* Notes which parameter each argument of a call fills. */
static bool bind_arguments(HirTyper *t, const HirPieces *pieces, const HirParameters *parameters) {
    const XrHirNode row = *node_at(t, pieces->node);
    XrHirCall *call = &HIR_ROWS(CALLS, XrHirCall)[row.data - 1];
    XrHirArgument *arguments = row.count > 1 ? HIR_ROWS(ARGUMENTS, XrHirArgument) + call->first_argument : NULL;
    call->first_named = 0;
    call->fits = pieces->known && bind_pieces(t, pieces, parameters, call, arguments, row.count - 1);
    if (!call->fits)
        call->positional = call->first_named = 0;
    for (uint32_t a = 0; !call->fits && a + 1 < row.count; ++a)
        arguments[a].parameter = arguments[a].next_named = 0;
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
    const XrHirNode row = *node_at(t, pieces->node);
    const XrHirCall call = HIR_ROWS(CALLS, XrHirCall)[row.data - 1];
    XrHirCallCursor cursor = {0};
    const uint32_t count = parameters_of(t, callable).count;
    uint32_t p;
    while ((p = xr_hir_call_next_missing(&call, HIR_ROWS(ARGUMENTS, XrHirArgument), count, &cursor)) != 0) {
        const HirParameters parameters = parameters_of(t, callable);
        if (parameter_has_default(t, &parameters, p - 1))
            error = with_error(t, error, initial_error(t, node_at(t, parameters.defaults[p - 1])->data));
    }
    return error;
}

/* A call that is read again, for another place, gets the new answer. */
static void keep_types(HirTyper *t, XrHirId node, const HirBinder *binder) {
    if (!binder->count || !healthy(t))
        return;
    XrHirCall call = HIR_ROWS(CALLS, XrHirCall)[node_at(t, node)->data - 1];
    if (call.type_count != binder->count) {
        call.first_type = HIR_COUNT(CALL_TYPES);
        call.type_count = binder->count;
        if (!xr_hir_tree_append(t->tree, XR_HIR_TABLE_CALL_TYPES, binder->count))
            return;
        HIR_ROWS(CALLS, XrHirCall)[node_at(t, node)->data - 1] = call;
    }
    memcpy(HIR_ROWS(CALL_TYPES, XrHirTypeId) + call.first_type, binder->with, binder->count * sizeof(*binder->with));
}

/* Rows for the types that COUNT parameters and the result have in a call, from
 * its `first_formal` on. */
static bool open_formals(HirTyper *t, uint32_t row, uint32_t count) {
    XrHirCall call = HIR_ROWS(CALLS, XrHirCall)[row - 1];
    if (call.formal_count == count + 1)
        return healthy(t);
    call.first_formal = HIR_COUNT(CALL_TYPES);
    call.formal_count = count + 1;
    if (!xr_hir_tree_append(t->tree, XR_HIR_TABLE_CALL_TYPES, count + 1))
        return false;
    HIR_ROWS(CALLS, XrHirCall)[row - 1] = call;
    return true;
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
        binder->with[binder->count - own + i] = argument_of(t, callable, i, written[i]);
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
    keep_types(t, node, binder);
    if (binder->count)
        binds_coded(t, callable, binder);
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
    if (builtin && member_row(t, callee)) {
        offer_members(t, callee, 0);
        return call_static(t, node, builtin, wanted);
    }
    XrHirTypeId object = infer_child(t, callee, 0, HIR_FREE);
    offer_members(t, callee, object);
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
    XrHirTypeId hash = hash_member(t, callee, owner, object);
    if (hash) {
        if (!owner) keep_types(t, node, &(HirBinder){{object}, 1});
        return call_value(t, node, set_type(t, callee, hash));
    }
    const XrNativeMemberDeclaration *native = !owner && member ? native_member(t, object, member) : NULL;
    if (native && native->is_method)
        return call_native(t, node, object, native);
    if (xr_hir_pool_is(t->tree, object, XR_XIR_TYPE_PTR) || xr_hir_pool_is(t->tree, object, XR_XIR_TYPE_MUT_PTR))
        return call_on_pointer(t, node, object, member ? member->name : 0);
    if (!found && def_at(t, owner)->kind == XR_HIR_DEF_ENUM && names(t, member->name, "toString") &&
        node_at(t, node)->count == 1) {
        uses_library(t, XR_HIR_LIBRARY_TEXT, object);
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
    case XR_HIR_CALL_METHOD: {
        XrHirTypeId type = call_method(t, node, wanted);
        if (!type)
            spell_member(t, callee, node_at(t, child_of(t, callee, 0))->type);
        return type;
    }
    case XR_HIR_CALL_BUILTIN: return call_builtin(t, node, call.target);
    case XR_HIR_CALL_INDIRECT: return call_supplied(t, node);
    case XR_HIR_CALL_SUPER: {
        XrHirMemberName *member = member_row(t, callee);
        if (is_wanted(t, member))
            offer_inherited(t, base_of(t, call.target));
        XrHirDefId callable = member_to_run(t, base_of(t, call.target), member ? member->name : 0);
        HirBinder binder = binder_for(t, callable);
        if (callable) {
            if (member)
                member_row(t, callee)->target = callable;
            return call_declared(t, node, callable, &binder, wanted);
        }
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

static XrHirTypeId infer_call(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    XrHirTypeId type = call_result(t, node, wanted), error = t->raised;
    t->raised = 0;
    t->let_out = error;
    const XrHirNode row = *node_at(t, node);
    if (!row.data || !healthy(t))
        return type;
    const XrHirCall call = HIR_ROWS(CALLS, XrHirCall)[row.data - 1];
    for (uint32_t a = 0; a + 1 < row.count; ++a)
        if (xr_call_arg_access_lends(HIR_ROWS(ARGUMENTS, XrHirArgument)[call.first_argument + a].access))
            forget(t, lent_name(t, child_of(t, node, a + 1)));
    if (t->started == node)
        return type;
    throws(t, error);
    if (is_scalar(type, XR_XIR_NEVER))
        t->here.ended = true;
    return type;
}
