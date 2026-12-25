/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_lent_value.inc.c - Borrowed values that something would keep
 *
 * KEY CONCEPT:
 *   A container belongs to somebody. A function that borrows one may read it
 *   and may not give it a second owner without a word, because a later write
 *   of the first owner would then have to copy it all. Values without a
 *   container in them are free to take. A type parameter can stand for one
 *   that has a container, so its values are not. It does not even say that
 *   there may be two of them, so the owner of such a value has to write which
 *   one it gives away as well.
 */
typedef enum SourceKeeper {
    SOURCE_KEEPER_NAME, SOURCE_KEEPER_NAMES, SOURCE_KEEPER_RESULT, SOURCE_KEEPER_YIELD, SOURCE_KEEPER_PLACE, SOURCE_KEEPER_PART, SOURCE_KEEPER_TASK,
    SOURCE_KEEPER_TAKER
} SourceKeeper;

/* Whether values of a type have a container in them, or could have one. */
static bool source_type_has_container(const XrXirTypes *types, XrXirType type, uint32_t depth) {
    if (type == XR_XIR_JSON_VALUE || xr_xir_type_is_parameter(type) || depth == 128) return true;
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    if (!node) return false;
    switch (node->kind) {
    case XR_XIR_TYPE_ARRAY: case XR_XIR_TYPE_MAP: case XR_XIR_TYPE_SET:
        return true;
    case XR_XIR_TYPE_NULLABLE: case XR_XIR_TYPE_FIXED_ARRAY:
        return source_type_has_container(types, node->element, depth + 1);
    case XR_XIR_TYPE_TUPLE: case XR_XIR_TYPE_DATA_UNION:
        for (uint32_t i = 0; i < node->parameter_count; ++i)
            if (source_type_has_container(types, node->parameters[i].type, depth + 1)) return true;
        return false;
    case XR_XIR_TYPE_NOMINAL:
        if (xr_xir_type_is_class(types, type)) return false;
        for (uint32_t i = 0; i < node->nominal.field_count; ++i)
            if (source_type_has_container(types, node->nominal.fields[i], depth + 1)) return true;
        return false;
    default:
        return false;
    }
}

/* Whether a value of this type is one of a type parameter, or has one in it. A
 * container only takes elements that can be copied, so it answers for them. */
static bool source_type_has_parameter(const XrXirTypes *types, XrXirType type, uint32_t depth) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    if (xr_xir_type_is_parameter(type) || depth == 128) return true;
    if (!node || !node->parameter_span) return false;
    switch (node->kind) {
    case XR_XIR_TYPE_NULLABLE: case XR_XIR_TYPE_FIXED_ARRAY:
        return source_type_has_parameter(types, node->element, depth + 1);
    case XR_XIR_TYPE_TUPLE: case XR_XIR_TYPE_DATA_UNION:
        for (uint32_t i = 0; i < node->parameter_count; ++i)
            if (source_type_has_parameter(types, node->parameters[i].type, depth + 1)) return true;
        return false;
    case XR_XIR_TYPE_NOMINAL:
        for (uint32_t i = 0; !xr_xir_type_is_class(types, type) && i < node->nominal.field_count; ++i)
            if (source_type_has_parameter(types, node->nominal.fields[i], depth + 1)) return true;
        return false;
    default:
        return false;
    }
}

/* Whether what is lent of a value of this type has a container in it. */
static bool source_lent_type(const XrXirTypes *types, XrXirType type, SourceLent lent) {
    if (lent == SOURCE_LENT_WHOLE) return source_type_has_container(types, type, 0);
    const XrXirTypeNode *node = lent == SOURCE_LENT_ELEMENTS ? xr_xir_type_node(types, type) : NULL;
    if (!node) return false;
    switch (node->kind) {
    case XR_XIR_TYPE_MAP:
        return source_type_has_container(types, node->element, 0) || source_type_has_container(types, node->result, 0);
    case XR_XIR_TYPE_ARRAY: case XR_XIR_TYPE_SET: case XR_XIR_TYPE_FIXED_ARRAY:
    case XR_XIR_TYPE_SLICE: case XR_XIR_TYPE_MUT_SLICE:
        return source_type_has_container(types, node->element, 0);
    default:
        return false;
    }
}

static const char *source_lent_reason(SourceKeeper keeper, bool own) {
    switch (keeper) {
    case SOURCE_KEEPER_NAME:
        return "a new name cannot keep it; write `ref` to use it in place, or `copy` for a value of its own";
    case SOURCE_KEEPER_NAMES:
        return "new names cannot keep its parts; take a `copy` apart";
    case SOURCE_KEEPER_RESULT: case SOURCE_KEEPER_YIELD:
        return own ? "it cannot be returned; return a `copy`, or take the parameter over with `move`" :
            "it cannot be returned; return a `copy`";
    case SOURCE_KEEPER_PLACE:
        return own ? "it cannot be stored; store a `copy`, or take the parameter over with `move`" :
            "it cannot be stored; store a `copy`";
    case SOURCE_KEEPER_PART:
        return own ? "it cannot be put into a new value; put a `copy` there, or take the parameter over with `move`" :
            "it cannot be put into a new value; put a `copy` there";
    case SOURCE_KEEPER_TASK:
        return "a task cannot have it, because it may run after the call; give the task a `copy`";
    case SOURCE_KEEPER_TAKER:
        return own ? "it cannot be handed over; hand over a `copy`, or take the parameter over with `move`" :
            "it cannot be handed over; hand over a `copy`";
    }
    return "";
}

static bool source_lent_refused(SourceContext *ctx, const XrHirLent *lent, SourceKeeper keeper) {
    const XrHirTreeView *view = &ctx->tree->view;
    const XrHirNode *root = &view->nodes[lent->root - 1];
    const bool named = root->kind == XR_HIR_NODE_REFERENCE || root->kind == XR_HIR_NODE_THIS;
    XrHirDefId definition = named ? root->data : 0;
    while (definition && view->definitions[definition - 1].target) definition = view->definitions[definition - 1].target;
    const XrHirDefinition *name = definition ? &view->definitions[definition - 1] : NULL;
    const bool own = name && name->kind == XR_HIR_DEF_PARAMETER && name->mode == XR_PARAM_READ &&
        !(name->flags & XR_HIR_DEF_REST) && lent->value == lent->root;
    const XrHirSpan at = source_value_start(ctx, lent->value);
    char text[256];
    snprintf(text, sizeof(text), "E0383: %s%.60s%s is only borrowed here, so %s", named ? "`" : "",
        root->kind == XR_HIR_NODE_THIS ? "this" : name ? source_tree_text(ctx, name->name) : "this view",
        named ? "`" : "", source_lent_reason(keeper, own));
    return source_fail_at(ctx, (int)at.line, (int)at.column, XR_XIR_BAD_TYPE, text);
}

/* A value that something else gets as well would have two owners. `place` reads it. */
static bool source_second_refused(SourceContext *ctx, const XrHirLent *place, SourceKeeper keeper) {
    const bool taken = keeper == SOURCE_KEEPER_TAKER;
    const XrHirTreeView *view = &ctx->tree->view;
    const XrHirNode *read = &view->nodes[place->value - 1];
    const bool forced = read->kind == XR_HIR_NODE_OPTIONAL_FORCE;
    if (forced) read = &view->nodes[view->links[read->first] - 1];
    const bool whole = read->kind == XR_HIR_NODE_REFERENCE;
    const char *text = whole ? source_variable_form(ctx, (const SourceNode *)read).name : "";
    XrHirDefId definition = whole ? read->data : 0;
    while (definition && view->definitions[definition - 1].target) definition = view->definitions[definition - 1].target;
    const XrHirDefinition *name = definition ? &view->definitions[definition - 1] : NULL;
    const bool own = name && !(name->flags & (XR_HIR_DEF_CAPTURED | XR_HIR_DEF_MODULE_LEVEL));
    const XrHirSpan at = source_value_start(ctx, place->value);
    char message[256];
    if (!whole) snprintf(message, sizeof(message), taken ?
        "E0397: this value stays where it is, so it cannot be handed over; hand over a `copy`, or use `exchange` to leave another value there" :
        "E0397: this value stays where it is; take a `copy`, or use `exchange` to leave another value there");
    else if (!own) snprintf(message, sizeof(message), taken ?
        "E0397: `%.60s` does not belong to this function, so it cannot be handed over; hand over a `copy`" :
        "E0397: `%.60s` does not belong to this function alone, so it keeps its value; take a `copy`", text);
    else if (keeper == SOURCE_KEEPER_TASK) snprintf(message, sizeof(message), "E0397: `%.60s` still has this value while the "
        "task runs; give the task a `copy`, or declare its parameter `move`", text);
    else if (forced) snprintf(message, sizeof(message), "E0397: `%.60s` still has this value after %s; "
        "write `(move %.60s)!` to give it away, or `copy` to keep it", text, taken ? "the call" : "this", text);
    else snprintf(message, sizeof(message), "E0397: `%.60s` still has this value after %s; "
        "write `move` to give it away, or `copy` to keep it", text, taken ? "the call" : "this");
    return source_fail_at(ctx, (int)at.line, (int)at.column, XR_XIR_BAD_TYPE, message);
}

/* An argument that its parameter takes over. A container that has a place already
 * would then have two owners, so the caller says which one it means. */
static bool source_handed_over(SourceContext *ctx, const SourceNode *argument, XrXirType type) {
    const XrHirTreeView *view = &ctx->tree->view;
    XrHirId value = source_row_ordinal(ctx, argument) + 1;
    if (view->nodes[value - 1].kind == XR_HIR_NODE_SPREAD) value = view->links[view->nodes[value - 1].first];
    XrHirLent place, lent;
    SourceExpectedType known;
    if (!source_applied_fields(ctx)) return false;
    if (!source_type_has_container(&ctx->types, type, 0) || !xr_hir_tree_placed(view, value, &place)) return true;
    /* A number that becomes a JSON value on the way holds no container. */
    if (!source_known_type(ctx, (const SourceNode *)&view->nodes[place.value - 1], &known)) return false;
    if (known.present && !source_type_has_container(&ctx->types, known.type, 0)) return true;
    if (xr_hir_tree_lent(view, place.value, &lent)) return source_lent_refused(ctx, &lent, SOURCE_KEEPER_TAKER);
    return source_second_refused(ctx, &place, SOURCE_KEEPER_TAKER);
}

/* `elements` asks for what a spread takes out of the value. */
static bool source_lent_free(SourceContext *ctx, XrHirId value, SourceKeeper keeper, bool elements) {
    const XrHirTreeView *view = &ctx->tree->view;
    XrHirLent lent, place;
    SourceExpectedType known;
    if (!value) return true;
    if (!xr_hir_tree_lent(view, value, &lent)) {
        /* What the function returns or throws leaves its variables empty. */
        if (!(keeper == SOURCE_KEEPER_RESULT ? xr_hir_tree_left(view, value, &place) : xr_hir_tree_placed(view, value, &place)))
            return true;
        if (!source_known_type(ctx, (const SourceNode *)&view->nodes[place.value - 1], &known)) return false;
        return !known.present || elements || place.parts || !source_type_has_parameter(&ctx->types, known.type, 0) ||
            source_second_refused(ctx, &place, keeper);
    }
    if (!source_known_type(ctx, (const SourceNode *)&view->nodes[lent.value - 1], &known)) return false;
    return !known.present || !source_lent_type(&ctx->types, known.type, elements || lent.parts ? SOURCE_LENT_ELEMENTS : SOURCE_LENT_WHOLE) ||
        source_lent_refused(ctx, &lent, keeper);
}

/* A struct literal takes the fields that it does not name from the spread. */
static bool source_lent_fields(SourceContext *ctx, const XrHirNode *literal, XrHirId spread) {
    const XrHirTreeView *view = &ctx->tree->view;
    const XrHirId whole = view->links[view->nodes[spread - 1].first];
    XrHirLent lent;
    SourceExpectedType known;
    if (!xr_hir_tree_lent(view, whole, &lent)) return true;
    if (!source_known_type(ctx, (const SourceNode *)&view->nodes[lent.value - 1], &known)) return false;
    const XrXirTypeNode *type = known.present ? xr_xir_type_node(&ctx->types, known.type) : NULL;
    if (!type || type->kind != XR_XIR_TYPE_NOMINAL) return true;
    const XrXirNominalDeclaration *declared = &ctx->nominals.declarations[type->nominal.declaration];
    for (uint32_t f = 0; f < type->nominal.field_count; ++f) {
        bool named = false;
        for (uint32_t i = 1; !named && literal->data && i < literal->count; ++i) {
            size_t length = 0;
            const char *name = xr_hir_tree_text(view, view->members[literal->data - 1 + i - 1].name, &length);
            named = length == declared->fields[f].name.length && !memcmp(name, declared->fields[f].name.bytes, length);
        }
        if (!named && source_type_has_container(&ctx->types, type->nominal.fields[f], 0))
            return source_lent_refused(ctx, &lent, SOURCE_KEEPER_PART);
    }
    return true;
}

static bool source_lent_parts(SourceContext *ctx, const XrHirNode *literal, uint32_t first) {
    const XrHirTreeView *view = &ctx->tree->view;
    for (uint32_t i = first; i < literal->count; ++i) {
        const XrHirId part = view->links[literal->first + i];
        const bool spread = part && view->nodes[part - 1].kind == XR_HIR_NODE_SPREAD;
        if (spread && literal->kind == XR_HIR_NODE_AGGREGATE ? !source_lent_fields(ctx, literal, part) :
            !source_lent_free(ctx, spread ? view->links[view->nodes[part - 1].first] : part, SOURCE_KEEPER_PART, spread))
            return false;
    }
    return true;
}

/* What one node of the tree keeps. */
static bool source_lent_node(SourceContext *ctx, const XrHirNode *node) {
    const XrHirTreeView *view = &ctx->tree->view;
    const XrHirId first = node->count ? view->links[node->first] : 0;
    switch ((XrHirNodeKind)node->kind) {
    case XR_HIR_NODE_BIND: {
        const XrHirDefinition *name = &view->definitions[node->data - 1];
        return name->whole || name->flags & XR_HIR_DEF_BORROWED ||
            source_lent_free(ctx, first, first && view->nodes[first - 1].kind == XR_HIR_NODE_PROJECT ?
                SOURCE_KEEPER_NAMES : SOURCE_KEEPER_NAME, false);
    }
    case XR_HIR_NODE_ASSIGN:
        return source_lent_free(ctx, view->links[node->first + 1], SOURCE_KEEPER_PLACE, false);
    /* Tasks that start inside take what is provided with them. */
    case XR_HIR_NODE_PROVIDE:
        for (uint32_t i = 1; i + 1 < node->count; i += 2)
            if (view->links[node->first + i] &&
                !source_lent_free(ctx, view->links[node->first + i + 1], SOURCE_KEEPER_PLACE, false)) return false;
        return true;
    case XR_HIR_NODE_RETURN: case XR_HIR_NODE_THROW:
        return source_lent_free(ctx, first, SOURCE_KEEPER_RESULT, false);
    case XR_HIR_NODE_YIELD:
        return source_lent_free(ctx, first, SOURCE_KEEPER_YIELD, false);
    case XR_HIR_NODE_ARRAY: case XR_HIR_NODE_TUPLE: case XR_HIR_NODE_MAP:
        return source_lent_parts(ctx, node, 0);
    case XR_HIR_NODE_ARRAY_REPEAT:
        return source_lent_free(ctx, first, SOURCE_KEEPER_PART, false);
    case XR_HIR_NODE_AGGREGATE: case XR_HIR_NODE_VARIANT:
        return source_lent_parts(ctx, node, 1);
    case XR_HIR_NODE_GO: {
        const XrHirNode *call = first ? &view->nodes[first - 1] : NULL;
        for (uint32_t i = 1; call && call->kind == XR_HIR_NODE_CALL && i < call->count; ++i)
            if (!source_lent_free(ctx, view->links[call->first + i], SOURCE_KEEPER_TASK, false)) return false;
        return true;
    }
    default:
        return true;
    }
}

/* Every module that has a program. The nodes of a module stand in one row. */
static bool source_lent_values(SourceContext *ctx) {
    if (!source_applied_fields(ctx)) return false;
    for (uint32_t m = 0; ctx->tree && m < ctx->tree->view.module_count; ++m) {
        const XrHirModule *module = &ctx->tree->view.modules[m];
        for (uint32_t n = 0; module->root && n < module->node_count; ++n) {
            const XrHirNode *node = &ctx->tree->view.nodes[module->first_node - 1 + n];
            if (node->flags & XR_HIR_FLAG_GONE) continue;
            ctx->module = m;
            if (source_lent_node(ctx, node)) continue;
            ctx->failed_statement = 0;
            if (!source_mistakes_collected(ctx) || !source_mistake_take(ctx, false)) return false;
            source_link_nodes(ctx->tree);
        }
        if (!source_request_poll(ctx, NULL)) return false;
    }
    return true;
}
