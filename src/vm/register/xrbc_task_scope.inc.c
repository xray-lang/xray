/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_task_scope.inc.c - SINGLE task-group ownership and failure draining.
 */

/* VM registers hold a group capability only between its lexical begin and the
 * join of the path that leaves it. The execution also keeps the chain for
 * unwinding while child tasks drain. */
static XrtTaskScope *rbc_scope_take(XrRbcStack *stack) {
    RbcTaskGroup *group = stack->group;
    XrtTaskScope *handle = group->handle;
    stack->group = group->parent;
    if (group->depth <= stack->depth)
        stack->slots[stack->frames[group->depth - 1].base + group->slot].group = NULL;
    xrt_managed_metadata_free(stack->scheduler->billing, group, sizeof(*group));
    return handle;
}
static void rbc_scope_pop(XrRbcStack *stack) {
    xrt_native_scope_drop(rbc_scope_take(stack));
}
static XrtManagedStatus rbc_scope_begin(XrRbcStack *stack, uint32_t slot, uint32_t source) {
    stack->scheduler = xrt_execution_tasks();
    void *block = NULL;
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(stack->scheduler->values,&billing);
    if (status == XRT_MANAGED_OK) status = xrt_managed_metadata_allocate(billing,sizeof(RbcTaskGroup),&block);
    if (status != XRT_MANAGED_OK) return status;
    RbcTaskGroup *group = block;
    *group = (RbcTaskGroup){.handle=xrt_native_scope_open_reserved(0,source),.parent=stack->group,
        .depth=stack->depth,.slot=slot};
    stack->group = group;
    stack->slots[stack->frames[stack->depth - 1].base + slot].group = group;
    return XRT_MANAGED_OK;
}
/* A scoped spawn names its group in the SCOPE_MEMBER word right after it and
 * consumes that word, so the child is a member of the group from birth. */
static bool rbc_spawn_group(const XrRbcStack *stack, const XrRbcFunction *function, size_t pc,
    RbcTaskGroup **group) {
    *group = NULL;
    if (pc >= function->code_count || xr_rbc_word_op(function->code[pc]) != XR_RBC_SCOPE_MEMBER) return true;
    RbcTaskGroup *open = stack->group;
    if (!open || open->depth != stack->depth || open->slot != ((function->code[pc] >> 8) & 255u)) return false;
    *group = open;
    return true;
}
/* Takes the result of the innermost group's join once every member is done.
 * False leaves the execution waiting for it. */
static bool rbc_scope_wait(XrRbcStack *stack, uint32_t source, XrtTaskResult *result) {
    RbcTaskGroup *group = stack->group;
    bool ready = false;
    rbc_check_task(xrt_sched_poll(stack->scheduler, group->join, &ready, result), source);
    if (ready) return true;
    stack->task_wait = group->join;
    stack->task_wait_source = source;
    stack->group_wait = stack->cancel_masked = true;
    return false;
}
/* Ends the innermost group; any exit but the normal one cancels the members
 * first. False waits for them. The failure of a finished group stays pending.
 * A group whose members may throw reports their first business error in
 * *error, as variant ordinal plus one, or zero. */
static bool rbc_scope_join(XrRbcStack *stack, XrRbcScopeExit exit, uint32_t source, uint64_t *error) {
    RbcTaskGroup *group = stack->group;
    /* A resumed join is already closed, and runs under the mask of its own
     * wait, which must not become the mask that the group restores. */
    if (!group->join)
        group->join = xrt_native_scope_join_handle(group->handle, exit == XR_RBC_EXIT_CANCELLED ? XRT_SCOPE_PARENT_CANCEL :
            exit == XR_RBC_EXIT_EARLY ? XRT_SCOPE_TRANSFER : XRT_SCOPE_NORMAL, source);
    XrtTaskResult result = {0};
    if (!rbc_scope_wait(stack, source, &result)) return false;
    XrtTaskScope *handle = rbc_scope_take(stack);
    /* The cancellation goes on outwards and the group is gone, unless the
     * group itself sent it after a member's error, which is then reported. */
    if (exit == XR_RBC_EXIT_CANCELLED && xrt_native_scope_unwinds(handle)) return true;
    if (result.kind == XRT_TASK_ERROR && !result.failure) {
        if (!error || result.value < 0 || result.value == INT64_MAX)
            xrt_fatal_managed(xrt_exec_current(), XRT_MANAGED_ARGUMENT, source);
        *error = (uint64_t)result.value + 1u;
        result = (XrtTaskResult){.kind=XRT_TASK_VALUE};
    }
    (void)xrt_native_scope_finish_status(handle, result, source);
    return true;
}
static void rbc_scope_result(void *context) {
    const XrtTaskResult *result = context;
    if (result->kind == XRT_TASK_ERROR) {
        xrt_fatal_managed(xrt_exec_current(), XRT_MANAGED_ARGUMENT, result->source_id);
    }
    (void)xrt_native_task_result_status(*result, result->source_id);
}
/* An execution that leaves with a failure ends its open groups with it. */
static void rbc_scope_unwind(void *context) {
    XrRbcExecution *execution = context;
    XrRbcStack *stack = &execution->stack;
    stack->task_wait = 0;
    stack->group_wait = false;
    while (stack->group) {
        RbcTaskGroup *group = stack->group;
        XrtTaskResult body = xrt_task_failure_result(&execution->scope_failure), result = {0};
        if (!group->join)
            group->join = xrt_native_scope_leave(group->handle,
                body.kind == XRT_TASK_CANCELLED ? XRT_SCOPE_PARENT_CANCEL : XRT_SCOPE_NORMAL, body, body.source_id);
        if (!rbc_scope_wait(stack, body.source_id, &result)) return;
        /* Preserve the failure payload while the join promise still owns it. */
        XrtExecutionFailure selected = {0};
        if (result.kind != XRT_TASK_VALUE) (void)xrt_execution_task_guard(rbc_scope_result, &result, &selected);
        rbc_scope_pop(stack);
        if (selected.kind) {
            xrt_execution_failure_drop(&execution->scope_failure);
            execution->scope_failure = selected;
        }
    }
    (void)xrt_fail_rethrow_take(xrt_exec_current(), &execution->scope_failure);
}
