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
 *   one it gives away as well. So does the owner of a value that takes many
 *   bytes where it stands, because each copy has to move them all. A value of a
 *   type that is declared `move` exists once, so for it a copy is no way out.
 */
typedef enum SourceKeeper {
    SOURCE_KEEPER_NAME, SOURCE_KEEPER_NAMES, SOURCE_KEEPER_RESULT, SOURCE_KEEPER_YIELD, SOURCE_KEEPER_PLACE, SOURCE_KEEPER_PART, SOURCE_KEEPER_TASK,
    SOURCE_KEEPER_THREAD, SOURCE_KEEPER_TAKER
} SourceKeeper;

static bool source_container_open(void *context, XrXirType type) {
    SourceContext *ctx = context;
    XrXirDeclarations declarations;
    const XrXirModule module = source_module_view(ctx, &declarations);
    const XrXirProofContext proof = {&module, {XR_XIR_CONTEXT_FUNCTION, ctx->function, 0}};
    return xir_parameter_may_hold_values(&ctx->compile, &proof, type);
}
static bool source_container_once(void *context, XrXirType type) {
    return source_type_once(context, type);
}
static XrXirContainerQuery source_container_query(SourceContext *ctx) {
    return (XrXirContainerQuery){&ctx->types, source_container_open, ctx, source_container_once};
}

/* Whether values of this type have a container in them, or could have one. */
static bool source_type_has_container(SourceContext *ctx, XrXirType type) {
    const XrXirContainerQuery query = source_container_query(ctx);
    return xr_xir_type_has_container(&query, type);
}

/* An open field requires a word even with a Copyable promise. */
static bool source_type_stands_alone(SourceContext *ctx, XrXirType type) {
    const XrXirContainerQuery query = source_container_query(ctx);
    return xr_xir_type_needs_transfer(&query, type);
}

/* Whether what is lent of a value of this type has a container in it. The
 * elements of a tuple are its parts, which all have types of their own. */
static bool source_lent_type(SourceContext *ctx, XrXirType type, SourceLent lent) {
    if (lent == SOURCE_LENT_WHOLE) return source_type_has_container(ctx, type);
    const XrXirTypeNode *node = lent == SOURCE_LENT_ELEMENTS ? xr_xir_type_node(&ctx->types, type) : NULL;
    if (!node) return false;
    switch (node->kind) {
    case XR_XIR_TYPE_MAP:
        return source_type_has_container(ctx, node->element) || source_type_has_container(ctx, node->result);
    case XR_XIR_TYPE_ARRAY: case XR_XIR_TYPE_SET: case XR_XIR_TYPE_FIXED_ARRAY:
    case XR_XIR_TYPE_SLICE: case XR_XIR_TYPE_MUT_SLICE:
        return source_type_has_container(ctx, node->element);
    case XR_XIR_TYPE_TUPLE:
        return source_type_has_container(ctx, type);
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
    case SOURCE_KEEPER_THREAD:
        return "a thread cannot have it, because it may run after the call; give the thread a `copy`";
    case SOURCE_KEEPER_TAKER:
        return own ? "it cannot be handed over; hand over a `copy`, or take the parameter over with `move`" :
            "it cannot be handed over; hand over a `copy`";
    }
    return "";
}

/* What runs with the value that it is given, or NULL for any other keeper. */
static const char *source_keeper_runs(SourceKeeper keeper) {
    return keeper == SOURCE_KEEPER_TASK ? "task" : keeper == SOURCE_KEEPER_THREAD ? "thread" : NULL;
}

/* The same for a value that cannot be copied. */
static const char *source_lent_once_reason(SourceKeeper keeper, bool own) {
    switch (keeper) {
    case SOURCE_KEEPER_NAME:
        return "a new name cannot keep it; write `ref` to use it in place";
    case SOURCE_KEEPER_NAMES:
        return "new names cannot keep its parts; read them in place";
    case SOURCE_KEEPER_RESULT: case SOURCE_KEEPER_YIELD:
        return own ? "it cannot be returned; take the parameter over with `move`" : "it cannot be returned";
    case SOURCE_KEEPER_PLACE:
        return own ? "it cannot be stored; take the parameter over with `move`" : "it cannot be stored";
    case SOURCE_KEEPER_PART:
        return own ? "it cannot be put into a new value; take the parameter over with `move`" : "it cannot be put into a new value";
    case SOURCE_KEEPER_TASK:
        return "a task cannot have it, because it may run after the call";
    case SOURCE_KEEPER_THREAD:
        return "a thread cannot have it, because it may run after the call";
    case SOURCE_KEEPER_TAKER:
        return own ? "it cannot be handed over; take the parameter over with `move`" : "it cannot be handed over";
    }
    return "";
}

/* The name of the type that makes a value of `type` impossible to copy, or an
 * empty text. */
static bool source_once_name(SourceContext *ctx, XrXirType type, char *name, size_t capacity) {
    XrXirType once = xr_xir_type_move_only(&ctx->types, type);
    const XrXirTypeNode *node = xr_xir_type_node(&ctx->types, type);
    if (once == XR_XIR_UNIT && node && node->kind == XR_XIR_TYPE_NOMINAL && node->parameter_span && source_type_once(ctx, type))
        once = type;
    SourceCollectionText text = {name, 0, capacity - 1};
    if (once != XR_XIR_UNIT) (void)source_type_text(ctx, (XrValueFormatSink){&text, source_collection_write}, once, true);
    name[text.used] = '\0';
    return ctx->diagnostic.status == XR_XIR_OK;
}

static bool source_lent_refused(SourceContext *ctx, const XrHirLent *lent, SourceKeeper keeper, XrXirType type) {
    const XrHirTreeView *view = &ctx->tree->view;
    const XrHirNode *root = &view->nodes[lent->root - 1];
    const bool named = root->kind == XR_HIR_NODE_REFERENCE || root->kind == XR_HIR_NODE_THIS;
    XrHirDefId definition = named ? root->data : 0;
    while (definition && view->definitions[definition - 1].target) definition = view->definitions[definition - 1].target;
    const XrHirDefinition *name = definition ? &view->definitions[definition - 1] : NULL;
    const bool own = name && name->kind == XR_HIR_DEF_PARAMETER && name->mode == XR_PARAM_READ &&
        !(name->flags & XR_HIR_DEF_REST) && lent->value == lent->root;
    const XrHirSpan at = source_value_start(ctx, lent->value);
    char text[320], once[80];
    if (!source_once_name(ctx, type, once, sizeof(once))) return false;
    snprintf(text, sizeof(text), "E0383: %s%.60s%s is only borrowed here%s%s%s, so %s", named ? "`" : "",
        root->kind == XR_HIR_NODE_THIS ? "this" : name ? source_tree_text(ctx, name->name) : "this view",
        named ? "`" : "", *once ? " and a `" : "", once, *once ? "` cannot be copied" : "",
        *once ? source_lent_once_reason(keeper, own) : source_lent_reason(keeper, own));
    return source_fail_at(ctx, (int)at.line, (int)at.column, XR_XIR_BAD_TYPE, text);
}

/* Who has a value that something reads. */
typedef struct SourceHolder {
    const char *text;
    const XrHirDefinition *name; /* none when it is a part of something */
    bool forced;                 /* read with `!` */
    bool own;                    /* the function can move it out of the name */
    bool lends;                  /* `ref` takes it as it is written */
} SourceHolder;
static SourceHolder source_holder(SourceContext *ctx, const XrHirLent *place) {
    const XrHirTreeView *view = &ctx->tree->view;
    const XrHirNode *read = &view->nodes[place->value - 1];
    SourceHolder holder = {.text = "", .forced = read->kind == XR_HIR_NODE_OPTIONAL_FORCE};
    if (holder.forced) read = &view->nodes[view->links[read->first] - 1];
    holder.lends = !holder.forced || read->kind != XR_HIR_NODE_CALL;
    if (read->kind != XR_HIR_NODE_REFERENCE) return holder;
    holder.text = source_variable_form(ctx, (const SourceNode *)read).name;
    XrHirDefId definition = read->data;
    while (definition && view->definitions[definition - 1].target) definition = view->definitions[definition - 1].target;
    holder.name = definition ? &view->definitions[definition - 1] : NULL;
    holder.own = holder.name && !(holder.name->flags & (XR_HIR_DEF_CAPTURED | XR_HIR_DEF_MODULE_LEVEL));
    return holder;
}

/* A pattern or a loop names a part of a value that some variable keeps. */
static void source_part_stays(const char *part, const char *once, char *text, size_t capacity) {
    snprintf(text, capacity, "E0397: `%.60s` is a part of a value that stays where it is%s%s%s; "
        "write `move` in front of that value to take it apart", part, *once ? " and a `" : "", once, *once ? "` cannot be copied" : "");
}

/* The same for a value that cannot be copied, of a type with the name `once`. */
static void source_second_once(const SourceHolder *holder, SourceKeeper keeper, const char *once, char *text, size_t capacity) {
    const bool named = keeper == SOURCE_KEEPER_NAME, whole = *holder->text != 0;
    const char *runs = source_keeper_runs(keeper);
    const bool stays = whole && holder->name && !(holder->name->flags & XR_HIR_DEF_MUTABLE);
    if (!whole) snprintf(text, capacity, "E0397: this value stays where it is and a `%s` cannot be copied; "
        "use `exchange` to leave another value there%s", once, named ? ", or `ref` to use it in place" : "");
    else if (!holder->own) snprintf(text, capacity, "E0397: `%.60s` does not belong to this function alone and a `%s` cannot be "
        "copied%s%s", holder->text, once, stays ? "" : "; use `exchange` to leave another value there",
        !named ? "" : stays ? "; write `ref` to use it in place" : ", or `ref` to use it in place");
    else if (runs) snprintf(text, capacity, "E0397: `%.60s` still has this value while the %s runs and a "
        "`%s` cannot be copied; write `move` and declare the parameter of the %s `move`", holder->text, runs, once, runs);
    else snprintf(text, capacity, "E0397: `%.60s` still has this value after %s and a `%s` cannot be copied; "
        "write `%smove %.60s%s` to give it away%s", holder->text, keeper == SOURCE_KEEPER_TAKER ? "the call" : "this", once,
        holder->forced ? "(" : "", holder->text, holder->forced ? ")!" : "", named ? ", or `ref` to use it in place" : "");
}

/* A value that something else gets as well would have two owners. `place` reads it. */
static bool source_second_refused(SourceContext *ctx, const XrHirLent *place, SourceKeeper keeper, XrXirType type) {
    const bool taken = keeper == SOURCE_KEEPER_TAKER;
    const SourceHolder holder = source_holder(ctx, place);
    const bool forced = holder.forced, whole = *holder.text != 0, own = holder.own;
    const char *text = holder.text, *runs = source_keeper_runs(keeper);
    const XrHirSpan at = source_value_start(ctx, place->value);
    char message[400], once[80];
    if (!source_once_name(ctx, type, once, sizeof(once))) return false;
    XrHirLent keeps;
    if (*once && holder.name && holder.name->whole && xr_hir_tree_placed(&ctx->tree->view, holder.name->whole, &keeps))
        source_part_stays(text, once, message, sizeof(message));
    else if (*once) source_second_once(&holder, keeper, once, message, sizeof(message));
    else if (!whole) snprintf(message, sizeof(message), taken ?
        "E0397: this value stays where it is, so it cannot be handed over; hand over a `copy`, or use `exchange` to leave another value there" :
        "E0397: this value stays where it is; take a `copy`, or use `exchange` to leave another value there");
    else if (!own) snprintf(message, sizeof(message), taken ?
        "E0397: `%.60s` does not belong to this function, so it cannot be handed over; hand over a `copy`" :
        "E0397: `%.60s` does not belong to this function alone, so it keeps its value; take a `copy`", text);
    else if (runs) snprintf(message, sizeof(message), "E0397: `%.60s` still has this value while the "
        "%s runs; give the %s a `copy`, or declare its parameter `move`", text, runs, runs);
    else if (forced) snprintf(message, sizeof(message), "E0397: `%.60s` still has this value after %s; "
        "write `(move %.60s)!` to give it away, or `copy` to keep it", text, taken ? "the call" : "this", text);
    else snprintf(message, sizeof(message), "E0397: `%.60s` still has this value after %s; "
        "write `move` to give it away, or `copy` to keep it", text, taken ? "the call" : "this");
    return source_fail_at(ctx, (int)at.line, (int)at.column, XR_XIR_BAD_TYPE, message);
}

/* Whether there may be only one of a value of this type in this function. */
static bool source_type_once(SourceContext *ctx, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(&ctx->types, type);
    if (!xr_xir_type_is_parameter(type) && (!node || !node->parameter_span))
        return xr_xir_type_move_only(&ctx->types, type) != XR_XIR_UNIT;
    XrXirDeclarations declarations;
    const XrXirModule module = source_module_view(ctx, &declarations);
    const XrXirProofContext proof = {&module, {XR_XIR_CONTEXT_FUNCTION, ctx->function, 0}};
    return !source_obligation_holds(ctx, &proof, type, XR_XIR_CONSTRAINT_COPYABLE);
}

/* Whether a function value that outlives the call can have a value that it uses.
 * The value has its type in `function`, and a variable has a Cell around it. */
static uint8_t source_capture_kind(SourceContext *ctx, uint32_t function, XrXirType type, SourceLent lent) {
    if (lent == SOURCE_LENT_TURN) return XR_XIR_ESCAPE_CAPTURE_TURN;
    const uint32_t current = ctx->function;
    const XrXirType held = xr_xir_type_is_cell(&ctx->types, type) ? xr_xir_cell_element(&ctx->types, type) : type;
    ctx->function = function;
    const bool once = source_type_once(ctx, held);
    ctx->function = current;
    return once ? XR_XIR_ESCAPE_CAPTURE_ONCE :
        source_lent_type(ctx, held, lent) || (lent == SOURCE_LENT_WHOLE &&
        xr_xir_type_inline_bytes(&ctx->types, held) > XR_XIR_COPY_BYTES) ? XR_XIR_ESCAPE_CAPTURE_LENT :
        lent == SOURCE_LENT_MOVED ? XR_XIR_ESCAPE_CAPTURE_MOVED : XR_XIR_ESCAPE_CAPTURE_FREE;
}

/* A function value that is started gives what it uses to the task or the thread.
 * `object` is what the value of a method has instead of captures. */
static bool source_started_capture(SourceContext *ctx, SourceNode *site, uint32_t target, uint32_t ordinal,
    const SourceMethodObject *object) {
    const SourceFunction *body = &ctx->bodies[target];
    if (!source_applied_fields(ctx)) return false;
    if (!object && (!body->capture_lent || ordinal >= body->capture_count)) return true;
    const uint32_t function = object ? ctx->function : target;
    const XrXirType type = object ? object->type : ctx->functions[target].parameters[ordinal];
    const uint8_t kind = source_capture_kind(ctx, function, type, object ? object->lent : body->capture_lent[ordinal]);
    /* A started function gets a second value of a constant, so a later `move` of it changes nothing there. */
    if (kind == XR_XIR_ESCAPE_CAPTURE_FREE || kind == XR_XIR_ESCAPE_CAPTURE_MOVED) return ctx->diagnostic.status == XR_XIR_OK;
    char message[sizeof(ctx->diagnostic.message)];
    (void)xr_xir_escape_capture_text(&ctx->types, type, kind, object ? object->name : body->capture_names[ordinal],
        "a task or thread", message, sizeof(message));
    return source_fail(ctx, site, XR_XIR_BAD_TYPE, message);
}

static const char *source_physical_name(SourceContext *, uint32_t, uint32_t);
/* The same for the variables of the script that the body uses in their slots. */
static bool source_generator_slots(SourceContext *ctx, uint32_t producer) {
    for (XrHirDefId at = 0; (at = source_captured_given(ctx, producer, at)) != 0;) {
        if (!source_request_poll(ctx, ctx->bodies[producer].node)) return false;
        const XrHirDefinition *row = source_captured_binding(ctx, at);
        const char *name = source_tree_text(ctx, row->name);
        const SourceName *symbol = find_name(ctx, ctx->names[ctx->graph->entry_index], name);
        const bool once = symbol && symbol->kind == SOURCE_SLOT && source_type_once(ctx, symbol->type);
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
        if (!once && !(row->flags & XR_HIR_DEF_MUTABLE)) continue;
        char message[sizeof(ctx->diagnostic.message)];
        (void)xr_xir_escape_capture_text(&ctx->types, symbol ? symbol->type : XR_XIR_UNIT, XR_XIR_ESCAPE_CAPTURE_MOVED, name,
            "the Iterator that it makes", message, sizeof(message));
        return source_fail(ctx, ctx->bodies[producer].node, XR_XIR_BAD_TYPE, message);
    }
    return true;
}
/* The body of a generator starts with the first element and ends with its
 * Iterator, so the Iterator keeps what the body uses. It gets a value of its
 * own of everything but a variable of the function around it, which the two
 * share. */
static bool source_generator_keeps(SourceContext *ctx, uint32_t producer) {
    const XrXirFunction *function = &ctx->functions[producer];
    const SourceFunction *body = &ctx->bodies[producer];
    if (!source_applied_fields_all(ctx)) return false;
    for (uint32_t p = 0; p < function->parameter_count; ++p) {
        if (!source_request_poll(ctx, body->node)) return false;
        const XrXirType type = function->parameters[p];
        const bool captured = p < body->capture_count;
        if (!captured && xr_xir_declared_parameter_mode(&ctx->types, type, function->consume_parameters,
            function->consume_parameter_count, p) == XR_PARAM_MOVE) continue;
        const uint8_t kind = source_capture_kind(ctx, producer, type, captured ? body->capture_lent[p] : SOURCE_LENT_NOT);
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
        const bool shared = xr_xir_type_is_cell(&ctx->types, type) &&
            (kind == XR_XIR_ESCAPE_CAPTURE_TURN || kind == XR_XIR_ESCAPE_CAPTURE_MOVED);
        if (!shared && kind != XR_XIR_ESCAPE_CAPTURE_ONCE) continue;
        char message[sizeof(ctx->diagnostic.message)], once[80];
        const char *name = source_physical_name(ctx, producer, p);
        if (captured)
            (void)xr_xir_escape_capture_text(&ctx->types, type, kind, name, "the Iterator that it makes", message, sizeof(message));
        else if (!source_once_name(ctx, type, once, sizeof(once)))
            return false;
        else
            snprintf(message, sizeof(message), "E0383: the Iterator keeps `%.60s`, which is only borrowed here, and %s%s%s%s",
                name ? name : "a parameter", *once ? "a `" : "nothing says that its value can be copied", once,
                *once ? "` cannot be copied" : "", name && !strcmp(name, "this") ? "" : "; take the parameter over with `move`");
        return source_fail(ctx, body->node, XR_XIR_BAD_TYPE, message);
    }
    return true;
}

/* A name for a part of a value cannot give that part away when somebody else
 * owns the value, nor when the value keeps the part and there may be only one. */
static bool source_move_part(SourceContext *ctx, const SourceNode *name, XrXirType type) {
    const XrHirTreeView *view = &ctx->tree->view;
    XrHirDefId definition = name->row.data;
    while (definition && view->definitions[definition - 1].target) definition = view->definitions[definition - 1].target;
    const XrHirDefinition *part = definition ? &view->definitions[definition - 1] : NULL;
    if (!part || part->kind != XR_HIR_DEF_BINDING || !part->whole) return true;
    const XrHirSpan at = source_value_start(ctx, source_row_ordinal(ctx, name) + 1);
    const bool once = source_type_once(ctx, type);
    char message[400], type_name[80];
    XrHirLent place;
    if (!source_once_name(ctx, type, type_name, sizeof(type_name))) return false;
    if (part->flags & XR_HIR_DEF_LENT && (once || source_type_has_container(ctx, type)))
        snprintf(message, sizeof(message), "E0383: `%.60s` is a part of a value that is only borrowed here, so it cannot be "
            "given away%s", source_variable_form(ctx, name).name, once ? "" : "; use `copy`");
    else if (once && xr_hir_tree_placed(view, part->whole, &place))
        source_part_stays(source_variable_form(ctx, name).name, type_name, message, sizeof(message));
    else
        return true;
    return source_fail_at(ctx, (int)at.line, (int)at.column, XR_XIR_BAD_TYPE, message);
}

/* The ways out of a copy that needs a word. `second` is what makes a second
 * value, and `alone` tells that a new name would stand for nothing else. */
static void source_large_ways(SourceKeeper keeper, const SourceHolder *holder, const char *second, bool alone,
    char *text, size_t capacity) {
    const XrHirDefinition *name = holder->name;
    const bool borrowed = name && (name->flags & (XR_HIR_DEF_BORROWED | XR_HIR_DEF_LENT) ||
        (name->kind == XR_HIR_DEF_PARAMETER && name->mode != XR_PARAM_MOVE));
    const char *runs = source_keeper_runs(keeper);
    char given[160] = "", place[80] = "`ref`";
    if (name) snprintf(place, sizeof(place), "`ref %.60s%s`", holder->text, holder->forced ? "!" : "");
    if (holder->own && !borrowed)
        snprintf(given, sizeof(given), holder->forced ? "`(move %.60s)!` to give it away" : "`move %.60s` to give it away", holder->text);
    if (keeper == SOURCE_KEEPER_NAMES)
        snprintf(text, capacity, "read its parts in place, or take a `copy` apart");
    else if (runs)
        snprintf(text, capacity, "give the %s %s, or declare its parameter `move`", runs, second);
    else if (keeper == SOURCE_KEEPER_NAME && alone && holder->lends)
        snprintf(text, capacity, "write %s to use it in place%s%s, or %s for a second one", place, *given ? ", " : "", given, second);
    else if (*given)
        snprintf(text, capacity, "write %s, or %s for a second one", given, second);
    else
        snprintf(text, capacity, "write %s for a second one%s", second, borrowed && name->kind == XR_HIR_DEF_PARAMETER &&
            name->mode == XR_PARAM_READ && !(name->flags & XR_HIR_DEF_REST) ? ", or take the parameter over with `move`" : "");
}

/* A value that takes more bytes than the language copies without a word. */
static bool source_large_refused(SourceContext *ctx, const XrHirLent *place, SourceKeeper keeper, XrXirType type,
    bool alone) {
    const SourceHolder holder = source_holder(ctx, place);
    const XrXirTypeNode *node = xr_xir_type_node(&ctx->types, type);
    const XrHirSpan at = source_value_start(ctx, place->value);
    char kind[80], named[80] = "this value", second[240] = "`copy`", ways[560], message[880];
    SourceCollectionText text = {kind, 0, sizeof(kind) - 1};
    const bool written = source_type_text(ctx, (XrValueFormatSink){&text, source_collection_write}, type, true);
    kind[text.used] = '\0';
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    if (holder.name) snprintf(named, sizeof(named), "`%.60s%s`", holder.text, holder.forced ? "!" : "");
    if (holder.name && !holder.forced) snprintf(second, sizeof(second), "`copy %.60s`", holder.text);
    if (holder.name && !holder.forced && written && node && node->kind == XR_XIR_TYPE_NOMINAL && !node->nominal.argument_count &&
        ctx->nominals.declarations[node->nominal.declaration].kind == XR_XIR_NOMINAL_STRUCT)
        snprintf(second, sizeof(second), "`copy %.60s` or `%s{...%.60s}`", holder.text, kind, holder.text);
    source_large_ways(keeper, &holder, second, alone, ways, sizeof(ways));
    snprintf(message, sizeof(message), "E0330: %s takes %u bytes%s%s%s, and no more than %u are copied without a word; %s", named,
        xr_xir_type_inline_bytes(&ctx->types, type), written ? " as a `" : "", written ? kind : "", written ? "`" : "",
        XR_XIR_COPY_BYTES, ways);
    return source_fail_at(ctx, (int)at.line, (int)at.column, XR_XIR_BAD_TYPE, message);
}

/* Whether the bytes of a value ask for a word before it is copied. A spread
 * copies the parts of a tuple, so each of them counts alone. The elements that
 * it takes out of a container do not count, as in any copy of a container. */
static bool source_type_is_large(SourceContext *ctx, XrXirType type, bool elements) {
    const XrXirTypeNode *node = elements ? xr_xir_type_node(&ctx->types, type) : NULL;
    if (!elements) return xr_xir_type_inline_bytes(&ctx->types, type) > XR_XIR_COPY_BYTES;
    for (uint32_t i = 0; node && node->kind == XR_XIR_TYPE_TUPLE && i < node->parameter_count; ++i)
        if (xr_xir_type_inline_bytes(&ctx->types, node->parameters[i].type) > XR_XIR_COPY_BYTES) return true;
    return false;
}

static bool source_copied_freely(SourceContext *ctx, const XrHirLent *place, XrHirId value, SourceKeeper keeper, XrXirType type,
    bool elements) {
    return !source_type_is_large(ctx, type, elements) ||
        source_large_refused(ctx, place, keeper, type, place->value == value);
}

/* The keeper sees the entire expression. The copy rules concern the particular
 * place it reads, before an arm becomes a member of a union. */
typedef struct SourceKeptValue {
    SourceContext *ctx;
    XrHirId value;
    SourceKeeper keeper;
    bool elements;
    XrXirType argument;
} SourceKeptValue;

static bool source_kept_place(void *context, XrHirLent place) {
    const SourceKeptValue *check = context;
    SourceContext *ctx = check->ctx;
    const XrHirTreeView *view = &ctx->tree->view;
    const SourceKeeper keeper = check->keeper;
    SourceExpectedType known;
    if (keeper == SOURCE_KEEPER_TAKER && !source_applied_fields(ctx)) return false;
    if (!source_known_type(ctx, (const SourceNode *)&view->nodes[place.value - 1], &known)) return false;
    if (keeper == SOURCE_KEEPER_TAKER) {
        /* A number that becomes a JSON value on the way holds no container. */
        const XrXirType type = known.present ? known.type : check->argument;
        if (!source_type_has_container(ctx, check->argument) || (known.present && !source_type_has_container(ctx, type)))
            return source_copied_freely(ctx, &place, check->value, keeper, type, false);
        return place.borrowed ? source_lent_refused(ctx, &place, keeper, type) :
            source_second_refused(ctx, &place, keeper, type);
    }
    if (!known.present) return true;
    if (place.borrowed) {
        const SourceLent lent = check->elements || place.parts ? SOURCE_LENT_ELEMENTS : SOURCE_LENT_WHOLE;
        if (source_lent_type(ctx, known.type, lent)) return source_lent_refused(ctx, &place, keeper, known.type);
    } else if (!place.parts && source_type_stands_alone(ctx, known.type)) {
        return source_second_refused(ctx, &place, keeper, known.type);
    }
    return place.parts || source_copied_freely(ctx, &place, check->value, keeper, known.type, check->elements);
}

/* An argument that its parameter takes over. A container that has a place already
 * would then have two owners, so the caller says which one it means. */
static bool source_handed_over(SourceContext *ctx, const SourceNode *argument, XrXirType type) {
    const XrHirTreeView *view = &ctx->tree->view;
    XrHirId value = source_row_ordinal(ctx, argument) + 1;
    if (view->nodes[value - 1].kind == XR_HIR_NODE_SPREAD) value = view->links[view->nodes[value - 1].first];
    SourceKeptValue check = {ctx, value, SOURCE_KEEPER_TAKER, false, type};
    return xr_hir_tree_check_places(view, value, false, source_kept_place, &check);
}

/* `elements` asks for what a spread takes out of the value. Those of a container
 * can always be copied, and a tuple stands alone when a part of it does. */
static bool source_lent_free(SourceContext *ctx, XrHirId value, SourceKeeper keeper, bool elements) {
    SourceKeptValue check = {ctx, value, keeper, elements, XR_XIR_UNIT};
    return xr_hir_tree_check_places(&ctx->tree->view, value, keeper == SOURCE_KEEPER_RESULT, source_kept_place, &check);
}

typedef struct SourceFieldSpread {
    SourceContext *ctx;
    const XrHirNode *literal;
} SourceFieldSpread;

/* A struct literal takes the fields that it does not name from the spread. */
static bool source_lent_fields(void *context, XrHirLent lent) {
    const SourceFieldSpread *check = context;
    SourceContext *ctx = check->ctx;
    const XrHirNode *literal = check->literal;
    const XrHirTreeView *view = &ctx->tree->view;
    SourceExpectedType known;
    const bool borrowed = lent.borrowed;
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
        if (named) continue;
        if (!borrowed && source_type_stands_alone(ctx, type->nominal.fields[f]))
            return source_second_refused(ctx, &lent, SOURCE_KEEPER_PART, type->nominal.fields[f]);
        if (borrowed && source_type_has_container(ctx, type->nominal.fields[f]))
            return source_lent_refused(ctx, &lent, SOURCE_KEEPER_PART, type->nominal.fields[f]);
    }
    if (source_type_once(ctx, known.type)) {
        /* Even a struct with only scalar fields may itself be unique. */
        const SourceHolder holder = source_holder(ctx, &lent);
        const XrHirSpan at = source_value_start(ctx, lent.value);
        const bool parameter = borrowed && holder.name && holder.name->kind == XR_HIR_DEF_PARAMETER &&
            holder.name->mode == XR_PARAM_READ;
        char message[320], once[80];
        if (!source_once_name(ctx, known.type, once, sizeof(once))) return false;
        if (holder.name && !holder.forced && (!borrowed || parameter))
            snprintf(message, sizeof(message), "E0397: a `%s` cannot be copied by a spread; %s`...move %.60s`%s", once,
                parameter ? "take the parameter over with `move` and write " : "write ", holder.text,
                parameter ? "" : " to give it away");
        else
            snprintf(message, sizeof(message), "E0397: a `%s` cannot be copied by a spread; spread an owned value with `move`", once);
        return source_fail_at(ctx, (int)at.line, (int)at.column, XR_XIR_BAD_TYPE, message);
    }
    return true;
}

static bool source_lent_parts(SourceContext *ctx, const XrHirNode *literal, uint32_t first) {
    const XrHirTreeView *view = &ctx->tree->view;
    for (uint32_t i = first; i < literal->count; ++i) {
        const XrHirId part = view->links[literal->first + i];
        const bool spread = part && view->nodes[part - 1].kind == XR_HIR_NODE_SPREAD;
        const XrHirId value = spread ? view->links[view->nodes[part - 1].first] : part;
        if (spread && literal->kind == XR_HIR_NODE_AGGREGATE) {
            SourceFieldSpread check = {ctx, literal};
            if (!xr_hir_tree_check_places(view, value, false, source_lent_fields, &check)) return false;
        } else if (!source_lent_free(ctx, value, SOURCE_KEEPER_PART, spread)) return false;
    }
    return true;
}

/* The object that a call of a method hands over with the arguments. */
static XrHirId source_lent_object(const XrHirTreeView *view, const XrHirNode *call) {
    const XrHirNode *callee = call->count && view->links[call->first] ? &view->nodes[view->links[call->first] - 1] : NULL;
    if (!callee || callee->kind != XR_HIR_NODE_FIELD || !callee->count || !callee->member) return 0;
    const XrHirDefId member = view->members[callee->member - 1].target;
    return member && view->definitions[member - 1].kind == XR_HIR_DEF_FIELD ? 0 : view->links[callee->first];
}

/* What `go` or a thread starts gets the arguments of its call. A function value
 * without a call takes none, and says itself what it uses. */
static bool source_lent_started(SourceContext *ctx, XrHirId started, SourceKeeper keeper) {
    const XrHirTreeView *view = &ctx->tree->view;
    const XrHirNode *call = started ? &view->nodes[started - 1] : NULL;
    if (!call || call->kind != XR_HIR_NODE_CALL) return true;
    if (!source_lent_free(ctx, source_lent_object(view, call), keeper, false)) return false;
    for (uint32_t i = 1; i < call->count; ++i) {
        const XrHirId argument = view->links[call->first + i];
        const bool spread = argument && view->nodes[argument - 1].kind == XR_HIR_NODE_SPREAD;
        if (!source_lent_free(ctx, spread ? view->links[view->nodes[argument - 1].first] : argument, keeper, spread))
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
    /* What a field starts with. */
    case XR_HIR_NODE_MEMBER:
        return source_lent_free(ctx, first, SOURCE_KEEPER_PLACE, false);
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
    case XR_HIR_NODE_TUPLE:
        /* A comparison of literals borrows the arguments directly. */
        return (node->flags & XR_HIR_FLAG_TUPLE_ARGUMENTS) || source_lent_parts(ctx, node, 0);
    case XR_HIR_NODE_ARRAY: case XR_HIR_NODE_MAP:
        return source_lent_parts(ctx, node, 0);
    case XR_HIR_NODE_ARRAY_REPEAT:
        return source_lent_free(ctx, first, SOURCE_KEEPER_PART, false);
    case XR_HIR_NODE_AGGREGATE: case XR_HIR_NODE_VARIANT:
        return source_lent_parts(ctx, node, 1);
    case XR_HIR_NODE_GO:
        return source_lent_started(ctx, first, SOURCE_KEEPER_TASK);
    case XR_HIR_NODE_CALL:
        return !(node->flags & XR_HIR_FLAG_THREAD) || node->count < 2 ||
            source_lent_started(ctx, view->links[node->first + 1], SOURCE_KEEPER_THREAD);
    default:
        return true;
    }
}

/* Function roots introduce their own type parameters. A parent precedes
 * its children, so each child inherits its scope unless it starts another. */
static bool source_lent_walk(SourceContext *ctx, uint32_t *owners) {
    const XrHirTreeView *view = &ctx->tree->view;
    for (uint32_t f = 0; f < ctx->function_count; ++f) {
        const SourceNode *root = ctx->bodies[f].node;
        if (!root || (root->row.flags & SOURCE_MADE)) continue;
        const uint32_t at = source_row_ordinal(ctx, root);
        if (!owners[at]) owners[at] = f + 1;
    }
    for (uint32_t m = 0; m < view->module_count; ++m) {
        const XrHirModule *module = &view->modules[m];
        for (uint32_t n = 0; module->root && n < module->node_count; ++n) {
            const uint32_t at = module->first_node - 1 + n;
            const XrHirNode *node = &view->nodes[at];
            if (node->flags & XR_HIR_FLAG_GONE) continue;
            ctx->module = m;
            ctx->function = owners[at] ? owners[at] - 1 : m;
            for (uint32_t c = 0; c < node->count; ++c) {
                const XrHirId child = view->links[node->first + c];
                if (child && !owners[child - 1]) owners[child - 1] = owners[at];
            }
            if (source_lent_node(ctx, node)) continue;
            ctx->failed_statement = 0;
            if (!source_mistakes_collected(ctx) || !source_mistake_take(ctx, false)) return false;
            source_link_nodes(ctx->tree);
        }
        if (!source_request_poll(ctx, NULL)) return false;
    }
    return true;
}

static bool source_lent_values(SourceContext *ctx) {
    if (!source_applied_fields(ctx)) return false;
    if (!ctx->tree || !ctx->tree->view.node_count) return true;
    uint32_t *owners = source_scratch(ctx, ctx->tree->view.node_count, sizeof(*owners), true);
    if (!owners) return false;
    const bool ok = source_lent_walk(ctx, owners);
    xr_compile_resources_free(owners);
    return ok;
}
