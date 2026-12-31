/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_task_binding_verify.inc.c - Each exit restores what its task lent it
 *
 * KEY CONCEPT:
 *   A function returns the binding chain and the cancellation mask of its task
 *   as it received them. The number of open bindings and the innermost entered
 *   cleanup copy are therefore constants of each block, and absent at every
 *   end. A block also either runs or unwinds for a cancelled wait. A cleanup
 *   that the unwinding enters runs until its exit; the join of a task scope
 *   can end the unwinding for good. A wait cannot end the function where
 *   something is still open, so there its block has an unwind tree. A block
 *   without a wait that a cancellation can end has none, except in a test with
 *   a deadline. That one can stop where a jump ends a block that runs, and what
 *   was open when the block began is open there. A tree covers each such block
 *   that begins with something open.
 */
typedef struct TaskExitState {
    uint32_t bindings,cleanup; /* CLEANUP is one plus an instruction, or zero. */
    uint32_t scopes; /* The task scope check proves that every way here opens as many. */
    bool known,unwinding;
} TaskExitState;
typedef struct TaskExitWalk {
    TaskExitState *entry;
    uint32_t *queue,*within,tail; /* WITHIN holds the copy around each instruction. */
} TaskExitWalk;
static bool task_binding_push(XrXirOp op) {
    return op==XR_XIR_TASK_LOCAL_PUSH || op==XR_XIR_CONTEXT_SPREAD;
}
static bool task_cleanup_enter(XrXirOp op) {
    return op==XR_XIR_CLEANUP_ENTER || op==XR_XIR_CLEANUP_ENTER_ERROR;
}
static XrXirStatus task_exit_reach(TaskExitWalk *walk,uint32_t target,TaskExitState state) {
    TaskExitState *entry=&walk->entry[target];
    if (!entry->known) { *entry=state;walk->queue[walk->tail++]=target;return XR_XIR_OK; }
    return entry->bindings==state.bindings && entry->cleanup==state.cleanup &&
        entry->unwinding==state.unwinding ? XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
}
static XrXirStatus task_exit_instruction(const XrXirFunction *function,uint32_t index,bool unwinds,TaskExitWalk *walk,
    TaskExitState *state) {
    const XrXirInstruction *op=&function->instructions[index];
    walk->within[index]=state->cleanup;
    if (!unwinds && (state->bindings || state->cleanup) && xr_xir_instruction_may_cancel(op)) return XR_XIR_BAD_STRUCTURE;
    if (task_binding_push(op->op)) { ++state->bindings;return XR_XIR_OK; }
    if (op->op==XR_XIR_TASK_LOCAL_POP)
        return state->bindings-- ? XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
    if (task_cleanup_enter(op->op)) {
        state->cleanup=index+1;
        if ((op->op==XR_XIR_CLEANUP_ENTER && op->immediate)!=state->unwinding) return XR_XIR_BAD_STRUCTURE;
        state->unwinding=false;
        return XR_XIR_OK;
    }
    if (op->op==XR_XIR_CLEANUP_EXIT || op->op==XR_XIR_CLEANUP_ABANDON) {
        if (!state->cleanup || op->args[0]!=function->parameter_count+state->cleanup-1) return XR_XIR_BAD_STRUCTURE;
        const XrXirInstruction *enter=&function->instructions[state->cleanup-1];
        state->cleanup=walk->within[state->cleanup-1];
        if (state->unwinding!=(op->op==XR_XIR_CLEANUP_ABANDON)) return XR_XIR_BAD_STRUCTURE;
        state->unwinding|=enter->op==XR_XIR_CLEANUP_ENTER && enter->immediate;
        return XR_XIR_OK;
    }
    if (op->op==XR_XIR_SCOPE_BEGIN) { ++state->scopes;return XR_XIR_OK; }
    if (op->op==XR_XIR_SCOPE_JOIN)
        return state->scopes-- && (op->immediate==2)==state->unwinding ? XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
    if (op->op==XR_XIR_RETURN || op->op==XR_XIR_THROW || op->op==XR_XIR_UNWIND)
        return !state->bindings && !state->cleanup && (op->op==XR_XIR_UNWIND)==state->unwinding ?
            XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
    return XR_XIR_OK;
}
static XrXirStatus task_exit_block(const XrXirFunction *function,uint32_t b,TaskExitWalk *walk,VerifyContext *context) {
    const XrXirBlock *block=&function->blocks[b];
    TaskExitState state=walk->entry[b];
    XrXirStatus status=XR_XIR_OK;
    bool waits=!state.unwinding && xr_xir_function_timed_test(context->module->declarations,context->location.function);
    const XrXirInstruction *end=terminator(function,b);
    context->location.instruction=(uint32_t)(end-function->instructions);
    if (waits && end->op==XR_XIR_JUMP && !block->unwind && (state.bindings || state.cleanup || state.scopes))
        return XR_XIR_BAD_STRUCTURE;
    for (uint32_t i=block->first;status==XR_XIR_OK && i<block->first+block->count;++i) {
        context->location.instruction=i;
        if (xr_xir_instruction_unwinds(function,block,i))
            status=task_exit_reach(walk,block->unwind-1,(TaskExitState){state.bindings,state.cleanup,state.scopes,true,true});
        if (status==XR_XIR_OK) status=task_exit_instruction(function,i,block->unwind!=0,walk,&state);
        waits|=xr_xir_instruction_may_cancel(&function->instructions[i]);
    }
    if (status==XR_XIR_OK && block->unwind && !waits) status=XR_XIR_BAD_STRUCTURE;
    for (uint32_t e=0;status==XR_XIR_OK && e<xr_xir_op_shapes[end->op].edges;++e) {
        TaskExitState next=state;
        if (end->op==XR_XIR_SCOPE_JOIN && e) next.unwinding=false;
        status=task_exit_reach(walk,end->targets[e],next);
    }
    return status;
}
static XrXirStatus task_exit_walk(const XrXirFunction *function,TaskExitWalk *walk,VerifyContext *context) {
    XrXirStatus status=XR_XIR_OK;
    walk->entry=xir_compile_calloc(&context->remaining,function->block_count,sizeof(*walk->entry),&status);
    walk->queue=xir_compile_calloc(&context->remaining,function->block_count,sizeof(*walk->queue),&status);
    walk->within=xir_compile_calloc(&context->remaining,function->instruction_count,sizeof(*walk->within),&status);
    if (status==XR_XIR_OK) status=task_exit_reach(walk,0,(TaskExitState){.known=true});
    for (uint32_t head=0;status==XR_XIR_OK && head<walk->tail;++head) {
        context->location.block=walk->queue[head];
        status=task_exit_block(function,walk->queue[head],walk,context);
    }
    return status;
}
static void task_exit_walk_free(TaskExitWalk *walk) {
    xr_compile_resources_free(walk->entry);xr_compile_resources_free(walk->queue);xr_compile_resources_free(walk->within);
}
static XrXirStatus task_exit_balance(const XrXirFunction *function,VerifyContext *context) {
    bool present=false;
    for (uint32_t b=0;b<function->block_count;++b) present|=function->blocks[b].unwind!=0;
    for (uint32_t i=0;i<function->instruction_count;++i) {
        XrXirOp op=function->instructions[i].op;
        present|=task_binding_push(op) || op==XR_XIR_TASK_LOCAL_POP || task_cleanup_enter(op) ||
            op==XR_XIR_CLEANUP_EXIT || op==XR_XIR_CLEANUP_ABANDON || op==XR_XIR_UNWIND || op==XR_XIR_SCOPE_JOIN;
    }
    if (!present) return XR_XIR_OK;
    TaskExitWalk walk={0};
    XrXirStatus status=task_exit_walk(function,&walk,context);
    task_exit_walk_free(&walk);
    return status;
}
