/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_invoke.inc.c - Function-local explicit error continuations
 */
static bool source_handler_site(SourceContext *ctx,uint32_t instruction,uint32_t error) {
    SourceFunction *body=&ctx->bodies[ctx->function];
    if (!body->error_context || body->error_context->asserted) return true;
    if (!body->error_context->route || instruction>=body->count || body->route_count==UINT32_MAX)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"source handler site has no route");
    SourceRouteRecipe *site=source_alloc(ctx,1,sizeof(*site));if (!site) return false;
    *site=(SourceRouteRecipe){body->route_recipes,body->error_context->route,instruction,body->count-1,error,body->error_context->edges};
    body->route_recipes=site;++body->route_count;return true;
}
static bool source_error_edge(SourceContext *ctx, SourceValue value) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (!body->block_count && !begin_block(ctx)) return false;
    SourceErrorContext *handler = body->error_context;
    if (handler && handler->asserted) {
        if (!source_recipe_append(ctx,(XrXirInstruction){XR_XIR_PANIC_ERROR,XR_XIR_UNIT,{value.id},{0},0,{0}},NULL))
            return false;
        body->recipes[body->count-1].debug.range=handler->assertion;
        return true;
    }
    SourceErrorEdge *edge = source_alloc(ctx,1,sizeof(*edge));
    if (!edge || !handler || handler->count >= UINT32_MAX/2)
        return source_fail(ctx,NULL,XR_XIR_BUDGET,"error continuation budget exhausted");
    bool leaving = body->frontier != handler->frontier;
    bool crosses_scope = false;
    for (SourceTaskScope *scope=ctx->task_scope; scope; scope=scope->parent) {
        if (!source_request_poll(ctx,NULL)) return false;
        if (scope->function==ctx->function && scope->frontier>handler->frontier &&
            scope->frontier<=body->frontier) {
            crosses_scope=true;
            break;
        }
    }
    uint32_t producer=body->count;
    if(!source_recipe_append(ctx,(XrXirInstruction){leaving ? XR_XIR_CLEANUP_ERROR : XR_XIR_JUMP,
        XR_XIR_UNIT,{leaving ? value.id : 0},{0},leaving ? handler->frontier : 0,{0}},NULL))return false;
    uint32_t source=value.id;
    if (crosses_scope) {
        body->recipes[producer].instruction.targets[0]=body->block_count;
        uint32_t frontier=body->frontier;body->frontier=handler->frontier;
        bool ok=begin_block(ctx);body->frontier=frontier;if(!ok)return false;
        if(!source_recipe_append(ctx,(XrXirInstruction){XR_XIR_INVOKE_ERROR,
            XR_XIR_ERROR,{0},{0},producer,{0}},&value))return false;
        if(!source_recipe_append(ctx,(XrXirInstruction){XR_XIR_JUMP,XR_XIR_UNIT,{0},{0},0,{0}},NULL))return false;
    }
    *edge=(SourceErrorEdge){handler->edges,body->current_block.identity,body->count-1,value,UINT32_MAX,source,producer};
    handler->edges=edge;++handler->count;return true;
}
static bool source_call_recipe_append(SourceContext *ctx,XrXirInstruction op,SourceValue *result) {
    if (!source_recipe_append(ctx,op,result)) return false;
    if (xr_xir_op_can_overflow(op.op) && op.immediate!=XR_XIR_WRITTEN_NONE && ctx->active_expression) {
        XrXirSourceDebugPoint *point=&ctx->bodies[ctx->function].recipes[ctx->bodies[ctx->function].count-1].debug;
        const AstNode *written=ctx->active_expression->syntax;
        if (written && written->line>0 && written->column>0) {
            /* A default value belongs to no statement. */
            if (!point->statement) point->range.module=ctx->module;
            point->call_line=written->line;
            point->call_column=written->column;
        }
        return true;
    }
    if ((op.op!=XR_XIR_CALL && op.op!=XR_XIR_INVOKE && op.op!=XR_XIR_CALL_INDIRECT &&
         op.op!=XR_XIR_INVOKE_INDIRECT) || !ctx->active_expression) return true;
    SourceFunction *body=&ctx->bodies[ctx->function];
    XrXirSourceDebugPoint *debug=&body->recipes[body->count-1].debug;
    const AstNode *call=ctx->active_expression->syntax;
    if (debug->statement && call && call->type==AST_CALL_EXPR) {
        const AstNode *callee=call->as.call_expr.callee;
        if (callee && callee->line>0 && callee->column>0) {
            debug->call_line=callee->line;
            debug->call_column=callee->column;
        }
    }
    return true;
}

static bool source_recipe_record(SourceContext *ctx, XrXirInstruction op, SourceValue *result) {
    bool propagates,has_error_channel;
    if (!source_local_call(ctx,&op,&propagates,&has_error_channel)) return false;
    SourceFunction *body = &ctx->bodies[ctx->function];
    if(op.op==XR_XIR_RETURN) {
        XrHirBodyOrigin origin=source_hir_origin(ctx,NULL,0);
        if(ctx->debug_function==ctx->function) {
            XrXirSourceRange range=ctx->debug_point.range;origin.node=ctx->debug_point.statement?ctx->debug_point.statement-1:0;
            origin.line=range.line;origin.column=range.column;origin.end_line=range.end_line;origin.end_column=range.end_column;
        }
        XrHirBodyUse use={0};XrHirBodyAction action;
        XrXirStatus status=xr_hir_body_return(ctx->typed_body,origin,op.args[0],ctx->request,&use,&action);
        if(status!=XR_XIR_OK)return source_fail(ctx,NULL,status,"return emission has no actual declaration owner");
        op.op=action.operation;op.type=action.target;if(action.source==XR_XIR_UNIT)op.args[0]=0;
        uint32_t before=body->count;
        return source_recipe_append(ctx,op,result)&&
            source_hir_binding_emitted(ctx,&(XrHirBindingAction){.use=use},NULL,before);
    }
    bool json_parse = op.op == XR_XIR_INVOKE_JSON_PARSE;
    if (json_parse) {
        if (ctx->function != ctx->json_parse.caller || !ctx->active_expression ||
            ctx->active_expression->syntax != ctx->json_parse_call || body->error_context ||
            body->local_handler || !source_local_error(ctx, ctx->json_parse_call,
                ctx->functions[ctx->function].error_type)) return false;
        propagates = true;
        has_error_channel = true;
    }
    /* A business-error handler does not turn a Never call into an invoke.
     * Such calls keep their ordinary panic behavior. */
    if (!has_error_channel || (!body->error_context && !propagates) || (!json_parse && op.op != XR_XIR_CALL &&
        op.op != XR_XIR_CALL_INDIRECT && op.op != XR_XIR_CALL_DEFAULT))
        return source_call_recipe_append(ctx,op,result);
    if (!body->block_count && !begin_block(ctx)) return false;
    uint32_t origin = body->count, error = body->block_count;
    if (error == UINT32_MAX) return source_fail(ctx,NULL,XR_XIR_BUDGET,"invoke block identity exhausted");
    if (op.op == XR_XIR_CALL_DEFAULT) {
        op.args[0] = op.targets[0]; op.args[1] = op.targets[1];
        op.op = XR_XIR_INVOKE_DEFAULT;
    } else if (!json_parse) op.op = op.op == XR_XIR_CALL ? XR_XIR_INVOKE : XR_XIR_INVOKE_INDIRECT;
    op.targets[0] = error+1; op.targets[1] = error;
    if (!source_call_recipe_append(ctx,op,NULL) || !begin_block(ctx)) return false;
    SourceValue caught;
    if (!source_recipe_append(ctx,(XrXirInstruction){XR_XIR_INVOKE_ERROR,XR_XIR_ERROR,{0},{0},origin,{0}},&caught))
        return false;
    if (propagates) {
        if (!source_recipe_append(ctx,(XrXirInstruction){XR_XIR_THROW,XR_XIR_UNIT,{caught.id},{0},0,{0}},NULL))
            return false;
    } else if (!source_error_edge(ctx,caught) || !source_handler_site(ctx,origin,caught.id)) {
        return false;
    }
    body->recipes[origin].instruction.targets[0]=body->block_count;
    if(!begin_block(ctx))return false;
    if (op.type == XR_XIR_UNIT) {
        if (result) *result = (SourceValue){.id=0,.type=XR_XIR_UNIT,.place={0}};
        return true;
    }
    return source_recipe_append(ctx,(XrXirInstruction){XR_XIR_INVOKE_RESULT,op.type,{0},{0},origin,{0}},result);
}
