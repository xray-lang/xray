/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_task_scope.inc.c - Task groups of lexical scopes and their joins
 *
 * KEY CONCEPT:
 *   Every way out of a scope joins its members. The body's end, an exit and an
 *   error each have their own join, and a cancelled wait enters one more. A
 *   cancellation ends none of these joins, so it enters nothing where the body
 *   has no wait of its own.
 */
typedef struct SourceScopeScan {SourceContext *ctx;uint32_t count,depth;} SourceScopeScan;
static bool source_scope_member(SourceNode *node,void *pointer) {
    SourceScopeScan *scan=pointer;
    if(!node||!source_request_poll(scan->ctx,node))return node==NULL;
    if(source_form(scan->ctx, node)==AST_FUNCTION_DECL||source_form(scan->ctx, node)==AST_FUNCTION_EXPR||source_form(scan->ctx, node)==AST_METHOD_DECL||source_form(scan->ctx, node)==AST_SCOPE_BLOCK)return true;
    if(source_form(scan->ctx, node)==AST_GO_EXPR) {
        if(scan->count==UINT32_MAX)return source_fail(scan->ctx,node,XR_XIR_OVERFLOW,"scope member count overflow");
        ++scan->count;
    }
    if(scan->depth==128)return source_fail(scan->ctx,node,XR_XIR_BUDGET,"scope syntax depth exhausted");
    ++scan->depth;bool ok=source_each_child(scan->ctx, node,source_scope_member,scan);--scan->depth;return ok;
}
/* A scope that ends by an error or a cancellation abandons its children. The
 * reason it ends for is already decided, so a child's own error is dropped. */
static bool source_scope_cleanup(SourceContext *ctx,SourceNode *node,SourceValue group) {
    SourceCleanupBody saved;
    if(!source_cleanup_begin(ctx,node,&saved))return false;
    uint32_t origin=ctx->bodies[ctx->function].count,error=ctx->bodies[ctx->function].block_count;
    if(!source_recipe_append(ctx,(XrXirInstruction){XR_XIR_SCOPE_JOIN,XR_XIR_UNIT,{group.id},{error+1,error},1,{0}},NULL)||
        !begin_block(ctx)||
        !source_recipe_append(ctx,(XrXirInstruction){XR_XIR_INVOKE_ERROR,XR_XIR_ERROR,{0},{0},origin,{0}},NULL)||
        !source_recipe_append(ctx,(XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT,.targets={error+2}},NULL)||
        /* The join owns its normal successor, so both ends meet behind it. */
        !begin_block(ctx)||
        !source_recipe_append(ctx,(XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT,.targets={error+2}},NULL)||
        !begin_block(ctx))return false;
    return source_cleanup_end(ctx,&saved);
}
typedef enum SourceScopeJoin {
    SOURCE_SCOPE_COMPLETE, /* The body has ended, and its members run to their end. */
    SOURCE_SCOPE_ABANDON, /* An exit leaves the scope and cancels its members. */
    SOURCE_SCOPE_UNWIND /* A wait in the scope was cancelled. */
} SourceScopeJoin;
/* The join of a new block. It leaves the block behind a join without an error
 * open. A join that completes has drained the group, whichever way it ends. */
static bool source_scope_join(SourceContext *ctx,SourceNode *node,const SourceTaskScope *scope,SourceScopeJoin kind) {
    SourceFunction *body=ctx->bodies+ctx->function;
    body->frontier=scope->outer;
    if(!begin_block(ctx))return false;
    uint32_t error=body->block_count,origin=body->count;
    if(error==UINT32_MAX)return source_fail(ctx,node,XR_XIR_OVERFLOW,"scope continuation overflow");
    SourceErrorContext *saved=body->error_context;body->error_context=scope->error_context;
    SourceValue caught={0};
    bool ok=source_recipe_append(ctx,(XrXirInstruction){XR_XIR_SCOPE_JOIN,XR_XIR_UNIT,
        {scope->group.id},{error+1,error},kind,{0}},NULL)&&begin_block(ctx);
    ok=ok&&source_recipe_append(ctx,(XrXirInstruction){XR_XIR_INVOKE_ERROR,XR_XIR_ERROR,{0},{0},origin,{0}},&caught);
    if(ok)ok=body->error_context?(source_error_edge(ctx,caught)&&source_handler_site(ctx,origin,caught.id)):
        source_recipe_append(ctx,(XrXirInstruction){XR_XIR_THROW,XR_XIR_UNIT,{caught.id},{0},0,{0}},NULL);
    if(ok)body->recipes[origin].instruction.targets[0]=body->block_count;
    ok=ok&&begin_block(ctx);
    body->error_context=saved;return ok;
}
static bool source_task_scope_transfer(SourceContext *ctx,SourceNode *node,uint32_t frontier) {
    for(SourceTaskScope *scope=ctx->task_scope;scope;scope=scope->parent) {
        if(!source_request_poll(ctx,node))return false;
        /* User cleanups above this exact group frontier precede its drain. */
        if(scope->function==ctx->function&&scope->frontier>frontier&&
            (!source_leave(ctx,ctx->bodies[ctx->function].block_count,scope->frontier)||
            !source_scope_join(ctx,node,scope,SOURCE_SCOPE_ABANDON)))return false;
    }
    return true;
}
/* Whether a cancelled wait can enter the scope. The end of a block runs every
 * cleanup registered in it, so a wait in one of those counts as well. A timed
 * test can stop in any block. */
static bool source_scope_waits(const SourceContext *ctx,const SourceFunction *body,const SourceCleanup *scope) {
    if(ctx->identities[ctx->function].test_timeout_milliseconds)return true;
    for(uint32_t i=scope->first+scope->count;i<body->count;++i)
        if(xr_xir_instruction_may_cancel(&body->recipes[i].instruction))return true;
    return false;
}
/* The join that a cancelled wait of the scope enters. A member that failed is
 * the reason for the cancellation, and then its error leaves the scope like any
 * other member error. Without one the task itself was cancelled: the expansion
 * leads the last block to the cleanup around the scope. */
static bool source_scope_unwind(SourceContext *ctx,SourceNode *node,const SourceTaskScope *scope) {
    SourceFunction *body=ctx->bodies+ctx->function;
    SourceCleanup *cleanup=source_cleanup_at(body,scope->frontier);
    if(!cleanup)return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"scope has no cleanup");
    if(!source_scope_waits(ctx,body,cleanup))return true;
    cleanup->unwind_join=body->block_count;
    if(!source_scope_join(ctx,node,scope,SOURCE_SCOPE_UNWIND))return false;
    cleanup->unwind_jump=body->count;
    body->blocks[cleanup->unwind_join].unwinding=body->blocks[body->block_count-1].unwinding=true;
    return source_recipe_append(ctx,(XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT},NULL);
}
static bool source_task_scope(SourceContext *ctx,SourceNode *node) {
    SourceScopeBlockForm scope = source_scope_block_form(ctx, node);SourceFunction *body=ctx->bodies+ctx->function;
    if(!scope.body||source_form(ctx, scope.body)!=AST_BLOCK||body->cleanup_depth||
        (scope.scope_mode!=XR_SOURCE_SCOPE_NORMAL&&scope.scope_mode!=XR_SOURCE_SCOPE_ISOLATED))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"scope requires a real lexical block and supported mode");
    SourceScopeScan scan={ctx,0,0};if(!source_scope_member(scope.body,&scan))return false;
    if(!scan.count)return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"scope has no direct go member; use an ordinary block");
    uint32_t frontier=body->frontier;
    SourceTaskScope group={.parent=ctx->task_scope,.function=ctx->function,.handler=body->local_handler,
        .body_error=XR_XIR_NEVER,.child_error=XR_XIR_NEVER,.mode=scope.scope_mode,.error_context=body->error_context};
    if(!source_task_type(ctx,node,XR_XIR_UNIT,XR_XIR_NEVER,&group.group.type))return false;
    group.begin=body->count;
    if(!source_recipe_append(ctx,(XrXirInstruction){XR_XIR_SCOPE_BEGIN,group.group.type,{0},{0},scope.scope_mode,{0}},&group.group))return false;
    group.outer=frontier;
    if(!source_scope_cleanup(ctx,node,group.group))return false;
    group.frontier=body->frontier;
    ctx->task_scope=&group;bool ok=statement(ctx,scope.body,false);ctx->task_scope=group.parent;
    if(ok&&group.body_error!=XR_XIR_NEVER)
        ok=source_local_accept(ctx,node,group.body_error,group.handler,false);
    if(ok&&group.child_error!=XR_XIR_NEVER) {
        ok=source_local_accept(ctx,node,group.child_error,group.handler,false)&&
            source_task_type(ctx,node,XR_XIR_UNIT,group.child_error,&group.group.type);
        if(ok) {
            if(body->region_sealed||group.begin>=body->count||
                body->recipes[group.begin].instruction.op!=XR_XIR_SCOPE_BEGIN||
                body->recipes[group.begin].value!=group.group.id)
                return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"scope error bound has no unsealed owning producer");
            /* This private token cannot escape. Its complete error bound is
             * finalized before the owning recipe region can be sealed. */
            body->recipes[group.begin].instruction.type=group.group.type;
            body->recipes[group.begin].root.declared=group.group.type;
        }
    }
    if(ok) {
        /* Joining can itself deliver a child error. Keep the group visible
         * until its error edge has crossed the group's cleanup frontier. */
        bool returned=ctx->returned;
        uint32_t end=body->count;
        ctx->task_scope=&group;
        ok=(returned||source_leave(ctx,body->block_count,group.frontier))&&source_scope_unwind(ctx,node,&group);
        if(ok&&!returned) {
            body->recipes[end].instruction.targets[0]=body->block_count;
            ok=source_scope_join(ctx,node,&group,SOURCE_SCOPE_COMPLETE);
        } else ctx->returned=returned;
        ctx->task_scope=group.parent;
    }
    body->frontier=frontier;
    return ok;
}
