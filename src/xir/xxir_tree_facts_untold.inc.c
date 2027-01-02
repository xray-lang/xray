/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_tree_facts_untold.inc.c - What a reader of the text has to find out
 *
 * KEY CONCEPT:
 *   The type of a name is untold when neither the declaration nor its first
 *   value shows it, and the purpose of an argument when it is a bare literal.
 */
/* The type that a name in front of a value stands for. A generic one without
 * its arguments stands for none. */
static XrHirTypeId facts_named_type(const SourceFacts *f, XrHirId name) {
    const XrHirNode *row = facts_node(f, name);
    if (row->kind == XR_HIR_NODE_TYPE_NAME) return row->data ? f->view->types[row->data - 1].type : 0;
    const XrHirDefId type = row->kind == XR_HIR_NODE_REFERENCE ? facts_subject(f, row->data) : 0;
    return facts_is_type(facts_def(f, type)->kind) && !facts_seen_parameters(f, type) ? facts_def(f, type)->value : 0;
}
/* Whether the value begins with its own type, as `Point{x: 1}`, `Box<i64>(1)`,
 * `Color.Red` and `Sink.stdout()` do. A `Box(1)` leaves its type argument out,
 * and `Channel<i64>(1)` gives two values of other types. */
static bool facts_begins_with_type(const SourceFacts *f, XrHirId value) {
    const XrHirNode *row = facts_node(f, value);
    const XrHirId name = facts_written_child(f, value, 0);
    const XrHirNode *written = facts_node(f, name);
    /* Written type arguments stand in the row of the call, or around the name. */
    if (written->kind == XR_HIR_NODE_SPECIALIZE) return true;
    if (row->kind == XR_HIR_NODE_CALL && row->data && f->view->calls[row->data - 1].arguments)
        return written->kind == XR_HIR_NODE_REFERENCE && facts_is_type(facts_def(f, facts_subject(f, written->data))->kind);
    const bool member = written->kind == XR_HIR_NODE_FIELD || (written->kind == XR_HIR_NODE_REFERENCE && written->count);
    return row->type && (facts_named_type(f, name) == row->type ||
        (member && facts_named_type(f, facts_written_child(f, name, 0)) == row->type));
}
static bool facts_is_literal(const SourceFacts *f, XrHirId node) {
    const XrHirNode *row = facts_node(f, node);
    if (row->kind == XR_HIR_NODE_UNARY && row->data == XR_HIR_NEGATE) row = facts_node(f, facts_written_child(f, node, 0));
    return row->kind == XR_HIR_NODE_NULL || row->kind == XR_HIR_NODE_BOOL || row->kind == XR_HIR_NODE_INT ||
        row->kind == XR_HIR_NODE_FLOAT || row->kind == XR_HIR_NODE_RUNE || row->kind == XR_HIR_NODE_STRING;
}
static bool facts_all(const SourceFacts *f, XrHirId node, bool (*holds)(const SourceFacts *, XrHirId)) {
    for (uint32_t i = 0; i < facts_node(f, node)->count; ++i) if (!holds(f, facts_written_child(f, node, i))) return false;
    return true;
}
/* Whether the value tells its type to whoever reads it. */
static bool facts_shows_type(const SourceFacts *f, XrHirId node) {
    const XrHirNode *row = facts_node(f, node);
    switch ((XrHirNodeKind)row->kind) {
    case XR_HIR_NODE_DURATION: case XR_HIR_NODE_REGEX: case XR_HIR_NODE_BYTES: case XR_HIR_NODE_CONCAT: case XR_HIR_NODE_CAST:
    case XR_HIR_NODE_CLOSURE: case XR_HIR_NODE_TYPE_TEST: case XR_HIR_NODE_LOGICAL:
        return true;
    case XR_HIR_NODE_BINARY: return row->data >= XR_HIR_EQUAL && row->data <= XR_HIR_GREATER_EQUAL;
    case XR_HIR_NODE_UNARY: return row->data == XR_HIR_NOT || facts_is_literal(f, node);
    case XR_HIR_NODE_CALL: case XR_HIR_NODE_AGGREGATE: case XR_HIR_NODE_VARIANT: return facts_begins_with_type(f, node);
    case XR_HIR_NODE_TUPLE: return facts_all(f, node, facts_shows_type);
    /* Elements of other kinds can have a type in common that none of them has. */
    case XR_HIR_NODE_ARRAY: case XR_HIR_NODE_MAP: return facts_all(f, node, facts_is_literal);
    case XR_HIR_NODE_REFERENCE:
        return facts_def(f, facts_subject(f, row->data))->kind == XR_HIR_DEF_VARIANT && facts_begins_with_type(f, node);
    default: return facts_is_literal(f, node);
    }
}
static bool facts_type_untold(const SourceFacts *f, const XrHirDefinition *d) {
    if (d->type || !d->node || !d->range.line) return false;
    const XrHirNode *node = facts_node(f, d->node), *around = facts_node(f, f->parents[d->node]);
    /* Only a closure leaves out the types of its parameters. */
    if (d->kind == XR_HIR_DEF_PARAMETER) return node->kind == XR_HIR_NODE_PARAMETER;
    /* In a pattern a colon already has another meaning. */
    if (d->kind != XR_HIR_DEF_BINDING || node->kind != XR_HIR_NODE_BIND) return false;
    if (around->kind == XR_HIR_NODE_CATCH) return !around->data;
    if (around->kind != XR_HIR_NODE_FOR_IN) return !facts_shows_type(f, facts_written_child(f, d->node, 0));
    if (around->flags & XR_HIR_FLAG_TYPED && facts_child(f, f->parents[d->node], 0) == d->node) return false;
    /* A range counts in i64 unless one of its ends says otherwise. */
    return facts_node(f, facts_written_child(f, f->parents[d->node], 2))->kind != XR_HIR_NODE_RANGE ||
        d->value != xr_hir_type_id(XR_XIR_I64);
}
/* The name of a parameter of the signature of a call. */
static const char *facts_parameter_name(const SourceFacts *f, const XrHirCall *call, const XrNativeMemberDeclaration *member,
    uint32_t parameter) {
    if (member) return parameter < member->parameter_count ? member->parameters[parameter].name : NULL;
    const XrHirNode *row = facts_node(f, facts_child(f, facts_def(f, call->callable)->node, parameter + 2));
    return row->kind == XR_HIR_NODE_PARAMETER ? facts_text(f, facts_def(f, row->data)->name) : NULL;
}
