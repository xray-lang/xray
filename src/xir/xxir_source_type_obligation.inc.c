/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_type_obligation.inc.c - Where a type obligation failed, and why
 *
 * KEY CONCEPT:
 *   The XIR passes alone decide whether a type is admitted. This file only
 *   says where and why: it asks the same proof queries again on smaller parts
 *   of the failed type until it reaches the part that fails on its own, then
 *   names the requirement and the culprit, as in "Sender<Box> needs a Sendable
 *   element: class Box does not implement Sendable". A failure it cannot take
 *   apart keeps the message of the pass that found it.
 */
#define SOURCE_OBLIGATION_DEPTH 32u
typedef struct SourceObligationText { char *bytes; size_t used, capacity; } SourceObligationText;
/* Truncates instead of failing: a long type name still leaves the reason readable. */
static int source_obligation_write(void *opaque, const void *bytes, size_t count) {
    SourceObligationText *text = opaque;
    size_t room = text->capacity - text->used;
    if (count > room) count = room;
    if (count) memcpy(text->bytes + text->used, bytes, count);
    text->used += count;
    return 1;
}
static void source_obligation_text(XrValueFormatSink sink, const char *text) { (void) xr_value_format_text(sink, text); }
static void source_obligation_type(SourceContext *ctx, XrValueFormatSink sink, XrXirType type) {
    source_obligation_text(sink, "`");
    if (!source_type_text(ctx, sink, type, true)) source_obligation_text(sink, "?");
    source_obligation_text(sink, "`");
}
static bool source_error_bound_failure(SourceContext *ctx, SourceNode *node,
    XrXirType error, XrXirType declared) {
    char message[sizeof(ctx->diagnostic.message)];
    SourceObligationText text={message,0,sizeof(message)-1};
    XrValueFormatSink sink={&text,source_obligation_write};
    source_obligation_text(sink, source_operator_body(ctx, ctx->function) ?
        "E0331: an operator cannot throw. Catch the error in its body" :
        "E0331: escaping error exceeds the declared throws type; catch it or declare throws");
    const XrXirTypeNode *shape=xr_xir_type_node(&ctx->types,error);
    bool union_type=shape && shape->kind==XR_XIR_TYPE_UNION;
    uint32_t count=union_type ? shape->parameter_count : 1;
    const XrXirCallableParameter *members=union_type ? shape->parameters : NULL;
    bool first=true;
    for (uint32_t i=0;i<count;++i) {
        XrXirType member=members ? members[i].type : error;
        if (xr_xir_error_bound_accepts(&ctx->types,member,declared)) continue;
        source_obligation_text(sink,first ? " (uncovered: " : " | ");
        source_obligation_type(ctx,sink,member);
        first=false;
    }
    if (!first) source_obligation_text(sink,")");
    message[text.used]=0;
    return source_fail(ctx,node,XR_XIR_BAD_TYPE,message);
}
static bool source_obligation_holds(SourceContext *ctx, const XrXirProofContext *proof, XrXirType type, uint32_t markers) {
    return xr_xir_compile_type_markers_prove(&ctx->compile, proof, type, markers) == XR_XIR_OK;
}
static bool source_obligation_use_holds(SourceContext *ctx, const XrXirProofContext *proof, XrXirType type) {
    return xr_xir_compile_type_use_verify(&ctx->compile, proof, type) == XR_XIR_OK;
}
/* The value types inside a non-nominal type, as the Sendable walk reads them. */
static uint32_t source_obligation_children(const XrXirTypeNode *node, XrXirType *children, uint32_t capacity) {
    uint32_t count = 0;
    switch (node->kind) {
    case XR_XIR_TYPE_TUPLE: case XR_XIR_TYPE_UNION: case XR_XIR_TYPE_DATA_UNION: case XR_XIR_TYPE_CALLABLE:
        for (uint32_t p = 0; p < node->parameter_count && count < capacity; ++p) children[count++] = node->parameters[p].type;
        if (node->kind == XR_XIR_TYPE_CALLABLE && count < capacity) children[count++] = node->result;
        return count;
    case XR_XIR_TYPE_MAP: case XR_XIR_TYPE_TASK: case XR_XIR_TYPE_ITERATOR:
        children[count++] = node->element;
        if (count < capacity) children[count++] = node->result;
        return count;
    case XR_XIR_TYPE_NOMINAL:
        for (uint32_t a = 0; a < node->nominal.argument_count && count < capacity; ++a) children[count++] = node->nominal.arguments[a];
        return count;
    default:
        children[count++] = node->element;
        return count;
    }
}
/* One search for the part that is not Sendable on its own. A type that contains
 * itself comes up again on the way, so each type is looked at once. */
typedef struct SourceSendableSearch {
    SourceContext *ctx;
    const XrXirProofContext *proof;
    XrValueFormatSink sink;
    XrXirType seen[SOURCE_OBLIGATION_DEPTH];
    uint32_t count;
} SourceSendableSearch;
static bool source_sendable_part(SourceSendableSearch *search, XrXirType type);
/* Says that TYPE has the reason that PART names. Without one, takes back what
 * was written since USED. */
static bool source_sendable_through(SourceSendableSearch *search, XrXirType part, size_t used) {
    if (source_sendable_part(search, part)) return true;
    ((SourceObligationText *) search->sink.context)->used = used;
    return false;
}
/* A nominal value is Sendable through its fields; a class only by its explicit promise. */
static bool source_sendable_nominal(SourceSendableSearch *search, XrXirType type, const XrXirTypeNode *node, bool *back) {
    SourceContext *ctx = search->ctx;
    const XrValueFormatSink sink = search->sink;
    const size_t used = ((SourceObligationText *) sink.context)->used;
    if (node->nominal.declaration >= ctx->nominals.count) return false;
    const XrXirNominalDeclaration *d = &ctx->nominals.declarations[node->nominal.declaration];
    /* No program wrote what is inside the outcome of a task. */
    if (d->native.native_id == XR_NATIVE_DECLARATION_TASK_RESULT) return false;
    if (d->kind == XR_XIR_NOMINAL_CLASS && !(d->flags & XR_XIR_NOMINAL_SENDABLE)) {
        source_obligation_text(sink, "class ");
        source_obligation_type(ctx, sink, type);
        source_obligation_text(sink, " does not implement Sendable");
        return true;
    }
    uint32_t count = node->nominal.field_count ? node->nominal.field_count : d->parameter_count ? 0 : d->field_count;
    for (uint32_t f = 0; f < count && d->fields && f < d->field_count; ++f) {
        XrXirType field = node->nominal.field_count ? node->nominal.fields[f] : d->fields[f].type;
        bool mutable_field = d->kind == XR_XIR_NOMINAL_CLASS && (d->fields[f].flags & XR_XIR_FIELD_MUTABLE) &&
            !xr_xir_field_guarded(d->flags, d->fields[f].flags);
        if (!mutable_field && source_obligation_holds(ctx, search->proof, field, XR_XIR_CONSTRAINT_SENDABLE)) continue;
        if (mutable_field) {
            source_obligation_text(sink, "class ");
            source_obligation_type(ctx, sink, type);
            source_obligation_text(sink, " can reassign its field `");
            (void) xr_value_format_write(sink, d->fields[f].name.bytes, d->fields[f].name.length);
            source_obligation_text(sink, "`");
            return true;
        }
        source_obligation_text(sink, "in field `");
        (void) xr_value_format_write(sink, d->fields[f].name.bytes, d->fields[f].name.length);
        source_obligation_text(sink, "` of ");
        source_obligation_type(ctx, sink, type);
        source_obligation_text(sink, ", ");
        if (source_sendable_through(search, field, used)) return true;
        *back = true;
    }
    return false;
}
/* Writes why TYPE is not Sendable: the innermost part that fails on its own.
 * A type that only leads back to types already seen writes nothing. */
static bool source_sendable_part(SourceSendableSearch *search, XrXirType type) {
    SourceContext *ctx = search->ctx;
    const XrValueFormatSink sink = search->sink;
    for (uint32_t s = 0; s < search->count; ++s) if (search->seen[s] == type) return false;
    if (search->count == SOURCE_OBLIGATION_DEPTH) return false;
    search->seen[search->count++] = type;
    uint32_t id = (uint32_t) type;
    if (id >= XR_XIR_TYPE_PARAMETER_BASE && id < XR_XIR_TYPE_PARAMETER_LIMIT) {
        source_obligation_text(sink, "type parameter ");
        source_obligation_type(ctx, sink, type);
        source_obligation_text(sink, " is not declared Sendable");
        return true;
    }
    const XrXirTypeNode *node = xr_xir_type_node(&ctx->types, type);
    const char *reason = NULL;
    bool back = false;
    if (node) switch (node->kind) {
    case XR_XIR_TYPE_CALLABLE: reason = " is a function value, which is not Sendable"; break;
    case XR_XIR_TYPE_CELL: reason = " is a variable captured by reference, which is not Sendable"; break;
    case XR_XIR_TYPE_SLICE: case XR_XIR_TYPE_MUT_SLICE: case XR_XIR_TYPE_PTR: case XR_XIR_TYPE_MUT_PTR:
        reason = " borrows storage, which is not Sendable"; break;
    case XR_XIR_TYPE_ITERATOR: reason = " is an Iterator, which is not Sendable"; break;
    case XR_XIR_TYPE_ATOMIC: reason = " holds a value other than i64, f64 or bool"; break;
    case XR_XIR_TYPE_NOMINAL:
        if (source_sendable_nominal(search, type, node, &back)) return true;
        break;
    default: {
        XrXirType children[8];
        const size_t used = ((SourceObligationText *) sink.context)->used;
        uint32_t count = source_obligation_children(node, children, 8);
        for (uint32_t c = 0; c < count; ++c) {
            if (source_obligation_holds(ctx, search->proof, children[c], XR_XIR_CONSTRAINT_SENDABLE)) continue;
            if (source_sendable_through(search, children[c], used)) return true;
            back = true;
        }
    }
    }
    if (back) return false;
    source_obligation_type(ctx, sink, type);
    source_obligation_text(sink, reason ? reason : " is not Sendable");
    return true;
}
static bool source_sendable_culprit(SourceContext *ctx, const XrXirProofContext *proof, XrValueFormatSink sink,
    XrXirType type) {
    return source_sendable_part(&(SourceSendableSearch){.ctx=ctx, .proof=proof, .sink=sink}, type);
}
/* Why a key of a Map or a Set is not Hashable. The key type decides, not a part of it. */
static void source_hashable_culprit(SourceContext *ctx, XrValueFormatSink sink, XrXirType key) {
    const XrXirTypeNode *node = xr_xir_type_node(&ctx->types, key);
    const uint32_t id = (uint32_t) key;
    const bool parameter = id >= XR_XIR_TYPE_PARAMETER_BASE && id < XR_XIR_TYPE_PARAMETER_LIMIT;
    if (parameter) source_obligation_text(sink, "type parameter ");
    source_obligation_type(ctx, sink, key);
    source_obligation_text(sink, parameter ? " is not declared Hashable" : node && node->kind == XR_XIR_TYPE_NOMINAL ?
        " needs both `operator ==` and a non-suspending `hash() -> i64`" : " is not Hashable");
}
/* Why no object of a class is known to have this type. */
static bool source_class_culprit(SourceContext *ctx, XrValueFormatSink sink, XrXirType type) {
    const bool parameter = xr_xir_type_is_parameter(type);
    if (parameter) source_obligation_text(sink, "nothing says that ");
    source_obligation_type(ctx, sink, type);
    source_obligation_text(sink, parameter ? " is a class; add `Class` to its constraints" : " is not a class");
    return true;
}
/* Why a value of this type cannot be given out twice: the parameter in it that
 * does not promise that, or the type in it that exists once. */
static bool source_copyable_culprit(SourceContext *ctx, const XrXirProofContext *proof, XrValueFormatSink sink,
    XrXirType type, uint32_t depth) {
    const uint32_t id = (uint32_t) type;
    if (id >= XR_XIR_TYPE_PARAMETER_BASE && id < XR_XIR_TYPE_PARAMETER_LIMIT) {
        source_obligation_text(sink, "nothing says that ");
        source_obligation_type(ctx, sink, type);
        source_obligation_text(sink, " can be copied; add `Copyable` to its constraints");
        return true;
    }
    const XrXirType once = xr_xir_type_move_only(&ctx->types, type);
    if (once != XR_XIR_UNIT) {
        source_obligation_type(ctx, sink, once);
        source_obligation_text(sink, " is declared `move`, so it cannot be copied");
        return true;
    }
    const XrXirTypeNode *node = xr_xir_type_node(&ctx->types, type);
    if (!node || depth > SOURCE_OBLIGATION_DEPTH) return false;
    XrXirType children[8];
    uint32_t count = source_obligation_children(node, children, 8);
    for (uint32_t c = 0; c < count; ++c)
        if (!source_obligation_holds(ctx, proof, children[c], XR_XIR_CONSTRAINT_COPYABLE))
            return source_copyable_culprit(ctx, proof, sink, children[c], depth + 1);
    return false;
}
/* Names the requirement a type use breaks and its culprit, at the innermost
 * part whose own use fails while every part inside it is admitted. */
static bool source_type_use_culprit(SourceContext *ctx, const XrXirProofContext *proof, XrValueFormatSink sink,
    XrXirType type, uint32_t depth) {
    const XrXirTypeNode *node = xr_xir_type_node(&ctx->types, type);
    if (!node || depth > SOURCE_OBLIGATION_DEPTH) return false;
    XrXirType children[8];
    uint32_t count = source_obligation_children(node, children, 8);
    for (uint32_t c = 0; c < count; ++c)
        if (xr_xir_type_node(&ctx->types, children[c]) && !source_obligation_use_holds(ctx, proof, children[c]))
            return source_type_use_culprit(ctx, proof, sink, children[c], depth + 1);
    if ((node->kind == XR_XIR_TYPE_MAP || node->kind == XR_XIR_TYPE_SET) &&
        !source_obligation_holds(ctx, proof, node->element, XR_XIR_CONSTRAINT_HASHABLE)) {
        source_obligation_text(sink, "E0375: ");
        source_obligation_type(ctx, sink, type);
        source_obligation_text(sink, node->kind == XR_XIR_TYPE_MAP ? " needs a Hashable key: " : " needs a Hashable element: ");
        source_hashable_culprit(ctx, sink, node->element);
        return true;
    }
    const bool channel = xr_xir_type_kind_is_channel_endpoint(node->kind), task = node->kind == XR_XIR_TYPE_TASK;
    if (channel || task || node->kind == XR_XIR_TYPE_ARRAY || node->kind == XR_XIR_TYPE_MAP || node->kind == XR_XIR_TYPE_SET) {
        const bool first = !source_obligation_holds(ctx, proof, node->element, XR_XIR_CONSTRAINT_COPYABLE);
        const XrXirType part = first ? node->element : node->result;
        if (first || (node->kind == XR_XIR_TYPE_MAP && !source_obligation_holds(ctx, proof, part, XR_XIR_CONSTRAINT_COPYABLE))) {
            source_obligation_text(sink, "E0358: ");
            source_obligation_type(ctx, sink, type);
            source_obligation_text(sink, channel ? " needs a Copyable message: " : task ? " needs a Copyable result: " :
                " needs Copyable elements: ");
            return source_copyable_culprit(ctx, proof, sink, part, 0);
        }
    }
    XrXirType subject = XR_XIR_UNIT;
    const char *need = NULL;
    if (xr_xir_type_kind_is_channel_endpoint(node->kind)) {
        need = " needs a Sendable element: "; subject = node->element;
    } else if (node->kind == XR_XIR_TYPE_TASK) {
        bool result = !source_obligation_holds(ctx, proof, node->element, XR_XIR_CONSTRAINT_SENDABLE);
        need = result ? " needs a Sendable result: " : " needs a Sendable error: ";
        subject = result ? node->element : node->result;
    } else if (node->kind == XR_XIR_TYPE_NOMINAL && node->nominal.declaration < ctx->nominals.count) {
        const XrXirNominalDeclaration *d = &ctx->nominals.declarations[node->nominal.declaration];
        for (uint32_t a = 0; d->constraints && a < node->nominal.argument_count && a < d->parameter_count; ++a) {
            if (d->constraints[a].markers & XR_XIR_CONSTRAINT_CLASS &&
                !source_obligation_holds(ctx, proof, node->nominal.arguments[a], XR_XIR_CONSTRAINT_CLASS)) {
                source_obligation_text(sink, "E0358: ");
                source_obligation_type(ctx, sink, type);
                source_obligation_text(sink, " needs a class as its type argument: ");
                return source_class_culprit(ctx, sink, node->nominal.arguments[a]);
            }
            if (d->constraints[a].markers & XR_XIR_CONSTRAINT_COPYABLE &&
                !source_obligation_holds(ctx, proof, node->nominal.arguments[a], XR_XIR_CONSTRAINT_COPYABLE)) {
                source_obligation_text(sink, "E0358: ");
                source_obligation_type(ctx, sink, type);
                source_obligation_text(sink, " needs Copyable type arguments: ");
                return source_copyable_culprit(ctx, proof, sink, node->nominal.arguments[a], 0);
            }
            if (!(d->constraints[a].markers & XR_XIR_CONSTRAINT_SENDABLE) ||
                source_obligation_holds(ctx, proof, node->nominal.arguments[a], XR_XIR_CONSTRAINT_SENDABLE)) continue;
            need = " needs Sendable type arguments: ", subject = node->nominal.arguments[a];
            break;
        }
    }
    if (!need || source_obligation_holds(ctx, proof, subject, XR_XIR_CONSTRAINT_SENDABLE)) return false;
    source_obligation_text(sink, "E0358: ");
    source_obligation_type(ctx, sink, type);
    source_obligation_text(sink, need);
    return source_sendable_culprit(ctx, proof, sink, subject);
}
/* Renders "<lead>: <explanation>", or the explanation alone without a lead,
 * into message and reports whether the type could be taken apart. markers
 * selects a marker obligation on the type itself; zero explains a failed
 * type use. */
static bool source_obligation_message(SourceContext *ctx, const XrXirProofContext *proof, XrXirType type,
    uint32_t markers, const char *lead, char *message, size_t capacity) {
    SourceObligationText text = {message, 0, capacity - 1};
    XrValueFormatSink sink = {&text, source_obligation_write};
    if (lead) {
        source_obligation_text(sink, lead);
        source_obligation_text(sink, ": ");
    }
    size_t prefix = text.used;
    bool explained = markers == XR_XIR_CONSTRAINT_SENDABLE ? source_sendable_culprit(ctx, proof, sink, type) :
        markers == XR_XIR_CONSTRAINT_CLASS ? source_class_culprit(ctx, sink, type) :
        markers == XR_XIR_CONSTRAINT_COPYABLE ? source_copyable_culprit(ctx, proof, sink, type, 0) :
        markers == XR_XIR_CONSTRAINT_ERROR ? source_copyable_culprit(ctx, proof, sink, type, 0) :
        !markers && source_type_use_culprit(ctx, proof, sink, type, 0);
    message[text.used] = 0;
    return explained && text.used > prefix;
}
/* The written parameter list of a declared function or method. */
static SourceParameter **source_obligation_params(const SourceContext *ctx, SourceNode *node, uint32_t *count, SourceTypeRef **result) {
    *count = 0; *result = NULL;
    if (node && source_item(ctx, node) == XR_HIR_DEF_FUNCTION) {
        *count = (uint32_t) source_function_decl_form(ctx, node).param_count; *result = source_function_decl_form(ctx, node).return_type;
        return source_function_decl_form(ctx, node).params;
    }
    if (node && source_is_method(ctx, node)) {
        *count = (uint32_t) source_method_decl_form(ctx, node).param_count; *result = source_method_decl_form(ctx, node).return_type;
        return source_method_decl_form(ctx, node).params;
    }
    return NULL;
}
static SourceNode *source_obligation_field(const SourceContext *ctx, SourceName *owner, XrXirLiteral name) {
    if (!owner || !owner->node || (source_item(ctx, owner->node) != XR_HIR_DEF_CLASS && source_item(ctx, owner->node) != XR_HIR_DEF_STRUCT)) return NULL;
    SourceClassDeclForm syntax = source_class_decl_form(ctx, owner->node);
    for (int f = 0; f < syntax.field_count; ++f) {
        const char *written = source_field_decl_form(ctx, syntax.fields[f]).name;
        if (written && strlen(written) == name.length && !memcmp(written, name.bytes, name.length)) return syntax.fields[f];
    }
    return NULL;
}
/* The variant that is written with a payload. */
static SourceNode *source_obligation_variant(const SourceContext *ctx, SourceName *owner,
    const XrXirNominalDeclaration *declared, uint32_t payload) {
    if (!owner || !owner->node || source_item(ctx, owner->node) != XR_HIR_DEF_ENUM) return NULL;
    SourceEnumDeclForm syntax = source_enum_decl_form(ctx, owner->node);
    for (uint32_t v = 0; v < declared->variant_count && v < (uint32_t)syntax.member_count; ++v)
        if (payload >= declared->variants[v].field_begin &&
            payload - declared->variants[v].field_begin < declared->variants[v].field_count) return syntax.members[v];
    return NULL;
}
/* A message about a declaration names the parameters that it declares. */
static bool source_declaration_scope(SourceContext *ctx, const XrXirDeclarationContext *owner) {
    if (owner->kind == XR_XIR_CONTEXT_INTERFACE_METHOD)
        return source_interface_method_scope(ctx, ctx->interface_sources[owner->declaration], owner->member);
    if (owner->kind != XR_XIR_CONTEXT_NOMINAL) return true;
    SourceName *name = ctx->nominal_sources[owner->declaration];
    SourceNominalDeclaration declared;
    if (!source_nominal_declaration(ctx, name->node, &declared)) return false;
    const uint32_t count = (uint32_t)declared.parameter_count;
    ctx->type_scope = (SourceTypeScope){true, name->node, declared.parameters, count, count ? name->declaration : 0, 0};
    return true;
}
/* A field that cannot be copied in a type that does not say so of itself. */
static bool source_move_only_field(SourceContext *ctx, uint32_t declaration, XrXirType type, char *message, size_t capacity) {
    const XrXirNominalDeclaration *owner = &ctx->nominals.declarations[declaration];
    SourceObligationText text = {message, 0, capacity - 1};
    XrValueFormatSink sink = {&text, source_obligation_write};
    source_obligation_text(sink, "E0358: a ");
    source_obligation_type(ctx, sink, xr_xir_type_move_only(&ctx->types, type));
    source_obligation_text(sink, " in it means that `");
    (void) xr_value_format_write(sink, owner->name.bytes, owner->name.length);
    source_obligation_text(sink, "` cannot be copied either; declare it as `move ");
    source_obligation_text(sink, owner->kind == XR_XIR_NOMINAL_ENUM ? "enum " : "struct ");
    (void) xr_value_format_write(sink, owner->name.bytes, owner->name.length);
    source_obligation_text(sink, "`");
    message[text.used] = 0;
    return true;
}
/* The first place that writes TYPE, whose arguments its declaration does not
 * take. Every type without a parameter is checked by itself and has no place. */
static bool source_type_use_refused(SourceContext *ctx, const XrXirModule *module, XrXirType type) {
    const XrXirProofContext proof = {module, {XR_XIR_CONTEXT_CLOSED, 0, 0}};
    char message[sizeof(ctx->diagnostic.message)];
    const char *refused = source_obligation_message(ctx, &proof, type, 0, NULL, message, sizeof(message)) ?
        message : SOURCE_ARGUMENT_REFUSED;
    const XrXirNominalType *use = &xr_xir_type_node(&ctx->types, type)->nominal;
    const XrHirTreeView *view = &ctx->tree->view;
    for (uint32_t m = 0; m < view->module_count; ++m) {
        for (uint32_t t = 0; t < view->modules[m].type_count; ++t) {
            const SourceTypeRef *ref = source_written_type(ctx, view->modules[m].first_type + t);
            if (ref->row.kind != XR_HIR_SYNTAX_NAMED || ref->row.count != use->argument_count) continue;
            const SourceName *name = source_tree_name(ctx, ref->row.target);
            bool same = name && name->kind == SOURCE_NOMINAL && name->index == use->declaration;
            for (uint32_t a = 0; same && a < ref->row.count; ++a) {
                SourceTypeRef *argument = source_type_children(ctx, ref)[a];
                XrXirType scalar = XR_XIR_UNIT;
                same = argument->row.kind != XR_HIR_SYNTAX_SCALAR ||
                    (source_type(ctx, argument, &scalar) && scalar == use->arguments[a]);
            }
            if (!same) continue;
            ctx->module = m;
            return source_fail_at(ctx, (int)ref->row.line, (int)ref->row.column, XR_XIR_BAD_TYPE, refused);
        }
    }
    return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, refused);
}
/* Reports a failed declaration pass at the declaration and part it stopped at. */
static bool source_declaration_failure(SourceContext *ctx, const XrXirModule *module, const XrXirConstraintSite *site,
    XrXirStatus status, const char *fallback) {
    char message[sizeof(ctx->diagnostic.message)];
    SourceNode *node = NULL;
    int line = 0, column = 0;
    XrXirProofContext proof = {module, site->owner};
    const char *lead = site->markers == XR_XIR_CONSTRAINT_SENDABLE ? "E0358: a field of a Sendable class must be Sendable" :
        site->markers == XR_XIR_CONSTRAINT_ERROR ? "E0358: an error must be Copyable" : NULL;
    if (status != XR_XIR_BAD_TYPE || site->part == XR_XIR_SITE_NONE) return source_fail(ctx, NULL, status, fallback);
    if (site->owner.kind == XR_XIR_CONTEXT_CLOSED) return source_type_use_refused(ctx, module, site->type);
    if (!site->markers && site->part != XR_XIR_SITE_WHOLE && xr_xir_type_node(&ctx->types, site->type))
        fallback = SOURCE_ARGUMENT_REFUSED;
    if (site->owner.kind == XR_XIR_CONTEXT_FUNCTION && site->owner.declaration < ctx->function_count) {
        uint32_t f = site->owner.declaration, count = 0;
        SourceTypeRef *result = NULL;
        node = ctx->bodies[f].node; ctx->module = ctx->bodies[f].module;
        SourceParameter **params = source_obligation_params(ctx, node, &count, &result);
        uint32_t offset = ctx->functions[f].parameter_count > count ? ctx->functions[f].parameter_count - count : 0;
        if (site->part == XR_XIR_SITE_PARAMETER && params && site->member >= offset) {
            SourceParameter *param = params[site->member - offset];
            line = source_parameter_form(ctx, param).type && source_type_ref_form(ctx, source_parameter_form(ctx, param).type).line > 0 ? source_type_ref_form(ctx, source_parameter_form(ctx, param).type).line : source_parameter_form(ctx, param).line;
            column = source_parameter_form(ctx, param).type && source_type_ref_form(ctx, source_parameter_form(ctx, param).type).line > 0 ? source_type_ref_form(ctx, source_parameter_form(ctx, param).type).column : source_parameter_form(ctx, param).column;
        } else if (site->part == XR_XIR_SITE_RESULT && result) line = source_type_ref_form(ctx, result).line, column = source_type_ref_form(ctx, result).column;
    } else if (site->owner.kind == XR_XIR_CONTEXT_NOMINAL && site->owner.declaration < ctx->nominals.count &&
               ctx->nominal_sources && ctx->nominal_sources[site->owner.declaration]) {
        SourceName *owner = ctx->nominal_sources[site->owner.declaration];
        const XrXirNominalDeclaration *d = &ctx->nominals.declarations[site->owner.declaration];
        node = owner->node; ctx->module = owner->module;
        if (site->part == XR_XIR_SITE_FIELD && site->member < d->field_count) {
            SourceNode *field = d->kind == XR_XIR_NOMINAL_ENUM ? source_obligation_variant(ctx, owner, d, site->member) :
                source_obligation_field(ctx, owner, d->fields[site->member].name);
            if (field) node = field;
        }
    } else if ((site->owner.kind == XR_XIR_CONTEXT_INTERFACE || site->owner.kind == XR_XIR_CONTEXT_INTERFACE_METHOD) &&
               site->owner.declaration < ctx->interfaces.count &&
               ctx->interface_sources && ctx->interface_sources[site->owner.declaration]) {
        SourceName *owner = ctx->interface_sources[site->owner.declaration];
        node = owner->node; ctx->module = owner->module;
        if (site->owner.kind == XR_XIR_CONTEXT_INTERFACE_METHOD)
            node = source_interface_decl_form(ctx, node).methods[site->owner.member];
    }
    if (site->part == XR_XIR_SITE_WHOLE && site->owner.kind != XR_XIR_CONTEXT_CLOSED) return source_fail(ctx, node, status, fallback);
    uint32_t saved = ctx->function;
    const SourceTypeScope scope = ctx->type_scope;
    if (site->owner.kind == XR_XIR_CONTEXT_FUNCTION && site->owner.declaration < ctx->function_count)
        ctx->function = site->owner.declaration;
    else if (node && !source_declaration_scope(ctx, &site->owner)) return false;
    bool explained = site->part == XR_XIR_SITE_FIELD && site->markers == XR_XIR_CONSTRAINT_COPYABLE ?
        source_move_only_field(ctx, site->owner.declaration, site->type, message, sizeof(message)) :
        source_obligation_message(ctx, &proof, site->type, site->markers, lead, message, sizeof(message));
    ctx->function = saved; ctx->type_scope = scope;
    return source_fail_position(ctx, node, line, column, status, explained ? message : fallback);
}
/* The first written field whose type the structural check refuses on its
 * own, reported at the field with the pass's message. */
static bool source_structure_field(SourceContext *ctx, const XrXirModule *module, XrXirStatus status,
    const char *fallback) {
    for (uint32_t n = 0; ctx->nominal_sources && n < ctx->nominals.count; ++n) {
        SourceName *owner = ctx->nominal_sources[n];
        const XrXirNominalDeclaration *d = &ctx->nominals.declarations[n];
        if (!owner || owner->checked_library) continue;
        for (uint32_t f = 0; f < d->field_count; ++f) {
            XrXirStatus shape = xr_xir_compile_type_expression_shape(&ctx->compile, module->types, d->fields[f].type,
                d->parameter_count);
            if (shape == XR_XIR_OK) continue;
            SourceNode *field = source_obligation_field(ctx, owner, d->fields[f].name);
            ctx->module = owner->module;
            return source_fail(ctx, field ? field : owner->node, status, fallback);
        }
    }
    return source_fail(ctx, NULL, status, fallback);
}
/* A struct or enum that holds itself by value has no finite size. The field
 * graph locates the cycle; the report points at the field that continues it.
 * Another structural failure is reported at the field whose type fails, if
 * one does, with the pass's message. */
static bool source_structure_failure(SourceContext *ctx, const XrXirModule *module, XrXirStatus status,
    const char *fallback) {
    XrXirFieldCycle cycle;
    if (status != XR_XIR_BAD_TYPE ||
        xr_xir_compile_nominal_field_cycle(&ctx->compile, module->types, &cycle) != XR_XIR_BAD_TYPE ||
        cycle.declaration >= ctx->nominals.count || !ctx->nominal_sources || !ctx->nominal_sources[cycle.declaration] ||
        cycle.field >= ctx->nominals.declarations[cycle.declaration].field_count)
        return source_structure_field(ctx, module, status, fallback);
    SourceName *owner = ctx->nominal_sources[cycle.declaration];
    const XrXirNominalDeclaration *d = &ctx->nominals.declarations[cycle.declaration];
    XrXirLiteral field = d->fields[cycle.field].name;
    char message[sizeof(ctx->diagnostic.message)];
    snprintf(message, sizeof(message), "field `%.*s` makes `%.*s` contain itself by value, so it has no finite size; "
        "a class field would end the cycle", (int) field.length, (const char *) field.bytes,
        (int) d->name.length, (const char *) d->name.bytes);
    SourceNode *node = source_obligation_field(ctx, owner, field);
    ctx->module = owner->module;
    return source_fail(ctx, node ? node : owner->node, status, message);
}
/* Reports at its declaration why a value cannot stand in the slot of a module,
 * or returns false when the types do not tell. */
static bool source_slot_explain(SourceContext *ctx, const XrXirModule *module, const SourceName *name, uint32_t markers) {
    char message[sizeof(ctx->diagnostic.message)];
    XrXirProofContext closed = {module, {XR_XIR_CONTEXT_CLOSED, 0, 0}};
    const char *lead = markers ? "E0358: a constant of a library file must be Sendable" : NULL;
    ctx->module = name->module;
    if (!source_obligation_message(ctx, &closed, ctx->slots[name->index].type, markers, lead, message, sizeof(message)))
        return false;
    source_fail(ctx, name->node, XR_XIR_BAD_TYPE, message);
    return true;
}
static bool source_is_script(const SourceContext *ctx);
/* A file that only declares is a library also when the program starts with it,
 * so every task may use its constants. */
static bool source_library_constants_check(SourceContext *ctx) {
    if (ctx->linkage_kind != XR_XIR_PROGRAM || source_is_script(ctx)) return true;
    XrXirDeclarations declarations;
    XrXirModule module = source_module_view(ctx, &declarations);
    XrXirProofContext closed = {&module, {XR_XIR_CONTEXT_CLOSED, 0, 0}};
    for (SourceName *name = ctx->names[ctx->graph->entry_index]; name; name = name->next) {
        if (name->kind != SOURCE_SLOT || name->mutable || name->index >= ctx->slot_count || !name->node ||
            source_obligation_holds(ctx, &closed, ctx->slots[name->index].type, XR_XIR_CONSTRAINT_SENDABLE)) continue;
        return !source_slot_explain(ctx, &module, name, XR_XIR_CONSTRAINT_SENDABLE) &&
            source_fail(ctx, name->node, XR_XIR_BAD_TYPE, "E0358: a constant of a library file must be Sendable");
    }
    return ctx->diagnostic.status == XR_XIR_OK;
}
/* A module slot whose obligations fail, reported at its declaration. */
static bool source_slot_failure(SourceContext *ctx, const XrXirModule *module) {
    for (uint32_t m = 0; m < (uint32_t) ctx->graph->spec_count; ++m) {
        if (source_owned_checked(&ctx->graph->specs[m])) continue;
        for (SourceName *name = ctx->names[m]; name; name = name->next) {
            if (name->kind != SOURCE_SLOT || name->index >= ctx->slot_count || !name->node) continue;
            uint32_t markers = 0;
            XrXirStatus slot = xr_xir_compile_slot_constraints_verify(&ctx->compile, module, name->index, &markers);
            if (slot == XR_XIR_OK) continue;
            if (slot != XR_XIR_BAD_TYPE) return false;
            return source_slot_explain(ctx, module, name, markers);
        }
    }
    return false;
}
/* The first argument that the body of CALLEE cannot take to a task of its own.
 * Leading parameters that the source did not write are captures. */
static bool source_argument_message(SourceContext *ctx, const XrXirProofContext *proof, uint32_t callee,
    const char *kind, char *message, size_t capacity) {
    const XrXirFunction *worker = &ctx->functions[callee];
    char lead[160];
    uint32_t count = 0;
    SourceTypeRef *result = NULL;
    SourceParameter **params = source_obligation_params(ctx, ctx->bodies[callee].node, &count, &result);
    uint32_t offset = worker->parameter_count > count ? worker->parameter_count - count : 0;
    for (uint32_t p = 0; p < worker->parameter_count; ++p) {
        if (source_obligation_holds(ctx, proof, worker->parameters[p], XR_XIR_CONSTRAINT_SENDABLE)) continue;
        const char *name = params && p >= offset ? source_parameter_form(ctx, params[p - offset]).name : NULL;
        if (name) snprintf(lead, sizeof(lead), "E0358: the %s argument `%s` must be Sendable", kind, name);
        else snprintf(lead, sizeof(lead), "E0358: a value the %s captures must be Sendable", kind);
        return source_obligation_message(ctx, proof, worker->parameters[p], XR_XIR_CONSTRAINT_SENDABLE,
            lead, message, capacity);
    }
    return false;
}
/* A started call whose body does not carry its values across: the same proofs
 * as the transfer check, in its order, explaining the first that fails. The
 * elements of a generator leave it through its stream, not as a result. */
static bool source_transfer_message(SourceContext *ctx, const XrXirModule *module, uint32_t callee, const char *kind,
    bool generator, char *message, size_t capacity) {
    const XrXirFunction *worker = &ctx->functions[callee];
    char lead[160];
    XrXirProofContext proof = {module, {XR_XIR_CONTEXT_FUNCTION, callee, 0}};
    if (generator) return source_argument_message(ctx, &proof, callee, kind, message, capacity);
    if (!source_obligation_holds(ctx, &proof, worker->result, XR_XIR_CONSTRAINT_SENDABLE))
        return snprintf(lead, sizeof(lead), "E0358: a %s result must be Sendable", kind) > 0 &&
            source_obligation_message(ctx, &proof, worker->result, XR_XIR_CONSTRAINT_SENDABLE, lead, message, capacity);
    if (!source_obligation_holds(ctx, &proof, worker->error_type, XR_XIR_CONSTRAINT_SENDABLE))
        return snprintf(lead, sizeof(lead), "E0358: a %s error must be Sendable", kind) > 0 &&
            source_obligation_message(ctx, &proof, worker->error_type, XR_XIR_CONSTRAINT_SENDABLE, lead, message, capacity);
    return source_argument_message(ctx, &proof, callee, kind, message, capacity);
}
/* A constructed-XIR check failed for a type. Explains the instruction's own
 * type at its source point, the started call whose body cannot take its values, or
 * the module slot that fails, and reports true; false leaves the failure to
 * the general report. */
static bool source_type_check_failure(SourceContext *ctx, XrXirDiagnostic location, XrXirStatus status) {
    bool transfer = location.reason == XR_XIR_DIAGNOSTIC_TASK_SENDABLE;
    if (status != XR_XIR_BAD_TYPE || (location.reason != XR_XIR_DIAGNOSTIC_NONE && !transfer) ||
        ctx->diagnostic.status != XR_XIR_OK)
        return false;
    XrXirDeclarations declarations;
    XrXirModule module = source_module_view(ctx, &declarations);
    bool located = location.function != UINT32_MAX || location.block != UINT32_MAX || location.instruction != UINT32_MAX;
    if (!located) return source_slot_failure(ctx, &module);
    uint32_t f = location.function;
    if (f >= ctx->function_count || location.instruction >= ctx->functions[f].instruction_count ||
        !ctx->bodies[f].debug_points) return false;
    XrXirSourceRange range = ctx->bodies[f].debug_points[location.instruction].range;
    const XrXirInstruction *op = &ctx->functions[f].instructions[location.instruction];
    XrXirProofContext proof = {&module, {XR_XIR_CONTEXT_FUNCTION, f, 0}};
    if (range.line <= 0) return false;
    const XrXirInstruction *started = transfer ? xr_xir_started_call(&ctx->functions[f], op) : NULL;
    if (transfer && (!started || (uint64_t) started->immediate >= ctx->function_count)) return false;
    if (!transfer && source_obligation_use_holds(ctx, &proof, op->type)) return false;
    char message[sizeof(ctx->diagnostic.message)];
    uint32_t saved = ctx->function, saved_module = ctx->module;
    ctx->function = started ? (uint32_t) started->immediate : f; ctx->module = range.module;
    bool explained = started ? source_transfer_message(ctx, &module, (uint32_t) started->immediate,
        started != op ? "generator" : xr_xir_type_is_thread(&ctx->types, op->type) ? "Thread" : "Task", started != op,
        message, sizeof(message)) :
        source_obligation_message(ctx, &proof, op->type, 0, NULL, message, sizeof(message));
    ctx->function = saved;
    if (!explained) { ctx->module = saved_module; return false; }
    source_fail_at(ctx, range.line, range.column, status, message);
    return true;
}
