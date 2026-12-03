/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_task_scope.inc.c - SINGLE task-group ownership and failure draining.
 */

/* VM registers hold a group capability only between its lexical begin and join.
 * The execution also keeps the chain for unwinding while child tasks drain. */
static void rbc_scope_pop(XrRbcStack *stack) {
    RbcTaskGroup *group = stack->group;
    stack->group = group->parent;
    if (group->depth <= stack->depth)
        stack->slots[stack->frames[group->depth - 1].base + group->slot].group = NULL;
    xrt_native_scope_drop(group->handle);
    xrt_managed_metadata_free(stack->scheduler->billing, group, sizeof(*group));
}
static void rbc_scope_begin(XrRbcStack *stack, uint32_t slot, uint32_t source) {
    if (stack->group && stack->group->depth == stack->depth) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtTaskScope *handle = xrt_native_scope_open(source);
    stack->scheduler = xrt_execution_tasks();
    void *block = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(stack->scheduler->billing, sizeof(RbcTaskGroup), &block);
    if (status != XRT_MANAGED_OK) {
        xrt_native_scope_drop(handle);
        xrt_native_managed_failure(status, source);
    }
    RbcTaskGroup *group = block;
    *group = (RbcTaskGroup){.handle=handle, .parent=stack->group, .depth=stack->depth, .slot=slot};
    stack->group = group;
    stack->slots[stack->frames[stack->depth - 1].base + slot].group = group;
}
static void rbc_scope_result(void *context) {
    const XrtTaskResult *result = context;
    if (result->kind == XRT_TASK_ERROR) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, result->source_id);
    xrt_native_task_check_result(*result, result->source_id);
}
static bool rbc_scope_poll(XrRbcStack *stack, XrtTaskResult body, uint32_t source,
    XrtExecutionFailure *failure) {
    RbcTaskGroup *group = stack->group;
    if (!group->join) {
        XrtScopeExit exit = body.kind == XRT_TASK_CANCELLED ? XRT_SCOPE_PARENT_CANCEL : XRT_SCOPE_NORMAL;
        group->join = xrt_native_scope_leave(group->handle, exit, body, source);
    }
    if (!stack->scheduler) stack->scheduler = xrt_execution_tasks();
    bool ready = false;
    XrtTaskResult result = {0};
    rbc_task_status(xrt_single_poll(stack->scheduler, group->join, &ready, &result), source);
    if (!ready) {
        stack->task_wait = group->join;
        stack->task_wait_source = source;
        stack->group_wait = true;
        return false;
    }
    /* Preserve the failure payload while the join promise still owns it. */
    if (result.kind != XRT_TASK_VALUE) (void)xrt_execution_task_guard(rbc_scope_result, &result, failure);
    rbc_scope_pop(stack);
    return true;
}
static void rbc_scope_unwind(void *context) {
    XrRbcExecution *execution = context;
    XrRbcStack *stack = &execution->stack;
    stack->task_wait = 0;
    stack->group_wait = false;
    while (stack->group) {
        XrtTaskResult body = xrt_task_failure_result(&execution->scope_failure);
        XrtExecutionFailure selected = {0};
        if (!rbc_scope_poll(stack, body, body.source_id, &selected)) return;
        if (selected.kind) {
            xrt_execution_failure_drop(&execution->scope_failure);
            execution->scope_failure = selected;
        }
    }
    xrt_execution_rethrow_take(&execution->scope_failure);
}
