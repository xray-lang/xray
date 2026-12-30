/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_pieces.inc.c - The values a call or a tuple is given
 *
 * KEY CONCEPT:
 *   A spread gives the elements of a tuple one by one. The values written in a
 *   tuple literal are read each in the place it fills. Any other expression is
 *   read first, for only its type says how many places it fills, and what it
 *   gives is converted element by element where the places need that.
 */

/* The rows of one node on the list of pieces. */
typedef struct HirPieces {
    uint32_t first, count;
    XrHirId node;
    uint32_t from;  /* the first child that is one of them */
    uint32_t facts; /* what was known before any of them ran */
    XrHirId passed; /* the last spread that was read ahead of its turn */
    bool known;     /* every spread says what it gives */
} HirPieces;

static HirPiece *piece_at(HirTyper *t, uint32_t at) {
    return at < t->piece_count ? &t->pieces[at] : &t->no_piece;
}

/* The expression of a piece; an element of a value has none. */
static XrHirId piece_node(HirTyper *t, uint32_t at) {
    const HirPiece *piece = piece_at(t, at);
    return piece->element ? 0 : child_of(t, piece->owner, piece->at);
}

static void add_piece(HirTyper *t, HirPiece piece) {
    if (!healthy(t) || !xr_hir_tree_reserve(t->tree, (void **)&t->pieces, &t->piece_capacity, t->piece_count + 1,
            sizeof(*t->pieces)))
        return;
    t->pieces[t->piece_count++] = piece;
}

/* Reads what a spread takes apart. An array only fills a rest parameter. */
static void add_spread(HirTyper *t, HirPieces *pieces, HirPiece piece) {
    XrHirId source = child_of(t, piece.owner, 0);
    piece.at = 0;
    if (node_at(t, source)->kind == XR_HIR_NODE_ARRAY) {
        piece.whole = true;
        add_piece(t, piece);
        return;
    }
    XrHirId first = child_of(t, pieces->node, pieces->from);
    t->here.facts = without_writes(t, pieces->facts, first, piece.owner - 1);
    XrHirTypeId type = infer_child(t, piece.owner, 0, HIR_FREE);
    const XrXirTypeNode *found = xr_hir_pool_node(t->tree, type);
    pieces->passed = piece.passed = source;
    piece.state = HIR_PIECE_READ;
    if (found && found->kind == XR_XIR_TYPE_TUPLE) {
        piece.element = true;
        for (uint32_t i = 0; i < found->parameter_count && healthy(t); ++i) {
            piece.actual = xr_hir_type_id(found->parameters[i].type);
            add_piece(t, piece);
        }
    } else if (found && found->kind == XR_XIR_TYPE_ARRAY) {
        piece.whole = true;
        piece.actual = type;
        add_piece(t, piece);
    } else {
        pieces->known &= is_scalar(type, XR_XIR_UNIT);
    }
}

static void add_pieces(HirTyper *t, HirPieces *pieces, XrHirId node, uint32_t from, uint32_t argument) {
    for (uint32_t i = from; i < node_at(t, node)->count && healthy(t); ++i) {
        XrHirId child = child_of(t, node, i);
        HirPiece piece = {.owner = node, .at = i, .argument = node == pieces->node ? i - from : argument,
            .passed = pieces->passed};
        if (node_at(t, child)->kind != XR_HIR_NODE_SPREAD) {
            add_piece(t, piece);
        } else if (node_at(t, child_of(t, child, 0))->kind == XR_HIR_NODE_TUPLE) {
            add_pieces(t, pieces, child_of(t, child, 0), 0, piece.argument);
        } else {
            piece.owner = child;
            add_spread(t, pieces, piece);
        }
    }
}

/* Lists the children of a node from `from` on. They stay listed until
 * `close_pieces`, and lists stand inside one another. */
static HirPieces open_pieces(HirTyper *t, XrHirId node, uint32_t from) {
    HirPieces pieces = {.first = t->piece_count, .facts = t->here.facts, .node = node, .from = from, .known = true};
    add_pieces(t, &pieces, node, from, 0);
    t->here.facts = pieces.facts;
    pieces.count = t->piece_count - pieces.first;
    return pieces;
}

/* `ref x` lends the place, which holds what its declaration says. */
static bool lends_name(HirTyper *t, const HirPieces *pieces, const HirPiece *piece, XrHirId node) {
    const XrHirNode *call = node_at(t, pieces->node);
    return call->kind == XR_HIR_NODE_CALL && piece->owner == pieces->node &&
        node_at(t, node)->kind == XR_HIR_NODE_REFERENCE &&
        xr_call_arg_access_lends(HIR_ROWS(ARGUMENTS, XrHirArgument)[HIR_ROWS(CALLS, XrHirCall)[call->data - 1].first_argument +
            piece->argument].access);
}

/* The type of a piece before it takes its place. A spread that was read early
 * has done its writes by the time the pieces after it are read. */
static XrHirTypeId read_piece(HirTyper *t, const HirPieces *pieces, uint32_t at, XrHirTypeId wanted) {
    HirPiece *piece = piece_at(t, at);
    if (piece->passed)
        t->here.facts = without_writes(t, t->here.facts, child_of(t, pieces->node, pieces->from),
            last_inside(t, piece->passed));
    XrHirId node = piece_node(t, at);
    if (piece->state == HIR_PIECE_WAITING && node) {
        /* A path starts at an object as well as at a value. */
        if (node == t->path_root && node_at(t, node)->kind == XR_HIR_NODE_MAP)
            wanted = json_object(t);
        XrHirTypeId type = lends_name(t, pieces, piece, node) ?
            set_type(t, node, value_type(t, node_at(t, node)->data)) : infer(t, node, wanted);
        piece = piece_at(t, at);
        piece->actual = type;
        piece->state = HIR_PIECE_READ;
    }
    return piece->actual;
}

static XrHirTypeId named_function(HirTyper *t, XrHirTypeId type, XrHirTypeId wanted);

/* A function that was read by its name before its place was known promises what
 * the place asks for all the same. */
static XrHirTypeId settled_type(HirTyper *t, uint32_t at, XrHirTypeId type, XrHirTypeId wanted) {
    XrHirId node = piece_node(t, at);
    if (!node || !type || type == wanted || node_at(t, node)->kind != XR_HIR_NODE_REFERENCE)
        return type;
    const uint8_t kind = def_at(t, subject_of(t, node_at(t, node)->data))->kind;
    return kind == XR_HIR_DEF_FUNCTION || kind == XR_HIR_DEF_METHOD || kind == XR_HIR_DEF_BUILTIN_FUNCTION ?
        set_type(t, node, named_function(t, type, wanted)) : type;
}

/* Puts a piece that was read into a place of type `wanted`. */
static XrHirTypeId settle_piece(HirTyper *t, uint32_t at, XrHirTypeId wanted) {
    const HirPiece piece = *piece_at(t, at);
    XrHirTypeId type = settled_type(t, at, piece.actual, wanted);
    if (!piece.element)
        type = place_child(t, piece.owner, piece.at, type, wanted);
    else if (wanted != HIR_FREE && type != wanted)
        type = type && wanted && converts(t, type, wanted) ? wanted : 0;
    return piece_at(t, at)->actual = type;
}

static XrHirTypeId place_piece(HirTyper *t, const HirPieces *pieces, uint32_t at, XrHirTypeId wanted) {
    (void)read_piece(t, pieces, at, wanted);
    return settle_piece(t, at, wanted);
}

/* The tuple that `count` pieces make. No pieces make the unit value. */
static XrHirTypeId pieces_type(HirTyper *t, uint32_t first, uint32_t count) {
    if (!count)
        return scalar(XR_XIR_UNIT);
    if (!healthy(t) || !xr_hir_tree_reserve(t->tree, (void **)&t->fields, &t->field_capacity, count,
            sizeof(*t->fields)))
        return 0;
    for (uint32_t i = 0; i < count; ++i) {
        const HirPiece *piece = piece_at(t, first + i);
        if (!piece->actual || piece->whole)
            return 0;
        t->fields[i] = (XrXirCallableParameter){.type = xr_hir_type_of(piece->actual)};
    }
    return xr_hir_pool_add(t->tree, (XrXirTypeNode){.kind = XR_XIR_TYPE_TUPLE, .parameters = t->fields,
        .parameter_count = count});
}

/* Gives the spreads among the children the type of what they take apart. */
static uint32_t type_spreads(HirTyper *t, XrHirId node, uint32_t from, uint32_t at) {
    for (uint32_t i = from; i < node_at(t, node)->count && healthy(t); ++i) {
        XrHirId child = child_of(t, node, i), source = child_of(t, child, 0);
        if (node_at(t, child)->kind != XR_HIR_NODE_SPREAD) {
            ++at;
            continue;
        }
        if (node_at(t, source)->kind == XR_HIR_NODE_TUPLE) {
            uint32_t end = type_spreads(t, source, 0, at);
            (void)set_type(t, source, pieces_type(t, at, end - at));
            at = end;
        } else {
            while (at < t->piece_count && piece_at(t, at)->owner == child)
                ++at;
        }
        (void)set_type(t, child, node_at(t, source)->type);
    }
    return at;
}

static void close_pieces(HirTyper *t, const HirPieces *pieces) {
    (void)type_spreads(t, pieces->node, pieces->from, pieces->first);
    if (pieces->passed)
        t->here.facts = without_writes(t, t->here.facts, child_of(t, pieces->node, pieces->from),
            last_inside(t, pieces->passed));
    t->piece_count = pieces->first;
}
