/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_member_forms.inc.c - An argument that no form of a member takes
 *
 * KEY CONCEPT:
 *   Some members take one of several types, and each has a function of its own.
 *   The program tree picks the function. Where none fits, the message lists the
 *   types that the member could have taken there.
 */
static bool source_shape_text(SourceContext *ctx, XrValueFormatSink sink, uint32_t type) {
    const XrNativeShape *shape = xr_native_shape(type);
    if (shape->kind == XR_NATIVE_SHAPE_FUNCTION) {
        bool written = xr_value_format_text(sink, "fn(");
        for (uint32_t p = 0; written && p + 1 < shape->count; ++p)
            written = (!p || xr_value_format_text(sink, ", ")) && source_shape_text(ctx, sink, shape->parts[p]);
        return written && xr_value_format_text(sink, ") -> ") && source_shape_text(ctx, sink, shape->parts[shape->count - 1]);
    }
    XrXirType plain;
    return shape->kind == XR_NATIVE_SHAPE_NAMED ? xr_value_format_text(sink, shape->name) :
        source_native_shape_type(ctx, type, &plain) && source_type_text(ctx, sink, plain, 0, true);
}

/* Whether a form is one that the arguments before this one allow. */
static bool source_form_open(const XrNativeMemberDeclaration *member, uint32_t form, uint32_t parameter, SourceNode *first) {
    const XrNativeParameter *declared = form ? member->forms[form - 1].parameters : member->parameters;
    return !parameter || !first || !first->row.type ||
        xr_native_shape_is(declared[0].type, XR_NATIVE_SHAPE_STRING) == (xr_hir_type_of(first->row.type) == XR_XIR_STRING);
}

/* The program tree gives an argument no type when no form takes it, and also
 * when it has a mistake of its own, which is what reading it finds. */
static bool source_forms_refused(SourceContext *ctx, SourceNode *node, const XrNativeMemberDeclaration *member, bool *refused) {
    const SourceCallExprForm call = source_call_expr_form(ctx, node);
    SourceNode *given[2] = {NULL, NULL}, *site = NULL;
    uint32_t parameter = 0;
    *refused = false;
    /* A wrong number of arguments leaves them without types too. */
    if (call.arg_count < 0 || (uint32_t)call.arg_count > member->parameter_count) return true;
    for (int a = 0; a < call.arg_count; ++a) {
        const char *label = call.arg_labels ? call.arg_labels[a].name : NULL;
        uint32_t p = (uint32_t)a;
        for (uint32_t n = 0; label && n < member->parameter_count; ++n)
            if (source_text_same(ctx, node, label, member->parameters[n].name)) p = n;
        if (p < 2) given[p] = call.arguments[a];
    }
    for (uint32_t p = 0; p < 2 && p < member->parameter_count && !site; ++p) {
        bool differs = false;
        for (uint32_t f = 0; f < member->form_count; ++f)
            differs |= member->forms[f].parameters[p].type != member->parameters[p].type;
        if (differs && given[p] && !given[p]->row.type) { site = given[p]; parameter = p; }
    }
    if (!site || ctx->diagnostic.status != XR_XIR_OK) return ctx->diagnostic.status == XR_XIR_OK;
    const bool closure = source_is(site, XR_HIR_NODE_CLOSURE);
    SourceValue value = {.type = XR_XIR_UNIT};
    if (!closure && !source_expression(ctx, site, (SourceExpectedType){false, XR_XIR_UNIT, false}, &value)) return false;
    *refused = true;
    char message[sizeof(ctx->diagnostic.message)] = {0};
    SourceCollectionText text = {message, 0, sizeof(message) - 1};
    XrValueFormatSink sink = {&text, source_collection_write};
    const bool either = xr_xir_type_node(&ctx->types, value.type) &&
        xr_xir_type_node(&ctx->types, value.type)->kind == XR_XIR_TYPE_DATA_UNION;
    bool written = xr_value_format_text(sink, either ? "E0352: narrow this value first, the member differs for each type: " :
            SOURCE_TYPE_MISMATCH ": ") && (closure ? xr_value_format_text(sink, "a function") :
        xr_value_format_text(sink, "`") && source_type_text(ctx, sink, value.type, 0, true) && xr_value_format_text(sink, "`"));
    uint32_t shown[4], count = 0;
    if (!either) written = written && xr_value_format_text(sink, " instead of `");
    for (uint32_t f = 0; !either && written && f <= member->form_count; ++f) {
        const uint32_t type = (f ? member->forms[f - 1].parameters : member->parameters)[parameter].type;
        bool known = !source_form_open(member, f, parameter, given[0]) || count == 4;
        for (uint32_t s = 0; s < count; ++s) known |= shown[s] == type;
        if (known) continue;
        written = (!count || xr_value_format_text(sink, " | ")) && source_shape_text(ctx, sink, type);
        shown[count++] = type;
    }
    if (!either) written = written && xr_value_format_text(sink, "`");
    return source_fail(ctx, site, XR_XIR_BAD_TYPE, written ? message : SOURCE_TYPE_MISMATCH);
}
