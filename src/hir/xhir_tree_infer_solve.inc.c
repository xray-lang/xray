/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_solve.inc.c - Type arguments a call does not write
 *
 * KEY CONCEPT:
 *   The arguments whose types follow from names speak first, then the place of
 *   the result, then literals, and last every other argument. The first
 *   evidence for a parameter fixes it.
 */
#include "xhir_tree_infer_ready.inc.c"

static bool settled(const HirBinder *binder) {
    for (uint32_t i = 0; i < binder->count; ++i)
        if (!binder->with[i])
            return false;
    return true;
}

/* Fixes the open parameters inside `formal` by the shape of `actual`. */
static void match_types(HirTyper *t, HirBinder *binder, XrHirTypeId formal, XrHirTypeId actual) {
    if (!formal || !actual || actual == HIR_FREE || t->depth > HIR_INFER_DEPTH)
        return;
    XrXirType plain = xr_hir_type_of(formal);
    if (xr_xir_type_is_parameter(plain)) {
        uint32_t at = (uint32_t)plain - XR_XIR_TYPE_PARAMETER_BASE;
        if (at < binder->count && !binder->with[at])
            binder->with[at] = xr_hir_pool_settled(t->tree, actual);
        return;
    }
    const XrXirTypeNode *from = xr_hir_pool_node(t->tree, formal), *to = xr_hir_pool_node(t->tree, actual);
    if (!from || !to || from->kind != to->kind || from->parameter_count != to->parameter_count)
        return;
    ++t->depth;
    if (from->kind == XR_XIR_TYPE_NOMINAL) {
        for (uint32_t i = 0; from->nominal.declaration == to->nominal.declaration &&
             i < from->nominal.argument_count && i < to->nominal.argument_count; ++i)
            match_types(t, binder, xr_hir_type_id(from->nominal.arguments[i]),
                xr_hir_type_id(to->nominal.arguments[i]));
    } else {
        if (!is_awaited_place(t, actual))
            match_types(t, binder, xr_hir_type_id(from->result), xr_hir_type_id(to->result));
        match_types(t, binder, xr_hir_type_id(from->element), xr_hir_type_id(to->element));
        for (uint32_t i = 0; i < xr_xir_type_parameter_slots(from); ++i)
            match_types(t, binder, xr_hir_type_id(from->parameters[i].type), xr_hir_type_id(to->parameters[i].type));
    }
    --t->depth;
}

/* What an argument says about its parameter. A value stands for the optional
 * of it. */
static void observe(HirTyper *t, HirBinder *binder, XrHirTypeId formal, XrHirTypeId actual) {
    if (xr_hir_pool_is(t->tree, formal, XR_XIR_TYPE_NULLABLE) &&
        !xr_hir_pool_is(t->tree, actual, XR_XIR_TYPE_NULLABLE))
        actual = xr_hir_pool_optional(t->tree, actual);
    match_types(t, binder, formal, actual);
}

/* A callback gets the parameters its place already knows and says its result. */
static XrHirTypeId open_callback(HirTyper *t, const HirBinder *binder, XrHirId node, XrHirTypeId formal) {
    const XrXirTypeNode *found = xr_hir_pool_node(t->tree, formal);
    if (node_at(t, node)->kind != XR_HIR_NODE_CLOSURE || !found || found->kind != XR_XIR_TYPE_CALLABLE)
        return HIR_FREE;
    XrXirTypeNode header = *found;
    header.result = XR_XIR_UNIT;
    XrHirTypeId place = substitute_with(t, xr_hir_pool_add(t->tree, header), binder);
    t->open_result = place != 0;
    return place ? place : HIR_FREE;
}

/* Whether a piece says its type without its place. An element of a tuple that
 * was read has its type already. */
static bool speaks_first(HirTyper *t, uint32_t at) {
    XrHirId node = piece_node(t, at);
    return !node || piece_at(t, at)->state == HIR_PIECE_READ || stands_alone(t, node);
}

static bool is_bare(HirTyper *t, uint32_t at) {
    const HirPiece *piece = piece_at(t, at);
    return xr_hir_pool_is(t->tree, piece->actual, XR_XIR_TYPE_NULLABLE) && piece->formal &&
        xr_xir_type_is_parameter(xr_hir_type_of(piece->formal));
}

static void hear_piece(HirTyper *t, HirBinder *binder, uint32_t at) {
    HirPiece *piece = piece_at(t, at);
    piece->state = HIR_PIECE_HEARD;
    observe(t, binder, piece->formal, piece->actual);
}

/* Finds the type arguments of a call that gives `result` for a place of type
 * `wanted`. The pieces are read in an order of their own, yet each of them
 * knows only what the ones written before it left. */
static void solve_pieces(HirTyper *t, const HirPieces *pieces, HirBinder *binder, XrHirTypeId result,
    XrHirTypeId wanted) {
    const uint32_t first = pieces->first, end = first + pieces->count;
    for (uint32_t i = first; i < end; ++i) {
        XrHirId node = piece_node(t, i);
        piece_at(t, i)->facts = t->here.facts;
        if (speaks_first(t, i))
            (void)read_piece(t, pieces, i, HIR_FREE);
        else
            t->here.facts = without_writes(t, t->here.facts, node, last_inside(t, node));
    }
    /* An optional fixes a bare parameter before the plain values do. */
    for (uint32_t bare = 2; bare--;)
        for (uint32_t i = first; i < end; ++i) {
            XrHirId node = piece_node(t, i);
            if (piece_at(t, i)->state == HIR_PIECE_READ && (!node || is_ready(t, node)) && (!bare || is_bare(t, i)))
                hear_piece(t, binder, i);
        }
    match_types(t, binder, result, wanted);
    for (uint32_t literals = 2; literals--;)
        for (uint32_t i = first; i < end && healthy(t); ++i) {
            XrHirId node = piece_node(t, i);
            const HirPiece piece = *piece_at(t, i);
            if (piece.state == HIR_PIECE_HEARD || (literals && !digits_of(t, node) &&
                    node_at(t, node)->kind != XR_HIR_NODE_CONDITIONAL))
                continue;
            if (piece.state == HIR_PIECE_WAITING) {
                XrHirTypeId place = substitute_with(t, piece.formal, binder);
                uint32_t after = t->here.facts;
                t->here.facts = piece.facts;
                (void)read_piece(t, pieces, i, place ? place : open_callback(t, binder, node, piece.formal));
                t->open_result = false;
                t->here.facts = after;
            }
            hear_piece(t, binder, i);
        }
    for (uint32_t i = first; i < end && healthy(t); ++i)
        (void)settle_piece(t, i, substitute_with(t, piece_at(t, i)->formal, binder));
}
