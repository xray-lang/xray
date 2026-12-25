/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_binding_cell.inc.c - The place of a mutable binding
 *
 * KEY CONCEPT:
 *   A source name shows the logical value. Its place is the binding itself, or
 *   the Cell through which a closure or a ref parameter reaches it.
 */
/* A new binding that takes over VALUE. The sealed function copies the value
 * first when it has another owner. */
static bool source_binding_new(SourceContext *ctx,SourceValue value,SourceValue *root) {
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_LOCAL_NEW,value.type,{value.id,0},{0},0,{0}},root);
}
/* A reference to all of ROOT, which is a binding or refers to one already. */
static bool source_whole_reference(SourceContext *ctx,SourceValue root,SourceValue *cell) {
    XrXirType type;
    if(xr_xir_type_is_cell(&ctx->types,root.type)){*cell=root;return true;}
    return source_cell_type(ctx,root.type,&type)&&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_PLACE_BORROW,type,{root.id,0},{0},0,{0}},cell);
}
/* The place of a module binding, and what it holds now. */
static bool source_slot_root(SourceContext *ctx,uint32_t slot,SourceValue *root) {
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_SLOT_PLACE,ctx->slots[slot].type,{0},{0},slot,{0}},root);
}
static bool source_slot_read(SourceContext *ctx,uint32_t slot,SourceValue *value) {
    SourceValue root={0};
    return source_slot_root(ctx,slot,&root)&&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_PLACE_READ,root.type,{root.id,0},{0},0,{0}},value);
}
/* The declaration owner chooses the route and both logical/physical types.
 * This bridge supplies only the actual stored location and operand values. */
static bool source_binding_storage(SourceContext *ctx,const SourceName *symbol,
    const XrXirTypedBindingAction *action,SourceValue *root) {
    if(symbol->index!=action->location)return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"typed binding storage differs from its declaration instance");
    if(action->route==XR_XIR_TYPED_BINDING_LOCAL_ROOT) {
        *root=(SourceValue){.id=action->location,.type=action->physical,.place={0}};return true;
    }
    if(action->route==XR_XIR_TYPED_BINDING_LOAN_ROOT)
        return source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_LOAN_PLACE,.type=action->logical,
            .args={symbol->lent_place,action->location}},root);
    if(action->route!=XR_XIR_TYPED_BINDING_SLOT_ROOT)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"typed binding action has no place");
    if(action->location>=ctx->slot_count||ctx->slots[action->location].type!=action->physical)
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"module binding type differs from its declaration");
    return source_slot_root(ctx,action->location,root);
}
static bool source_binding_root(SourceContext *ctx,const SourceName *symbol,SourceValue *root) {
    XrXirTypedBindingAction action;
    if(!source_hir_binding_use(ctx,NULL,symbol,XR_XIR_TYPED_BINDING_ROOT,(SourceValue){0},&action))return false;
    uint32_t before=ctx->bodies[ctx->function].count;
    return source_binding_storage(ctx,symbol,&action,root)&&source_hir_binding_emitted(ctx,&action,root,before);
}
static bool source_binding_reference(SourceContext *ctx,const SourceName *symbol,SourceValue *cell) {
    SourceValue root={0};
    return source_binding_root(ctx,symbol,&root)&&source_whole_reference(ctx,root,cell);
}
static bool source_binding_read(SourceContext *ctx,const SourceName *symbol,SourceValue *value) {
    if(ctx->bodies[ctx->function].infer_initializer&&symbol->kind==SOURCE_SLOT&&symbol->type==XR_XIR_UNIT)
        return source_fail(ctx,symbol->node,XR_XIR_BAD_TYPE,"initializer depends on a binding whose type is not ready");
    XrXirTypedBindingAction action;
    SourceNode *syntax=ctx->active_expression?ctx->active_expression->syntax:symbol->node;
    SourceValue kept;
    if(symbol->owned&&!source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_LOAN_OWNER,.type=XR_XIR_UNIT,.args={symbol->owner}},&kept))
        return false;
    if(!source_hir_binding_use(ctx,syntax,symbol,XR_XIR_TYPED_BINDING_READ,(SourceValue){0},&action))return false;
    uint32_t before=ctx->bodies[ctx->function].count;bool ok;
    if(action.route==XR_XIR_TYPED_BINDING_UNIT){*value=(SourceValue){.id=UINT32_MAX,.type=action.logical,.place={0}};ok=true;}
    else if(action.history)
        ok=source_recipe_record(ctx,(XrXirInstruction){action.operation,action.logical,{0},{0},action.accessor,{0}},value);
    else if(action.route==XR_XIR_TYPED_BINDING_DIRECT){*value=(SourceValue){.id=action.location,.type=action.logical,.place={0}};ok=true;}
    else {
        SourceValue root={0};ok=source_binding_storage(ctx,symbol,&action,&root)&&
            source_recipe_record(ctx,(XrXirInstruction){action.operation,action.logical,{root.id,0},{0},0,{0}},value);
    }
    return ok&&source_hir_binding_emitted(ctx,&action,value,before);
}
/* A function type inside another type cannot be weakened later. A binding that
 * can change its value keeps such a type as its initializer gives it, and every
 * value that it receives has that type too. */
static bool source_binding_type_fixed(SourceContext *ctx,const SourceName *symbol,XrXirType type) {
    return symbol->mutable&&((symbol->lent&&!symbol->inferred)||!xr_xir_type_is_callable(&ctx->types,type))&&source_root_type(ctx,type);
}
static bool source_binding_fix_value(SourceContext *ctx,const SourceName *symbol,SourceValue value) {
    uint32_t parameters=ctx->functions[ctx->function].parameter_count;
    if(value.id==UINT32_MAX||value.id<parameters||!source_binding_type_fixed(ctx,symbol,value.type))
        return ctx->diagnostic.status==XR_XIR_OK;
    ctx->bodies[ctx->function].recipes[value.id-parameters].root.kind=1;
    return true;
}
static bool source_binding_write_checked(SourceContext *ctx,const SourceName *symbol,
    SourceValue value,const XrXirTypedBindingAction *action) {
    if(!source_binding_fix_value(ctx,symbol,value))return false;
    uint32_t before=ctx->bodies[ctx->function].count;bool ok;
    if(action->route==XR_XIR_TYPED_BINDING_UNIT)ok=true;
    else if(action->history)
        ok=source_recipe_group(ctx,(XrXirInstruction){action->operation,XR_XIR_UNIT,{0},{0},action->accessor,{0}},
            &value,value.type==XR_XIR_UNIT?0u:1u,NULL);
    else {
        SourceValue root={0};ok=source_binding_storage(ctx,symbol,action,&root)&&
            source_recipe_record(ctx,(XrXirInstruction){action->operation,XR_XIR_UNIT,
                {root.id,action->logical==XR_XIR_UNIT?0:value.id},{0},0,{0}},NULL);
    }
    if(!ok||!source_hir_binding_emitted(ctx,action,NULL,before))return false;
    if(action->history)ctx->bodies[ctx->function].typed_projections->recipe=ctx->functions[ctx->function].parameter_count+before;
    return true;
}
static bool source_binding_write(SourceContext *ctx,const SourceName *symbol,SourceValue value) {
    XrXirTypedBindingAction action;
    return source_hir_binding_use(ctx,NULL,symbol,XR_XIR_TYPED_BINDING_WRITE,value,&action)&&
        source_binding_write_checked(ctx,symbol,value,&action);
}
static bool source_binding_write_reason(SourceContext *ctx,SourceNode *node,const SourceName *symbol,SourceValue value,const char *failure) {
    XrXirTypedBodyBinding binding={0};if(!source_hir_binding_receive(ctx,node,symbol,&binding))return false;
    XrXirTypedBindingUseInput input={.types=&ctx->types,.scope=ctx->bodies[ctx->function].typed_scope,.origin=source_hir_origin(ctx,node,symbol->declaration),
        .kind=XR_XIR_TYPED_BINDING_WRITE,
        .value=value.type,.value_id=value.id,.type_failure=failure};
    XrXirTypedBindingAction action;const char *reason=NULL;
    XrXirStatus status=xr_xir_typed_body_binding_use(ctx->typed_body,binding,&input,ctx->request,&action,&reason);
    if(status!=XR_XIR_OK)return source_fail(ctx,node,status,reason?reason:"typed assignment failed");
    return source_binding_write_checked(ctx,symbol,value,&action);
}
static bool source_binding_assign(SourceContext *ctx,SourceNode *node,const SourceName *symbol,SourceValue value) {
    return source_binding_write_reason(ctx,node,symbol,value,"assignment type mismatch");
}
static bool source_type_holds_pointer(const SourceContext *ctx, XrXirType type) {
    for (const XrXirTypeNode *node; (node = xr_xir_type_node(&ctx->types, type)) &&
            (node->kind == XR_XIR_TYPE_NULLABLE || node->kind == XR_XIR_TYPE_CELL);) type = node->element;
    return xr_xir_type_is_pointer(&ctx->types, type);
}
/* Give the module binding SYMBOL its first value, which the binding takes over. */
static bool source_binding_initialize(SourceContext *ctx,SourceName *symbol,SourceValue *initial) {
    uint32_t view_flags = 0;
    XrXirStatus status = xr_xir_compile_view_type_flags(&ctx->compile, &ctx->types, initial->type, &view_flags);
    if (status != XR_XIR_OK)
        return source_fail(ctx, symbol->node, status, "module binding view type flags failed");
    const bool pointer = source_type_holds_pointer(ctx, initial->type);
    if (view_flags || pointer) {
        SourceNode *origin = symbol->node;
        SourceNode *initializer = NULL;
        if (origin) {
            if (source_is(origin, XR_HIR_NODE_BIND) || source_is(origin, XR_HIR_NODE_EVALUATE) ||
                source_is_destructure_binding(origin)) initializer = source_only(ctx, origin);
        }
        /* Find a positioned operand through postfix syntax. */
        while (initializer) {
            SourceNode *operand = source_is_call(ctx, initializer) ? source_call_expr_form(ctx, initializer).callee :
                source_is(initializer, XR_HIR_NODE_SLICE) || source_is_member(ctx, initializer) ?
                source_only(ctx, initializer) : NULL;
            if (!operand) break;
            initializer = operand;
        }
        if (!initializer || source_span(ctx, initializer).line <= 0 || source_span(ctx, initializer).column <= 0)
            initializer = origin;
        const XrXirTypeNode *shape = xr_xir_type_node(&ctx->types, initial->type);
        const char *message = pointer ?
            "E0383: cannot store a pointer in a module-level binding, because nothing keeps its data alive" :
            shape && shape->kind == XR_XIR_TYPE_SLICE ?
            "E0383: cannot store Slice view in module-level binding" :
            "E0383: cannot store a borrowed view in a module-level binding";
        return source_fail(ctx, initializer, XR_XIR_BAD_TYPE, message);
    }
    symbol->type=initial->type;XrXirTypedBodyBinding binding={0};if(!source_hir_binding_register(ctx,symbol,&binding))return false;
    XrXirTypedBindingAction action;
    if(!source_hir_binding_use(ctx,symbol->node,symbol,XR_XIR_TYPED_BINDING_INITIALIZE,*initial,&action))return false;
    ctx->slots[symbol->index].type=action.physical;
    if(!source_hir_binding_emitted(ctx,&action,initial,ctx->bodies[ctx->function].count))return false;
    if(!symbol->hidden && symbol->node && source_is_exported(ctx, symbol->node) &&
        !ctx->slot_fact_present[symbol->index]) {
        size_t length=source_text_size(ctx,symbol->name);
        if(ctx->diagnostic.status!=XR_XIR_OK || length>UINT32_MAX ||
            !source_slot_fact(ctx,symbol->index,symbol->name,(uint32_t)length,1))return false;
    }
    if(action.logical==XR_XIR_UNIT)symbol->kind=SOURCE_UNIT_SLOT;
    source_query_binding_type(ctx,symbol);
    if(!source_hir_binding_use(ctx,symbol->node,symbol,XR_XIR_TYPED_BINDING_PUBLISH,*initial,&action)||
        !source_binding_fix_value(ctx,symbol,*initial))return false;
    SourceValue root={0};uint32_t before=ctx->bodies[ctx->function].count;
    return source_binding_storage(ctx,symbol,&action,&root)&&
        source_recipe_record(ctx,(XrXirInstruction){action.operation,XR_XIR_UNIT,
            {root.id,action.logical==XR_XIR_UNIT?0:initial->id},{0},0,{0}},NULL)&&
        source_hir_binding_emitted(ctx,&action,NULL,before);
}
