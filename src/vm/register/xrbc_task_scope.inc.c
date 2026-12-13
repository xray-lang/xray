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
static XrtManagedStatus rbc_scope_begin(XrRbcStack *stack, uint32_t slot, bool checked) {
    if (stack->group && stack->group->depth == stack->depth) return XRT_MANAGED_ARGUMENT;
    stack->scheduler = xrt_execution_tasks();
    void *block = NULL;
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(stack->scheduler->values,&billing);
    if (status == XRT_MANAGED_OK) status = xrt_managed_metadata_allocate(billing,sizeof(RbcTaskGroup),&block);
    if (status != XRT_MANAGED_OK) return status;
    XrtTaskScope *handle = NULL;
    status = xrt_native_scope_open_checked(0,&handle);
    if (status != XRT_MANAGED_OK) {
        xrt_managed_metadata_free(billing,block,sizeof(RbcTaskGroup));
        return status;
    }
    RbcTaskGroup *group = block;
    *group = (RbcTaskGroup){.handle=handle,.parent=stack->group,.depth=stack->depth,.slot=slot,.checked=checked};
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
/* True when the failure stays pending for the interpreter to leave with. */
static bool rbc_scope_submit_status(const RbcTaskGroup *group, XrtManagedStatus status, uint32_t source) {
    if (status == XRT_MANAGED_OK) return false;
    if (group && group->checked) {
        (void)xrt_native_scope_status(group->handle,status,source);
        return xrt_exec_current()->status != XRT_STATUS_OK;
    }
    return rbc_task_failed(status,source);
}
static void rbc_scope_result(void *context) {
    const XrtTaskResult *result = context;
    if (result->kind == XRT_TASK_ERROR) {
        (void)xrt_fail_managed(xrt_exec_current(), XRT_MANAGED_ARGUMENT, result->source_id);
        return;
    }
    (void)xrt_native_task_result_status(*result, result->source_id);
}
/* A group whose members may throw finishes with their first business error
 * as its result; the join reports it as variant ordinal plus one, or zero. */
static bool rbc_scope_poll_error(XrRbcStack *stack, XrtTaskResult body, uint32_t source,
    XrtExecutionFailure *failure, uint64_t *error);
static bool rbc_scope_poll(XrRbcStack *stack, XrtTaskResult body, uint32_t source,
    XrtExecutionFailure *failure) {
    return rbc_scope_poll_error(stack, body, source, failure, NULL);
}
static bool rbc_scope_poll_error(XrRbcStack *stack, XrtTaskResult body, uint32_t source,
    XrtExecutionFailure *failure, uint64_t *error) {
    RbcTaskGroup *group = stack->group;
    if (!group->join) {
        XrtScopeExit exit = body.kind == XRT_TASK_CANCELLED ? XRT_SCOPE_PARENT_CANCEL : XRT_SCOPE_NORMAL;
        group->join = xrt_native_scope_leave(group->handle, exit, body, source);
        if (!group->join) return false;
    }
    if (!stack->scheduler) stack->scheduler = xrt_execution_tasks();
    bool ready = false;
    XrtTaskResult result = {0};
    /* A failed poll is not ready and leaves its failure pending. */
    if (rbc_task_failed(xrt_sched_poll(stack->scheduler, group->join, &ready, &result), source)) return false;
    if (!ready) {
        stack->task_wait = group->join;
        stack->task_wait_source = source;
        stack->group_wait = true;
        return false;
    }
    if (error) {
        *error = 0;
        if (result.kind == XRT_TASK_ERROR && !result.failure) {
            if (result.value < 0 || result.value == INT64_MAX) {
                (void)xrt_fail_managed(xrt_exec_current(), XRT_MANAGED_ARGUMENT, source);
                return false;
            }
            *error = (uint64_t)result.value + 1u;
            result = (XrtTaskResult){.kind=XRT_TASK_VALUE};
        }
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
        if (xrt_exec_current()->status != XRT_STATUS_OK) return;
        if (selected.kind) {
            xrt_execution_failure_drop(&execution->scope_failure);
            execution->scope_failure = selected;
        }
    }
    (void)xrt_fail_rethrow_take(xrt_exec_current(), &execution->scope_failure);
}
