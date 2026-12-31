/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_ref_overlap.inc.c - Exclusive ref places of one call
 *
 * KEY CONCEPT:
 *   Every ref argument of one call, and a ref receiver, borrows its place
 *   exclusively, so no two of them may overlap, and no value that the call
 *   reads in its place may overlap one either. Places are compared by their
 *   paths from the root binding: only a split at different field names proves
 *   two places disjoint; an index never does, even between two constants, and
 *   a path that ends first contains the other. Fields of class objects are
 *   compared the same way from every pair of class receivers, because two
 *   different paths can reach one object.
 */
typedef enum SourceRefOverlap {
    SOURCE_REF_DISJOINT,
    SOURCE_REF_CONTAINED,
    SOURCE_REF_INDEXED,
    SOURCE_REF_OBJECTS,
} SourceRefOverlap;
/* Selectors run root-first; each records the declared type it selects from,
 * UNIT when that type is not known. What a nullable place holds overlaps the
 * place, so `!` and `?.` are no selectors. A receiver that is no variable has no ROOT. */
typedef struct SourceRefPath {
    SourceNode *steps[128];
    XrXirType receivers[128];
    uint32_t count;
    SourceName *root;
} SourceRefPath;
static bool source_ref_path(SourceContext *ctx, SourceNode *node, SourceRefPath *path) {
    SourceNode *steps[128]; uint32_t count;
    if (!source_path_nodes(ctx,node,NULL,steps,&count,&path->root)) return false;
    XR_CHECK(count <= 128,"source place depth stays within its selector table");
    XrXirType type = XR_XIR_UNIT;
    if (source_name_holds_value(path->root))
        type = source_read_type(ctx,node,path->root);
    if (xr_xir_type_is_cell(&ctx->types,type)) type = xr_xir_cell_element(&ctx->types,type);
    path->count = 0;
    while (count) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        SourceNode *step = steps[--count];
        if (!source_opens_nullable(step)) {
            path->steps[path->count] = step;
            path->receivers[path->count++] = type;
        }
        if (type != XR_XIR_UNIT && !source_path_step_type(ctx,step,&type)) return false;
    }
    return ctx->diagnostic.status == XR_XIR_OK;
}
/* Compares two paths that start at one storage owner. An index pair may select
 * one element, so the walk continues as if it did: different elements are
 * disjoint anyway, and on one element a later split at different field names
 * still proves the places disjoint. A path that ends first contains the other. */
static SourceRefOverlap source_ref_paths_from(SourceContext *ctx, const SourceRefPath *first, uint32_t a,
    const SourceRefPath *second, uint32_t b) {
    SourceRefOverlap overlap = SOURCE_REF_CONTAINED;
    for (; a < first->count && b < second->count; ++a, ++b) {
        SourceNode *left = first->steps[a], *right = second->steps[b];
        if (!source_is_member(ctx, left) || !source_is_member(ctx, right)) {
            overlap = SOURCE_REF_INDEXED;
            continue;
        }
        if (!source_text_same(ctx,left,source_member_access_form(ctx, left).name,source_member_access_form(ctx, right).name))
            return SOURCE_REF_DISJOINT;
    }
    return overlap;
}
/* A field step selects storage inside a class object when its receiver is a
 * class; an unknown receiver type is treated as one. */
static bool source_ref_object_step(SourceContext *ctx, const SourceRefPath *path, uint32_t level) {
    if (!source_is_member(ctx, path->steps[level])) return false;
    XrXirType receiver = path->receivers[level];
    return receiver == XR_XIR_UNIT || xr_xir_type_is_class(&ctx->types,receiver);
}
static bool source_ref_class_descends(SourceContext *ctx, uint32_t declaration, uint32_t ancestor) {
    for (uint32_t depth = 0; depth <= ctx->nominals.count; ++depth) {
        if (declaration >= ctx->nominals.count) return true;
        if (declaration == ancestor) return true;
        uint32_t parent = ctx->nominals.declarations[declaration].parent;
        if (!parent) return false;
        declaration = parent - 1;
    }
    return true;
}
/* Two receivers can be one object only when one class is the other or
 * inherits from it. Unknown types stay conservative. */
static bool source_ref_classes_related(SourceContext *ctx, XrXirType first, XrXirType second) {
    if (first == XR_XIR_UNIT || second == XR_XIR_UNIT || first == second) return true;
    const XrXirTypeNode *a = xr_xir_type_node(&ctx->types,first), *b = xr_xir_type_node(&ctx->types,second);
    if (!a || !b) return true;
    return source_ref_class_descends(ctx,a->nominal.declaration,b->nominal.declaration) ||
        source_ref_class_descends(ctx,b->nominal.declaration,a->nominal.declaration);
}
/* Whether two places of one call may overlap. Places in class objects reached
 * from different receivers are one place when both receivers are one object.
 * Nothing here proves that they differ, and the program does not compare them
 * as it runs, so they count as one. */
static bool source_places_overlap(SourceContext *ctx, SourceNode *earlier, SourceNode *later, SourceRefOverlap *overlap) {
    SourceRefPath first, second;
    *overlap = SOURCE_REF_DISJOINT;
    if (!source_ref_path(ctx,earlier,&first) || !source_ref_path(ctx,later,&second)) return false;
    if (first.root && first.root == second.root) *overlap = source_ref_paths_from(ctx,&first,0,&second,0);
    for (uint32_t a = 0; a < first.count && *overlap == SOURCE_REF_DISJOINT; ++a) {
        if (!source_request_poll(ctx,later)) return false;
        if (!source_ref_object_step(ctx,&first,a)) continue;
        for (uint32_t b = 0; b < second.count; ++b)
            if (source_ref_object_step(ctx,&second,b) &&
                source_ref_classes_related(ctx,first.receivers[a],second.receivers[b]) &&
                source_ref_paths_from(ctx,&first,a,&second,b) != SOURCE_REF_DISJOINT) *overlap = SOURCE_REF_OBJECTS;
    }
    return ctx->diagnostic.status == XR_XIR_OK;
}
/* Refuses the place of `later` when it may overlap `earlier`, another ref place
 * of the same call; the diagnostic names the root that starts the later place. */
static bool source_reference_disjoint(SourceContext *ctx, SourceNode *earlier, SourceNode *later) {
    SourceRefOverlap overlap;
    if (!source_places_overlap(ctx,earlier,later,&overlap)) return false;
    if (overlap == SOURCE_REF_DISJOINT) return true;
    SourceNode *site = source_ref_root_syntax(ctx,later);
    return source_fail(ctx,site ? site : later,XR_XIR_BAD_TYPE,overlap == SOURCE_REF_CONTAINED ?
        "E0382: ref arguments of one call must not alias" : overlap == SOURCE_REF_INDEXED ?
        "E0382: ref arguments of one call must not alias; an index never proves two places disjoint" :
        "E0382: ref arguments of one call may be the same class field, because nothing proves that their objects differ");
}
/* A call reads a value of such a type where it is. Anything else that it reads
 * is out of its place before the call begins. */
static bool source_type_read_in_place(SourceContext *ctx, XrXirType type, uint32_t depth) {
    const XrXirTypeNode *node = xr_xir_type_node(&ctx->types, type);
    if (!node) return type == XR_XIR_JSON_VALUE;
    if (!depth) return true;
    switch (node->kind) {
    case XR_XIR_TYPE_ARRAY: case XR_XIR_TYPE_MAP: case XR_XIR_TYPE_SET: case XR_XIR_TYPE_FIXED_ARRAY: case XR_XIR_TYPE_TUPLE: return true;
    case XR_XIR_TYPE_NULLABLE: return source_type_read_in_place(ctx, node->element, depth - 1);
    case XR_XIR_TYPE_DATA_UNION:
        for (uint32_t p = 0; p < node->parameter_count; ++p)
            if (source_type_read_in_place(ctx, node->parameters[p].type, depth - 1)) return true;
        return false;
    case XR_XIR_TYPE_NOMINAL: return xr_xir_type_is_struct(&ctx->types, type);
    default: return false;
    }
}
/* Refuses a call that lends the place REFERENCE and reads READ, a value of TYPE, from an overlapping place. */
static bool source_reference_unread(SourceContext *ctx, SourceNode *reference, SourceNode *read, XrXirType type) {
    SourceRefOverlap overlap;
    if (!read || !source_type_read_in_place(ctx,type,16) ||
        (!source_ref_root_syntax(ctx,read) && !source_path_object(ctx,read))) return ctx->diagnostic.status == XR_XIR_OK;
    if (!source_places_overlap(ctx,reference,read,&overlap)) return false;
    return overlap == SOURCE_REF_DISJOINT || source_fail(ctx,read,XR_XIR_BAD_TYPE,overlap == SOURCE_REF_CONTAINED ?
        "E0382: this call changes a value and reads it too; keep what it reads in a `const` first" : overlap == SOURCE_REF_INDEXED ?
        "E0382: this call may change a value and read it too, because an index never proves two places disjoint; "
        "keep what it reads in a `const` first" :
        "E0382: this call may change a class field and read it too, because nothing proves that their objects differ; "
        "keep what it reads in a `const` first");
}
