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
    uint32_t producer=body->count,source=value.id;
    /* The cleanups go between the two blocks. They cannot replace the error,
     * so the handler receives the value that was thrown. */
    if (!source_leave(ctx,body->block_count,handler->frontier)) return false;
    body->recipes[producer].error=value.id+1;
    if (body->recipes[producer].leave) {
        uint32_t frontier=body->frontier;body->frontier=handler->frontier;
        bool ok=begin_block(ctx);body->frontier=frontier;if(!ok)return false;
        if(!source_recipe_append(ctx,(XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT},NULL))return false;
    }
    *edge=(SourceErrorEdge){handler->edges,body->current_block.identity,body->count-1,value,UINT32_MAX,source,producer};
    handler->edges=edge;++handler->count;return true;
}
/* Ends the block for an error that no clause of this function takes. A cleanup
 * lets no error out, so there the block cannot run. It must not end the
 * function, because the exit that runs the cleanup continues behind it. */
static bool source_error_leaves(SourceContext *ctx, SourceValue error) {
    XrXirInstruction end = {.op=XR_XIR_THROW,.type=XR_XIR_UNIT,.args={error.id}};
    if (ctx->bodies[ctx->function].cleanup_depth)
        end = (XrXirInstruction){.op=XR_XIR_MATCH_FAIL,.type=XR_XIR_UNIT};
    return source_recipe_append(ctx, end, NULL);
}
static bool source_call_recipe_append(SourceContext *ctx,XrXirInstruction op,SourceValue *result) {
    if (!source_recipe_append(ctx,op,result)) return false;
    if (xr_xir_op_can_overflow(op.op) && op.immediate!=XR_XIR_WRITTEN_NONE && ctx->active_expression) {
        XrXirSourceDebugPoint *point=&ctx->bodies[ctx->function].recipes[ctx->bodies[ctx->function].count-1].debug;
        const SourceNode *written=ctx->active_expression->syntax;
        if (written && source_span(ctx, written).line>0 && source_span(ctx, written).column>0) {
            /* A default value belongs to no statement. */
            if (!point->statement) point->range.module=ctx->module;
            point->call_line=source_span(ctx, written).line;
            point->call_column=source_span(ctx, written).column;
        }
        return true;
    }
    if ((op.op!=XR_XIR_CALL && op.op!=XR_XIR_INVOKE && op.op!=XR_XIR_CALL_INDIRECT &&
         op.op!=XR_XIR_INVOKE_INDIRECT) || !ctx->active_expression) return true;
    SourceFunction *body=&ctx->bodies[ctx->function];
    XrXirSourceDebugPoint *debug=&body->recipes[body->count-1].debug;
    const SourceNode *call=ctx->active_expression->syntax;
    if (debug->statement && call && source_form(ctx, call)==AST_CALL_EXPR) {
        const SourceNode *callee=source_call_expr_form(ctx, call).callee;
        if (callee && source_span(ctx, callee).line>0 && source_span(ctx, callee).column>0) {
            debug->call_line=source_span(ctx, callee).line;
            debug->call_column=source_span(ctx, callee).column;
        }
    }
    return true;
}

static bool source_recipe_record(SourceContext *ctx, XrXirInstruction op, SourceValue *result) {
    bool propagates,has_error_channel;
    if (!source_local_call(ctx,&op,&propagates,&has_error_channel)) return false;
    SourceFunction *body = &ctx->bodies[ctx->function];
    if(op.op==XR_XIR_RETURN) {
        XrXirTypedBodyOrigin origin=source_hir_origin(ctx,NULL,0);
        if(ctx->debug_function==ctx->function) {
            XrXirSourceRange range=ctx->debug_point.range;origin.node=ctx->debug_point.statement?ctx->debug_point.statement-1:0;
            origin.line=range.line;origin.column=range.column;origin.end_line=range.end_line;origin.end_column=range.end_column;
        }
        XrXirTypedBodyUse use={0};XrXirTypedBodyAction action;
        XrXirStatus status=xr_xir_typed_body_return(ctx->typed_body,origin,op.args[0],ctx->request,&use,&action);
        if(status!=XR_XIR_OK)return source_fail(ctx,NULL,status,"return emission has no actual declaration owner");
        op.op=action.operation;op.type=action.target;if(action.source==XR_XIR_UNIT)op.args[0]=0;
        uint32_t before=body->count;
        return source_recipe_append(ctx,op,result)&&
            source_hir_binding_emitted(ctx,&(XrXirTypedBindingAction){.use=use},NULL,before);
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
