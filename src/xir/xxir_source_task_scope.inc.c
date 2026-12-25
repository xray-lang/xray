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
 *   error each have their own join, and a cancelled wait enters one more. The
 *   join at the body's end is itself such a wait. A cancellation ends none of
 *   the others.
 */
typedef struct SourceScopeScan {SourceContext *ctx;uint32_t count,depth;} SourceScopeScan;
static bool source_scope_member(SourceNode *node,void *pointer) {
    SourceScopeScan *scan=pointer;
    if(!node||!source_request_poll(scan->ctx,node))return node==NULL;
    if(source_item(scan->ctx, node) == XR_HIR_DEF_FUNCTION||source_is(node, XR_HIR_NODE_CLOSURE)||source_is_method(scan->ctx, node)||source_is(node, XR_HIR_NODE_TASK_SCOPE))return true;
    if(source_is(node, XR_HIR_NODE_GO)) {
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
    /* A cancellation leaves a wait at the end of the body the way it leaves the
     * others in the scope. */
    body->frontier=kind==SOURCE_SCOPE_COMPLETE?scope->frontier:scope->outer;
    if(!begin_block(ctx))return false;
    body->frontier=scope->outer;
    uint32_t error=body->block_count,origin=body->count;
    if(error==UINT32_MAX)return source_fail(ctx,node,XR_XIR_OVERFLOW,"scope continuation overflow");
    SourceErrorContext *saved=body->error_context;body->error_context=scope->error_context;
    SourceValue caught={0};
    bool ok=source_recipe_append(ctx,(XrXirInstruction){XR_XIR_SCOPE_JOIN,XR_XIR_UNIT,
        {scope->group.id},{error+1,error},kind,{0}},NULL)&&begin_block(ctx);
    ok=ok&&source_recipe_append(ctx,(XrXirInstruction){XR_XIR_INVOKE_ERROR,XR_XIR_ERROR,{0},{0},origin,{0}},&caught);
    if(ok)ok=body->error_context?(source_error_edge(ctx,caught)&&source_handler_site(ctx,origin,caught.id)):
        source_error_leaves(ctx,caught);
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
/* The join that a cancelled wait of the scope enters. The wait at the end of
 * the body is one, so it is there whenever the body can reach that end. A
 * member that failed before is the reason the scope ends, and its error leaves
 * the scope like any other member error. Without one the cancellation goes on:
 * the expansion leads the last block to the cleanup around the scope. */
static bool source_scope_unwind(SourceContext *ctx,SourceNode *node,const SourceTaskScope *scope,bool completes) {
    SourceFunction *body=ctx->bodies+ctx->function;
    SourceCleanup *cleanup=source_cleanup_at(body,scope->frontier);
    if(!cleanup)return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"scope has no cleanup");
    if(!completes&&!source_scope_waits(ctx,body,cleanup))return true;
    cleanup->unwind_join=body->block_count;
    if(!source_scope_join(ctx,node,scope,SOURCE_SCOPE_UNWIND))return false;
    cleanup->unwind_jump=body->count;
    body->blocks[cleanup->unwind_join].unwinding=body->blocks[body->block_count-1].unwinding=true;
    return source_recipe_append(ctx,(XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT},NULL);
}
/* What a scope passes on for members that throw ERROR. An isolated one lists
 * the error of every member that failed. */
static bool source_scope_error(SourceContext *ctx,SourceNode *node,const SourceTaskScope *scope,XrXirType *error) {
    if(scope->mode!=XR_SOURCE_SCOPE_ISOLATED)return true;
    const SourceName *failures=source_prelude_name(ctx,XIR_TASK_FAILURES_NAME);
    if(!failures||failures->kind!=SOURCE_NOMINAL)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"an isolated scope needs the TaskFailures of the library");
    XrXirType *argument=source_alloc(ctx,1,sizeof(*argument));if(!argument)return false;
    *argument=*error;
    return source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_NOMINAL,
        .nominal={failures->index,argument,1,NULL,0}},error);
}
static bool source_task_scope(SourceContext *ctx,SourceNode *node) {
    SourceScopeBlockForm scope = source_scope_block_form(ctx, node);SourceFunction *body=ctx->bodies+ctx->function;
    if(!scope.body||!source_is_block(scope.body)||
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
        ok=source_scope_error(ctx,node,&group,&group.child_error)&&
            source_local_accept(ctx,node,group.child_error,group.handler,false)&&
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
        ok=(returned||source_leave(ctx,body->block_count,group.frontier))&&source_scope_unwind(ctx,node,&group,!returned);
        if(ok&&!returned) {
            body->recipes[end].instruction.targets[0]=body->block_count;
            ok=source_scope_join(ctx,node,&group,SOURCE_SCOPE_COMPLETE);
        } else ctx->returned=returned;
        ctx->task_scope=group.parent;
    }
    body->frontier=frontier;
    return ok;
}
