/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_binding_cell.inc.c - Stable mutable binding storage
 *
 * KEY CONCEPT:
 *   Source names expose logical values while mutable bindings own one Cell.
 */
/* The declaration owner chooses the route and both logical/physical types.
 * This bridge supplies only the actual stored location and operand values. */
static bool source_binding_storage(SourceContext *ctx,const SourceName *symbol,
    const XrXirTypedBindingAction *action,SourceValue *cell) {
    if(symbol->index!=action->location)return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"typed binding storage differs from its declaration instance");
    if(action->route==XR_XIR_TYPED_BINDING_LOCAL_CELL) {
        *cell=(SourceValue){.id=action->location,.type=action->physical,.place={0}};return true;
    }
    if(action->route!=XR_XIR_TYPED_BINDING_SLOT_CELL)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"typed binding action has no Cell route");
    if(action->location>=ctx->slot_count||ctx->slots[action->location].type!=action->physical)
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"module Cell element differs from its logical binding");
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_SLOT_LOAD,action->physical,
        {0},{0},action->location,{0}},cell);
}
static bool source_binding_cell(SourceContext *ctx,const SourceName *symbol,SourceValue *cell) {
    XrXirTypedBindingAction action;
    if(!source_hir_binding_use(ctx,NULL,symbol,XR_XIR_TYPED_BINDING_CELL,(SourceValue){0},&action))return false;
    uint32_t before=ctx->bodies[ctx->function].count;
    return source_binding_storage(ctx,symbol,&action,cell)&&source_hir_binding_emitted(ctx,&action,cell,before);
}
static bool source_binding_read(SourceContext *ctx,const SourceName *symbol,SourceValue *value) {
    if(ctx->bodies[ctx->function].infer_initializer&&symbol->kind==SOURCE_SLOT&&symbol->type==XR_XIR_UNIT)
        return source_fail(ctx,symbol->node,XR_XIR_BAD_TYPE,"initializer depends on a binding whose type is not ready");
    XrXirTypedBindingAction action;
    SourceNode *syntax=ctx->active_expression?ctx->active_expression->syntax:symbol->node;
    if(!source_hir_binding_use(ctx,syntax,symbol,XR_XIR_TYPED_BINDING_READ,(SourceValue){0},&action))return false;
    uint32_t before=ctx->bodies[ctx->function].count;bool ok;
    if(action.route==XR_XIR_TYPED_BINDING_UNIT){*value=(SourceValue){.id=UINT32_MAX,.type=action.logical,.place={0}};ok=true;}
    else if(action.history)
        ok=source_recipe_record(ctx,(XrXirInstruction){action.operation,action.logical,{0},{0},action.accessor,{0}},value);
    else if(action.route==XR_XIR_TYPED_BINDING_LOCAL_CELL||action.route==XR_XIR_TYPED_BINDING_SLOT_CELL) {
        SourceValue cell={0};ok=source_binding_storage(ctx,symbol,&action,&cell)&&
            source_recipe_record(ctx,(XrXirInstruction){action.operation,action.logical,{cell.id,0},{0},0,{0}},value);
    } else if(action.route==XR_XIR_TYPED_BINDING_DIRECT){*value=(SourceValue){.id=action.location,.type=action.logical,.place={0}};ok=true;}
    else ok=source_recipe_record(ctx,(XrXirInstruction){action.operation,action.logical,{0},{0},action.location,{0}},value);
    return ok&&source_hir_binding_emitted(ctx,&action,value,before);
}
static bool source_binding_write_checked(SourceContext *ctx,const SourceName *symbol,
    SourceValue value,const XrXirTypedBindingAction *action) {
    uint32_t before=ctx->bodies[ctx->function].count;bool ok;
    if(action->route==XR_XIR_TYPED_BINDING_UNIT)ok=true;
    else if(action->history)
        ok=source_recipe_group(ctx,(XrXirInstruction){action->operation,XR_XIR_UNIT,{0},{0},action->accessor,{0}},
            &value,value.type==XR_XIR_UNIT?0u:1u,NULL);
    else {
        SourceValue cell={0};ok=source_binding_storage(ctx,symbol,action,&cell)&&
            source_recipe_record(ctx,(XrXirInstruction){action->operation,XR_XIR_UNIT,
                {cell.id,action->logical==XR_XIR_UNIT?0:value.id},{0},0,{0}},NULL);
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
    XrXirTypedBodyBinding binding={0};if(!source_hir_binding_receive(ctx,symbol,&binding))return false;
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
static bool source_binding_prepare(SourceContext *ctx,SourceName *symbol,SourceValue *initial) {
    uint32_t view_flags = 0;
    XrXirStatus status = xr_xir_compile_view_type_flags(&ctx->compile, &ctx->types, initial->type, &view_flags);
    if (status != XR_XIR_OK)
        return source_fail(ctx, symbol->node, status, "module binding view type flags failed");
    if (view_flags) {
        SourceNode *origin = symbol->node;
        SourceNode *initializer = NULL;
        if (origin) {
            switch (source_form(ctx, origin)) {
                case AST_VAR_DECL: case AST_CONST_DECL:
                    initializer = source_var_decl_form(ctx, origin).initializer;
                    break;
                case AST_DESTRUCTURE_DECL:
                    initializer = source_destructure_decl_form(ctx, origin).initializer;
                    break;
                case AST_EXPR_STMT:
                    initializer = source_expr_stmt_form(ctx, origin);
                    break;
                default:
                    break;
            }
        }
        /* Find a positioned operand through grouping and postfix syntax. */
        while (initializer) {
            SourceNode *operand = NULL;
            switch (source_form(ctx, initializer)) {
                case AST_GROUPING: operand = source_grouping_form(ctx, initializer); break;
                case AST_SLICE_EXPR: operand = source_slice_expr_form(ctx, initializer).source; break;
                case AST_CALL_EXPR: operand = source_call_expr_form(ctx, initializer).callee; break;
                case AST_MEMBER_ACCESS: operand = source_member_access_form(ctx, initializer).object; break;
                default: break;
            }
            if (!operand) break;
            initializer = operand;
        }
        if (!initializer || source_span(ctx, initializer).line <= 0 || source_span(ctx, initializer).column <= 0)
            initializer = origin;
        const XrXirTypeNode *shape = xr_xir_type_node(&ctx->types, initial->type);
        const char *message = shape && shape->kind == XR_XIR_TYPE_SLICE ?
            "E0383: cannot store Slice view in module-level binding" :
            "E0383: cannot store a borrowed view in a module-level binding";
        return source_fail(ctx, initializer, XR_XIR_BAD_TYPE, message);
    }
    symbol->type=initial->type;XrXirTypedBodyBinding binding={0};if(!source_hir_binding_register(ctx,symbol,&binding))return false;
    XrXirTypedBindingAction action;
    if(!source_hir_binding_use(ctx,symbol->node,symbol,XR_XIR_TYPED_BINDING_INITIALIZE,*initial,&action))return false;
    uint32_t before=ctx->bodies[ctx->function].count;
    if(action.operation!=XR_XIR_INVALID&&
        !source_recipe_record(ctx,(XrXirInstruction){action.operation,action.physical,
            {action.logical==XR_XIR_UNIT?0:initial->id,0},{0},0,{0}},initial))return false;
    ctx->slots[symbol->index].type=initial->type;
    if(!symbol->hidden && symbol->node && source_is_exported(ctx, symbol->node) &&
        !ctx->slot_fact_present[symbol->index]) {
        size_t length=source_text_size(ctx,symbol->name);
        if(ctx->diagnostic.status!=XR_XIR_OK || length>UINT32_MAX ||
            !source_slot_fact(ctx,symbol->index,symbol->name,(uint32_t)length,1))return false;
    }
    if(action.logical==XR_XIR_UNIT)symbol->kind=SOURCE_UNIT_SLOT;
    source_query_binding_type(ctx,symbol);
    return source_hir_binding_emitted(ctx,&action,initial,before);
}
