/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_borrowed_binding.inc.c - Names that are given `ref place`
 *
 * KEY CONCEPT:
 *   The name stands for the place and owns nothing. A place that can change is
 *   reached through a loan, and the checker keeps other uses of the place apart
 *   from it. A place that keeps its value needs none: the name reads that value.
 */
typedef struct SourceBorrowed {
    /* DECLARED: the name reaches its place through a loan, and nothing is left to
     * do. Otherwise it is declared like any other `const`, and EVALUATED says
     * that VALUE already holds what it is given. */
    bool declared, evaluated;
    SourceValue value;
    /* The value that has to be there while the name is used. */
    bool owned;
    uint32_t owner;
} SourceBorrowed;
/* Whether something can still change what `from` names. What belongs to a local
 * name that cannot change it is there for as long as that name keeps it. */
static bool source_borrowed_settled(SourceContext *ctx, SourceNode *from, SourceBorrowed *borrowed, bool *settled) {
    SourceNode *steps[128];
    uint32_t count;
    SourceName *start;
    SourceNode *object = source_path_object(ctx, from);
    SourceExpectedType receiver = {0};
    if (!source_path_nodes(ctx, from, object, steps, &count, &start) ||
        (object && !source_known_type(ctx, object, &receiver))) return false;
    if (!object && (!start || (start->kind != SOURCE_LOCAL && start->kind != SOURCE_SLOT)))
        return source_fail(ctx, from, XR_XIR_BAD_TYPE,
            "E0356: `ref` needs a variable, or a field or element of one; store the value in a variable first");
    if (!object && start->kind == SOURCE_LOCAL && (!start->borrowed || start->owned)) {
        borrowed->owned = true;
        borrowed->owner = start->owned ? start->owner : start->index;
    }
    return source_query_lent_place(ctx, from) && source_path_settled(ctx, steps, count, start, object ? receiver.type : source_read_type(ctx, from, start), settled);
}
/* A place is found once, when the name is declared. An element that is not
 * there, and a value that is null, stop the program there and not at the first use. */
static bool source_borrowed_present(SourceContext *ctx, SourceNode *from, SourceValue place) {
    SourceValue found;
    for (SourceNode *step = from, *base; (base = source_path_base(ctx, step)) != NULL; step = base)
        if (source_is_index(ctx, step) || source_is(step, XR_HIR_NODE_OPTIONAL_FORCE))
            return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_PLACE_READ, .type=place.type, .args={place.id}}, &found);
    return ctx->diagnostic.status == XR_XIR_OK;
}
static bool source_local_name_free(SourceContext *ctx, SourceNode *node, const char *name) {
    for (const SourceName *p = ctx->locals; p != ctx->scope; p = p->next) {
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
        if (source_text_same(ctx, NULL, p->name, name))
            return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "E0302: this name is declared twice");
    }
    return true;
}
/* The checks that both kinds of place need. */
static bool source_borrowed_type(SourceContext *ctx, SourceNode *node, const SourceVarDeclForm *decl, XrXirType type) {
    XrXirType annotation = type;
    if (decl->type_annotation && !source_type(ctx, decl->type_annotation, &annotation)) return false;
    if (annotation != type)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0352: a name given `ref` has the type of its place; leave the type out");
    uint32_t views = 0;
    const XrXirStatus status = xr_xir_compile_view_type_flags(&ctx->compile, &ctx->types, type, &views);
    if (status != XR_XIR_OK || views || type == XR_XIR_UNIT)
        return source_fail(ctx, node, status == XR_XIR_OK ? XR_XIR_BAD_TYPE : status, type == XR_XIR_UNIT ?
            "E0356: there is no value here that a name could refer to" :
            "E0356: a view refers to its data already; use it without `ref`");
    return true;
}
/* A loan of PLACE, with the right to write it or without. */
static bool source_borrowed_loan(SourceContext *ctx, SourceValue place, bool readonly, SourceValue *loan) {
    XrXirType type;
    return source_intern_type(ctx, (XrXirTypeNode){.kind=readonly ? XR_XIR_TYPE_SLICE : XR_XIR_TYPE_MUT_SLICE,
            .element=place.type}, &type) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_PLACE_LOAN, .type=type, .args={place.id}}, loan);
}
/* Whether the type that a name given `ref` at PLACE shows is still open, as it
 * is for the variable FROM that it stands for as a whole. */
static bool source_borrowed_inferred(SourceContext *ctx, SourceNode *from, uint32_t place) {
    const SourceName *start = source_is_name(from) ? visible_name(ctx, source_variable_form(ctx, from).name) : NULL;
    const XrXirPlaceKind kind = source_recipe_place_kind(ctx, place);
    return start && start->inferred && (kind == XR_XIR_PLACE_LENT || xr_xir_place_is_binding(kind));
}
/* The map that FROM looks a key up in with `get`, or NULL. Nothing else gives a
 * result that depends on a place, so no other call can follow `ref`. */
static SourceNode *source_borrowed_query(SourceContext *ctx, SourceNode *from, XrXirType *type) {
    SourceExpectedType known = {0};
    if (!source_is(from, XR_HIR_NODE_CALL)) return NULL;
    const SourceCallExprForm call = source_call_expr_form(ctx, from);
    if (!source_is_member(ctx, call.callee)) return NULL;
    const SourceMemberAccessForm access = source_member_access_form(ctx, call.callee);
    if (!source_text_same(ctx, NULL, access.name, "get") || !source_known_type(ctx, access.object, &known) ||
        !xr_xir_type_is_map(&ctx->types, known.type)) return NULL;
    *type = known.type;
    return access.object;
}
/* What the key has in MAP, or null. Nothing may change the map for as long as
 * the name is used, so the value that was found stays the one in the map. */
static bool source_borrowed_found(SourceContext *ctx, SourceNode *node, const SourceVarDeclForm *decl,
    SourceNode *map, XrXirType type, SourceBorrowed *borrowed) {
    SourceValue place = {0}, loan, lent, container;
    bool settled = false;
    if (!decl->is_const)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE,
            "E0353: what `get` finds can only be read; write `const`, or `var name = ref map[key]` to change an entry that is there");
    if (!source_borrowed_settled(ctx, map, borrowed, &settled)) return false;
    if (settled) return true;
    if (!source_value_place_mode(ctx, map, &place, SOURCE_PLACE_READ) || !source_borrowed_present(ctx, map, place) ||
        !source_borrowed_loan(ctx, place, true, &loan) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_LOAN_PLACE, .type=place.type, .args={place.id, loan.id}}, &lent) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_PLACE_READ, .type=place.type, .args={lent.id}}, &container) ||
        !source_hash_call(ctx, decl->initializer, &container, type, &borrowed->value)) return false;
    borrowed->owned = borrowed->evaluated = true;
    borrowed->owner = loan.id;
    return true;
}
static bool source_borrowed_binding(SourceContext *ctx, SourceNode *node, const SourceVarDeclForm *decl,
    SourceBorrowed *borrowed) {
    SourceNode *from = decl->initializer;
    SourceValue place = {0}, loan;
    SourceExpectedType known;
    bool settled = false;
    if (source_is(from, XR_HIR_NODE_CONVERT))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0352: a name given `ref` has the type of its place; leave the type out");
    SourceNode *map = source_borrowed_query(ctx, from, &known.type);
    if (map) return source_borrowed_found(ctx, node, decl, map, known.type, borrowed);
    if (ctx->diagnostic.status != XR_XIR_OK || !source_borrowed_settled(ctx, from, borrowed, &settled)) return false;
    if (settled) {
        if (!decl->is_const)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE,
                "E0353: this place can only be read; write `const` instead of `var`, or use `copy` for a value of its own");
        return source_known_type(ctx, from, &known) && source_borrowed_type(ctx, node, decl, known.type);
    }
    if (!source_value_place_mode(ctx, from, &place, decl->is_const ? SOURCE_PLACE_READ : SOURCE_PLACE_EDIT) ||
        !source_borrowed_type(ctx, node, decl, place.type) || !source_borrowed_present(ctx, from, place)) return false;
    if (!source_borrowed_loan(ctx, place, decl->is_const, &loan) || !source_local_name_free(ctx, node, decl->name)) return false;
    SourceName *symbol = source_name_allocate(ctx);
    if (!symbol) return false;
    /* owned: This AST loan ends with Source construction; HIR/history copy the name. */
    *symbol = (SourceName){.node=node, .kind=SOURCE_LOCAL, .name=decl->name, .type=place.type, .module=ctx->module,
        .index=loan.id, .lent_place=place.id, .borrowed=true, .lent=true, .mutable=!decl->is_const,
        .declared_const=decl->is_const, .inferred=source_borrowed_inferred(ctx, from, place.id), .annotation=place.type,
        .has_annotation=decl->type_annotation != NULL, .initializer_locals=ctx->locals};
    if (!source_query_declare(ctx, symbol, XR_XIR_SOURCE_BINDING, ctx->bodies[ctx->function].declaration,
            source_query_range(ctx, node, symbol->name)) || !source_hir_value_declared(ctx, node, symbol, loan)) return false;
    symbol->next = ctx->locals;
    ctx->locals = symbol;
    source_query_binding_type(ctx, symbol);
    return borrowed->declared = true;
}
