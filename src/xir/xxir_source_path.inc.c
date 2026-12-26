/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_path.inc.c - Logical source places with evaluated-once selectors
 */
/* The object whose field is the nearest one on the way out from NODE, or NULL.
 * An object keeps its identity, so a change of what its fields hold changes
 * nothing about where the object was read from. An instance that is still under
 * construction is no object yet. */
static SourceNode *source_path_object(SourceContext *ctx, SourceNode *node) {
    uint32_t depth = 0;
    for (SourceNode *base; node && (base = source_path_base(ctx, node)); node = base) {
        SourceExpectedType known;
        if (++depth > 128 - ctx->depth || !source_known_type(ctx, base, &known)) return NULL;
        if (!source_is_member(ctx, node) || !xr_xir_type_is_class(&ctx->types, known.type)) continue;
        const SourceName *self = source_is(base, XR_HIR_NODE_THIS) ? visible_name(ctx, "this") : NULL;
        return self && self->construction ? NULL : base;
    }
    return NULL;
}
/* The steps from NODE back to its root, or to the OBJECT that they start at,
 * the last one first. A `!` right behind a name whose checks already opened
 * that layer is no step. A `?.` there looks at the next layer, if there is one. */
static bool source_path_nodes(SourceContext *ctx, SourceNode *node, const SourceNode *object, SourceNode **steps,
    uint32_t *count, SourceName **root) {
    *count = 0; *root = NULL;
    for (SourceNode *base; node != object && (base = source_path_base(ctx, node)); node = base) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (*count >= 128 - ctx->depth)
            return source_fail(ctx,node,XR_XIR_BUDGET,"source place depth exhausted");
        steps[(*count)++] = node;
    }
    if (node == object) return true;
    if (source_is_name(node) || source_is(node, XR_HIR_NODE_THIS))
        *root = visible_name(ctx,source_is(node, XR_HIR_NODE_THIS) ? "this" : source_variable_form(ctx, node).name);
    for (uint32_t open = source_narrowing(ctx, node, *root).layers;
        open && *count && source_is(steps[*count - 1], XR_HIR_NODE_OPTIONAL_FORCE); --open) --*count;
    return true;
}
/* The field that the member STEP names in a value of TYPE, or NULL. */
static const XrXirNominalField *source_declared_field(SourceContext *ctx, SourceNode *step, XrXirType type) {
    const XrXirTypeNode *container = xr_xir_type_node(&ctx->types,type);
    if (!container || (!xr_xir_type_is_struct(&ctx->types,type) && !xr_xir_type_is_class(&ctx->types,type))) return NULL;
    const XrXirNominalDeclaration *decl = &ctx->nominals.declarations[container->nominal.declaration];
    const char *name = source_member_access_form(ctx, step).name;
    for (uint32_t f = 0; f < decl->field_count && ctx->diagnostic.status == XR_XIR_OK; ++f) {
        const XrXirNominalField *field = &decl->fields[f];
        if (source_text_size(ctx, name) == field->name.length &&
            source_span_same(ctx, NULL, name, field->name.bytes, field->name.length)) return field;
    }
    return NULL;
}
/* One declared step of a place: the element of an indexed container, the field
 * of a struct or class, or what a nullable place holds. An undeclared step
 * leaves the type UNIT. */
static bool source_path_step_type(SourceContext *ctx, SourceNode *step, XrXirType *type) {
    if (source_opens_nullable(step)) {
        if (xr_xir_type_is_nullable(&ctx->types,*type)) *type = xr_xir_nullable_element(&ctx->types,*type);
        return true;
    }
    if (source_is_index(ctx, step)) {
        *type = xr_xir_type_is_array(&ctx->types,*type) ? xr_xir_array_element(&ctx->types,*type) :
            xr_xir_type_is_map(&ctx->types,*type) ? xr_xir_map_element(&ctx->types,*type) : XR_XIR_UNIT;
        return true;
    }
    const XrXirNominalField *field = source_declared_field(ctx, step, *type);
    const XrXirTypeNode *container = xr_xir_type_node(&ctx->types,*type);
    *type = XR_XIR_UNIT;
    if (!field) return ctx->diagnostic.status == XR_XIR_OK;
    SourceSubstitution substitution = {container->nominal.arguments,container->nominal.argument_count};
    return source_substitute(ctx,&substitution,field->type,0,type);
}
/* Whether what the path from ROOT, or from the OBJECT, to NODE names keeps the
 * value that it has now: the binding is never assigned, or a field on the way
 * takes one value for good. */
static bool source_path_settled(SourceContext *ctx, SourceNode *const *steps, uint32_t count,
    const SourceName *root, XrXirType type, bool *settled) {
    *settled = root && !root->mutable && !root->construction && !root->lent;
    while (count && !*settled) {
        SourceNode *step = steps[--count];
        if (source_is_member(ctx, step)) {
            const XrXirNominalField *field = source_declared_field(ctx, step, type);
            *settled = field && !(field->flags & XR_XIR_FIELD_MUTABLE);
        }
        if (!source_path_step_type(ctx,step,&type)) return false;
    }
    return true;
}
/* Method selection inspects declarations without evaluating a receiver or index.
 * Actual place construction independently checks access and records references. */
static bool source_path_type(SourceContext *ctx, SourceNode *node, XrXirType *type) {
    SourceNode *steps[128]; uint32_t count; SourceName *root;
    *type = XR_XIR_UNIT;
    SourceNode *object = source_path_object(ctx, node);
    SourceExpectedType read = {0};
    if (!source_path_nodes(ctx,node,object,steps,&count,&root) || (object && !source_known_type(ctx,object,&read))) return false;
    if (!object && (!root || (root->kind != SOURCE_LOCAL && root->kind != SOURCE_SLOT))) return true;
    *type = object ? read.type : source_read_type(ctx, node, root);
    while (count) {
        if (!source_path_step_type(ctx,steps[--count],type)) return false;
        if (*type == XR_XIR_UNIT) return true;
    }
    return true;
}
/* PLACE becomes what the nullable place that it names holds. */
static bool source_unwrap_place(SourceContext *ctx, SourceNode *node, SourceValue *place) {
    XrXirTypedPlaceAction action;
    if (!source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_UNWRAP,.parent=place->place},&action)) return false;
    uint32_t before = ctx->bodies[ctx->function].count;
    if (!source_recipe_record(ctx,(XrXirInstruction){action.operation,action.type,{place->id},{0},0,{0}},place) ||
        !source_hir_place_emitted(ctx,&action,place,before)) return false;
    place->place = action.place;
    return true;
}
/* The place of an object that has been read, where a path through its fields starts. */
static bool source_object_place(SourceContext *ctx, SourceNode *node, SourceNode *object, SourceValue *place) {
    SourceValue handle;
    XrXirTypedPlaceAction action;
    if (!expression(ctx, object, &handle) || !source_hir_place_check(ctx, node, (XrXirTypedPlaceInput){
        .kind=XR_XIR_TYPED_PLACE_OBJECT, .type=handle.type, .base=handle.id}, &action)) return false;
    const uint32_t before = ctx->bodies[ctx->function].count;
    if (!source_recipe_record(ctx, (XrXirInstruction){action.operation, action.type, {handle.id}, {0}, 0, {0}}, place) ||
        !source_hir_place_emitted(ctx, &action, place, before)) return false;
    place->place = action.place;
    return true;
}
static bool source_optional_place(SourceContext *ctx, SourceNode *node, SourceValue *place);
/* What the place of a path is for: a change, a `ref`, or a view that reads. */
typedef enum { SOURCE_PLACE_EDIT, SOURCE_PLACE_REFERENCE, SOURCE_PLACE_READ } SourcePlaceUse;
/* The place of the binding at the root of a path and what its checks opened.
 * COUNT loses the steps that this covers. */
static bool source_path_start(SourceContext *ctx, SourceNode *node, SourceNode *const *steps, uint32_t *count,
    SourceName *root, SourcePlaceUse use, SourceValue *place) {
    if (root && root->construction && *count && source_is_member(ctx, steps[*count - 1]))
        return source_constructor_place(ctx, steps[--*count], root->type, place);
    /* A value root is addressed through its storage, which holds the whole
     * optional or union; a member of a union has no such place. */
    const SourceNarrowing known=source_narrowing(ctx,node,root);
    if(use!=SOURCE_PLACE_READ&&root&&root->lent&&!root->mutable)return source_fail(ctx,node,XR_XIR_BAD_TYPE,
        "E0353: a `const` name given `ref` only reads its place; give a `var` name `ref` to change it");
    if(known.member&&use==SOURCE_PLACE_READ)return source_fail(ctx,node,XR_XIR_BAD_TYPE,
        "E0356: a view of the member that a union holds is not supported yet; give the member a name of its own first");
    if(known.member)return source_fail(ctx,node,XR_XIR_BAD_TYPE,
        "part of a narrowed union value cannot be changed in place yet; change a copy and assign it back");
    XrXirTypedBodyBinding binding={0};
    if(root&&!source_hir_binding_receive(ctx,node,root,&binding))return false;
    XrXirTypedPlaceAction root_action;
    if(!source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_ROOT,
        .root=binding,.type=root?root->type:XR_XIR_UNIT,.reference=use==SOURCE_PLACE_REFERENCE,
        .failure=root&&!root->mutable&&source_text_same(ctx,NULL,root->name,"this")?source_read_only(ctx,root):NULL},
        &root_action))return false;
    const SourceName saved = *root;
    if (!source_query_reference(ctx,source_ref_root_syntax(ctx,node),root,root,
        use==SOURCE_PLACE_READ?XR_XIR_SOURCE_READ:XR_XIR_SOURCE_READ_WRITE)) return false;
    SourceValue storage = {0};
    if (!source_binding_root(ctx, &saved, &storage)) return false;
    *place = (SourceValue){.id=storage.id,.type=root_action.type};
    if(!source_hir_place_emitted(ctx,&root_action,place,ctx->bodies[ctx->function].count))return false;
    place->place=root_action.place;
    for (uint32_t layer = 0; layer < known.layers; ++layer)
        if (!source_unwrap_place(ctx, node, place)) return false;
    return true;
}
static bool source_value_place_mode(SourceContext *ctx, SourceNode *node, SourceValue *place, SourcePlaceUse use) {
    SourceNode *steps[128]; uint32_t count; SourceName *root;
    const unsigned access = use==SOURCE_PLACE_READ ? 0u : 3u;
    SourceNode *object = source_path_object(ctx, node);
    if (!source_path_nodes(ctx,node,object,steps,&count,&root) || !(object ?
        source_object_place(ctx,node,object,place) :
        source_path_start(ctx,node,steps,&count,root,use,place))) return false;
    while (count) {
        SourceNode *step = steps[--count];
        if (source_opens_nullable(step)) {
            if (xr_xir_type_is_nullable(&ctx->types, place->type) && !(source_is(step, XR_HIR_NODE_OPTIONAL_BIND) ?
                source_optional_place(ctx, step, place) : source_unwrap_place(ctx, step, place))) return false;
        } else if (source_is_member(ctx, step)) {
            XrXirTypedPlaceAction receiver_action;
            if(!source_hir_place_check(ctx,step,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_FIELD_BASE,.parent=place->place},&receiver_action)||
                !source_hir_place_emitted(ctx,&receiver_action,NULL,ctx->bodies[ctx->function].count))return false;
            uint32_t field; XrXirType type;
            if(!source_struct_field(ctx,step,receiver_action.type,source_member_access_form(ctx, step).name,access,&field,&type))return false;
            XrXirTypedPlaceAction action;
            if(!source_hir_place_check(ctx,step,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_FIELD,
                .parent=place->place,.type=type,.field=field,.access=access},&action))return false;
            uint32_t before=ctx->bodies[ctx->function].count;
            if(!source_recipe_record(ctx,(XrXirInstruction){action.operation,action.type,{place->id},{0},action.immediate,{0}},place)||
                !source_hir_place_emitted(ctx,&action,place,before))return false;
            place->place=action.place;
        } else {
            XrXirTypedPlaceAction shape;
            if(!source_hir_place_check(ctx,step,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_SHAPE,.parent=place->place},&shape)||
                !source_hir_place_emitted(ctx,&shape,NULL,ctx->bodies[ctx->function].count))return false;
            XrXirType key=shape.key;SourceValue index;
            if (!source_expression(ctx,source_index_get_form(ctx, step).index,
                (SourceExpectedType){true,key,false},&index)) return false;
            XrXirTypedPlaceAction action;
            if(!source_hir_place_check(ctx,step,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_INDEX,.parent=place->place,
                .key=index.type,.selector=index.id},&action))return false;
            uint32_t before=ctx->bodies[ctx->function].count;
            if(!source_recipe_record(ctx,(XrXirInstruction){action.operation,action.type,{place->id,index.id},{0},0,{0}},place)||
                !source_hir_place_emitted(ctx,&action,place,before))return false;
            place->place=action.place;
        }
        /* The receiver of `?.` shares its text with the link behind it, which says the type. */
        if (!source_is(step, XR_HIR_NODE_OPTIONAL_BIND) && !source_query_expression(ctx,step,place->type)) return false;
    }
    return true;
}

static bool source_value_place(SourceContext *ctx, SourceNode *node, SourceValue *place) {
    return source_value_place_mode(ctx,node,place,SOURCE_PLACE_EDIT);
}
/* The binding that NODE names as a whole, or a reference to the part that it
 * names. A name lends a `ref` argument its declared type, and a RECEIVER what
 * its checks proved it to hold. */
static bool source_reference_root(SourceContext *ctx, SourceNode *node, bool receiver, SourceValue *cell) {
    SourceNode *root_node=source_ref_root_syntax(ctx,node);
    SourceName *root=source_ref_binding(ctx,node);
    const SourceNarrowing known=receiver?source_narrowing(ctx,node,root):(SourceNarrowing){0,XR_XIR_UNIT};
    const bool whole=root_node==node&&!known.layers&&!known.member;
    if(!source_path_object(ctx,node)&&!source_hir_reference(ctx,node,root,!whole,source_read_only(ctx,root)))return false;
    if (whole) {
        return source_query_reference(ctx,node,root,root,XR_XIR_SOURCE_READ_WRITE) &&
            source_binding_root(ctx,root,cell);
    }
    SourceValue place={0}; XrXirType physical;
    if (!source_value_place_mode(ctx,node,&place,SOURCE_PLACE_REFERENCE)) return false;
    XrXirTypedPlaceAction leaf;
    if(!source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_REF_LEAF,.parent=place.place},&leaf)||
        !source_hir_place_emitted(ctx,&leaf,NULL,ctx->bodies[ctx->function].count)||!source_cell_type(ctx,leaf.type,&physical))return false;
    XrXirTypedPlaceAction action;
    if(!source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_REFERENCE,
        .parent=place.place,.type=physical},&action))return false;
    uint32_t before=ctx->bodies[ctx->function].count;
    return source_recipe_record(ctx,(XrXirInstruction){action.operation,action.type,{place.id,0},{0},0,{0}},cell)&&
        source_hir_place_emitted(ctx,&action,cell,before);
}
/* The callee reads and writes the lent place by its declared type. What the
 * place holds therefore keeps that type, also where a function is in it. A
 * closure that lends a captured binding fixes it for the function that owns it. */
static bool source_reference_place(SourceContext *ctx, SourceNode *node, bool receiver, SourceValue *cell) {
    SourceValue root = {0};
    if (!source_reference_root(ctx,node,receiver,&root) || !source_whole_reference(ctx,root,cell)) return false;
    if (!source_root_type(ctx,cell->type)) return ctx->diagnostic.status == XR_XIR_OK;
    uint32_t parameters = ctx->functions[ctx->function].parameter_count;
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (cell->id >= parameters) body->recipes[cell->id - parameters].root.kind = 1;
    else if (cell->id < body->root_capture_count) body->root_captures[cell->id] = false;
    return true;
}
