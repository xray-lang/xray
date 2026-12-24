/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_path.inc.c - Logical source places with evaluated-once selectors
 */
/* The steps from NODE back to its root, the last one first. A `!` right behind
 * a name whose checks already opened that layer is no step. */
static bool source_path_nodes(SourceContext *ctx, SourceNode *node, SourceNode **steps,
    uint32_t *count, SourceName **root) {
    *count = 0; *root = NULL;
    for (SourceNode *base; node && (base = source_path_base(ctx, node)); node = base) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (*count >= 128 - ctx->depth)
            return source_fail(ctx,node,XR_XIR_BUDGET,"source place depth exhausted");
        steps[(*count)++] = node;
    }
    if (node && (source_is_name(node) || source_is(node, XR_HIR_NODE_THIS)))
        *root = visible_name(ctx,source_is(node, XR_HIR_NODE_THIS) ? "this" : source_variable_form(ctx, node).name);
    for (uint32_t open = source_narrowing(ctx, node, *root).layers;
        open && *count && source_is(steps[*count - 1], XR_HIR_NODE_OPTIONAL_FORCE); --open) --*count;
    return true;
}
/* One declared step of a place: the element of an indexed container, the field
 * of a struct or class, or what a nullable place holds. An undeclared step
 * leaves the type UNIT. */
static bool source_path_step_type(SourceContext *ctx, SourceNode *step, XrXirType *type) {
    if (source_is(step, XR_HIR_NODE_OPTIONAL_FORCE)) {
        if (xr_xir_type_is_nullable(&ctx->types,*type)) *type = xr_xir_nullable_element(&ctx->types,*type);
        return true;
    }
    if (source_is_index(ctx, step)) {
        *type = xr_xir_type_is_array(&ctx->types,*type) ? xr_xir_array_element(&ctx->types,*type) :
            xr_xir_type_is_map(&ctx->types,*type) ? xr_xir_map_element(&ctx->types,*type) : XR_XIR_UNIT;
        return true;
    }
    const XrXirTypeNode *container = xr_xir_type_node(&ctx->types,*type);
    if (!container || (!xr_xir_type_is_struct(&ctx->types,*type) && !xr_xir_type_is_class(&ctx->types,*type))) {
        *type = XR_XIR_UNIT; return true;
    }
    const XrXirNominalDeclaration *decl = &ctx->nominals.declarations[container->nominal.declaration];
    SourceSubstitution substitution = {container->nominal.arguments,container->nominal.argument_count};
    *type = XR_XIR_UNIT;
    const char *name = source_member_access_form(ctx, step).name;
    for (uint32_t f = 0; f < decl->field_count; ++f) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        const XrXirNominalField *field = &decl->fields[f];
        if (source_text_size(ctx, name) == field->name.length && source_span_same(ctx, NULL, name, field->name.bytes, field->name.length))
            return source_substitute(ctx,&substitution,field->type,0,type);
    }
    return true;
}
/* Method selection inspects declarations without evaluating a receiver or index.
 * Actual place construction independently checks access and records references. */
static bool source_path_type(SourceContext *ctx, SourceNode *node, XrXirType *type) {
    SourceNode *steps[128]; uint32_t count; SourceName *root;
    *type = XR_XIR_UNIT;
    if (!source_path_nodes(ctx,node,steps,&count,&root)) return false;
    if (!root || (root->kind != SOURCE_LOCAL && root->kind != SOURCE_SLOT)) return true;
    *type = source_read_type(ctx, node, root);
    while (count) {
        if (!source_path_step_type(ctx,steps[--count],type)) return false;
        if (*type == XR_XIR_UNIT) return true;
    }
    return true;
}
/* The type of the root of a path once the `!` right behind it are done. */
static XrXirType source_path_opened(SourceContext *ctx, SourceNode *const *steps, uint32_t *count, XrXirType type) {
    for (; *count && source_is(steps[*count - 1], XR_HIR_NODE_OPTIONAL_FORCE); --*count)
        if (xr_xir_type_is_nullable(&ctx->types, type)) type = xr_xir_nullable_element(&ctx->types, type);
    return type;
}
static bool source_path_root_type(SourceContext *ctx, SourceNode *node, const SourceName *root, XrXirType *type) {
    SourceNode *steps[128]; uint32_t count; SourceName *named;
    if (!source_path_nodes(ctx,node,steps,&count,&named)) return false;
    *type = source_path_opened(ctx,steps,&count,source_read_type(ctx,node,root));
    return ctx->diagnostic.status == XR_XIR_OK;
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
/* The place at the root of a path and what its checks and the first `!` open.
 * COUNT loses the steps that this covers. */
static bool source_path_start(SourceContext *ctx, SourceNode *node, SourceNode *const *steps, uint32_t *count,
    SourceName *root, bool reference, SourceValue *place) {
    if (root && root->construction && *count && source_is_member(ctx, steps[*count - 1]))
        return source_constructor_place(ctx, steps[--*count], root->type, reference, place);
    /* An unrebindable class binding still lets its fields change: the identity roots the path. */
    const SourceNarrowing known=source_narrowing(ctx,node,root);
    XrXirType root_type=source_narrowed_type(ctx,root,known),declared=root?root->type:XR_XIR_UNIT;
    uint32_t inside=*count;
    const XrXirType opened=source_path_opened(ctx,steps,&inside,root_type);
    const bool identity=xr_xir_type_is_class(&ctx->types,opened);
    /* A place holds the whole optional, and `!` and checks name what is inside. */
    if(identity)root_type=opened;
    else if(!known.member)root_type=declared;
    /* A value root is addressed through its storage, which holds the whole
     * union; a member of it has no such place. */
    else return source_fail(ctx,node,XR_XIR_BAD_TYPE,
        "part of a narrowed union value cannot be changed in place yet; change a copy and assign it back");
    XrXirTypedBodyBinding binding={0};
    if(root&&!source_hir_binding_receive(ctx,node,root,&binding))return false;
    XrXirTypedPlaceAction root_action;
    if(!source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_ROOT,
        .root=binding,.type=root_type,.reference=reference},&root_action))return false;
    bool object_root=root_action.object_root;
    SourceName saved = *root;
    if (!source_query_reference(ctx,source_ref_root_syntax(ctx,node),root,root,object_root ? XR_XIR_SOURCE_READ : XR_XIR_SOURCE_READ_WRITE)) return false;
    uint32_t root_before=ctx->bodies[ctx->function].count;
    if (object_root) {
        SourceValue handle;
        /* A binding narrowed to hold a value roots the path at that value. */
        if (!source_binding_read(ctx, &saved, &handle) || !source_narrow_value(ctx, node, known, &handle)) return false;
        for (; *count > inside; --*count)
            if (xr_xir_type_is_nullable(&ctx->types, handle.type) && !source_unwrap_value(ctx, steps[*count - 1], handle, &handle)) return false;
        if (!source_recipe_record(ctx,(XrXirInstruction){root_action.operation,root_action.type,{handle.id,0},{0},0,{0}},place)) return false;
    } else {
        SourceValue storage = {0};
        if (!source_binding_root(ctx, &saved, &storage)) return false;
        *place = (SourceValue){.id=storage.id,.type=root_action.type};
        root_before=ctx->bodies[ctx->function].count;
    }
    if(!source_hir_place_emitted(ctx,&root_action,place,root_before))return false;
    place->place=root_action.place;
    for (uint32_t layer = object_root ? known.layers : 0; layer < known.layers; ++layer)
        if (!source_unwrap_place(ctx, node, place)) return false;
    return true;
}
static bool source_value_place_mode(SourceContext *ctx, SourceNode *node, SourceValue *place, bool reference) {
    SourceNode *steps[128]; uint32_t count; SourceName *root;
    if (!source_path_nodes(ctx,node,steps,&count,&root) ||
        !source_path_start(ctx,node,steps,&count,root,reference,place)) return false;
    while (count) {
        SourceNode *step = steps[--count];
        if (source_is(step, XR_HIR_NODE_OPTIONAL_FORCE)) {
            if (xr_xir_type_is_nullable(&ctx->types, place->type) && !source_unwrap_place(ctx, step, place)) return false;
        } else if (source_is_member(ctx, step)) {
            XrXirTypedPlaceAction receiver_action;
            if(!source_hir_place_check(ctx,step,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_FIELD_BASE,.parent=place->place},&receiver_action)||
                !source_hir_place_emitted(ctx,&receiver_action,NULL,ctx->bodies[ctx->function].count))return false;
            uint32_t field; XrXirType type;
            if(!source_struct_field(ctx,step,receiver_action.type,source_member_access_form(ctx, step).name,3,&field,&type))return false;
            XrXirTypedPlaceAction action;
            if(!source_hir_place_check(ctx,step,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_FIELD,
                .parent=place->place,.type=type,.field=field,.access=3},&action))return false;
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
        if (!source_query_expression(ctx,step,place->type)) return false;
    }
    return true;
}

static bool source_value_place(SourceContext *ctx, SourceNode *node, SourceValue *place) {
    return source_value_place_mode(ctx,node,place,false);
}
/* The binding that NODE names as a whole, or a reference to the part that it
 * names. A name lends a `ref` argument its declared type, and a RECEIVER what
 * its checks proved it to hold. */
static bool source_reference_root(SourceContext *ctx, SourceNode *node, bool receiver, SourceValue *cell) {
    SourceNode *root_node=source_ref_root_syntax(ctx,node);
    SourceName *root=source_ref_binding(ctx,node);
    const SourceNarrowing known=receiver?source_narrowing(ctx,node,root):(SourceNarrowing){0,XR_XIR_UNIT};
    const bool whole=root_node==node&&!known.layers&&!known.member;
    if(!source_hir_reference(ctx,node,root,!whole,"E0353: only a `var`, or a field or element of one, can be changed here"))return false;
    if (whole) {
        return source_query_reference(ctx,node,root,root,XR_XIR_SOURCE_READ_WRITE) &&
            source_binding_root(ctx,root,cell);
    }
    SourceValue place={0}; XrXirType physical;
    if (!source_value_place_mode(ctx,node,&place,true)) return false;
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
 * place holds therefore keeps that type, also where a function is in it. */
static bool source_reference_place(SourceContext *ctx, SourceNode *node, bool receiver, SourceValue *cell) {
    SourceValue root = {0};
    if (!source_reference_root(ctx,node,receiver,&root) || !source_whole_reference(ctx,root,cell)) return false;
    uint32_t parameters = ctx->functions[ctx->function].parameter_count;
    if (cell->id >= parameters && source_root_type(ctx,cell->type))
        ctx->bodies[ctx->function].recipes[cell->id - parameters].root.kind = 1;
    return ctx->diagnostic.status == XR_XIR_OK;
}
