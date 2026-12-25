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
 * join of the path that leaves it, which every failure in the scope lands on.
 * The execution also keeps the chain, for a stop that runs no more code. */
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
static XrtManagedStatus rbc_scope_begin(XrRbcStack *stack, uint32_t slot, bool isolated, uint32_t source) {
    stack->scheduler = xrt_execution_tasks();
    void *block = NULL;
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(stack->scheduler->values,&billing);
    if (status == XRT_MANAGED_OK) status = xrt_managed_metadata_allocate(billing,sizeof(RbcTaskGroup),&block);
    if (status != XRT_MANAGED_OK) return status;
    RbcTaskGroup *group = block;
    *group = (RbcTaskGroup){.handle=xrt_native_scope_open_reserved(0,source),.parent=stack->group,
        .depth=stack->depth,.slot=slot};
    if (isolated) xrt_native_scope_isolate(group->handle);
    stack->group = group;
    stack->slots[stack->frames[stack->depth - 1].base + slot].group = group;
    return XRT_MANAGED_OK;
}
/* A scoped spawn names its group in the SCOPE_MEMBER word right after it and
 * consumes that word, so the child is a member of the group from birth. The
 * word also places the member's enum without fields in the group's union. */
static bool rbc_spawn_group(const XrRbcStack *stack, const XrRbcFunction *function, size_t pc,
    RbcTaskGroup **group) {
    *group = NULL;
    if (pc >= function->code_count || xr_rbc_word_op(function->code[pc]) != XR_RBC_SCOPE_MEMBER) return true;
    RbcTaskGroup *open = stack->group;
    if (!open || open->depth != stack->depth || open->slot != ((function->code[pc] >> 8) & 255u)) return false;
    xrt_native_scope_member_error(open->handle, (function->code[pc] >> 16) & 255u);
    *group = open;
    return true;
}
static bool rbc_scope_innermost(const XrRbcStack *stack, uint32_t slot) {
    return stack->group && stack->group->depth == stack->depth && stack->group->slot == slot;
}
/* Leaves the innermost group by EXIT and takes the result of its join once
 * every member is done. False leaves the execution waiting for it. A resumed
 * operation leaves the same way again, which changes nothing. */
static bool rbc_scope_drained(XrRbcStack *stack, XrtScopeExit exit, uint32_t source, XrtTaskResult *result) {
    XrtTaskHandle join = xrt_native_scope_join_handle(stack->group->handle, exit, source);
    bool ready = false;
    rbc_check_task(xrt_sched_poll(stack->scheduler, join, &ready, result), source);
    if (ready) return true;
    stack->task_wait = join;
    stack->task_wait_source = source;
    return false;
}
/* Ends the innermost group; any exit but the normal one cancels the members
 * first. False waits for them. The failure of a finished group stays pending.
 * *error, for a group whose members may throw, tells whether one returned a
 * business error. It stays in the group, which the next access ends. */
static bool rbc_scope_join(XrRbcStack *stack, XrRbcScopeExit exit, uint32_t source, uint64_t *error) {
    XrtTaskResult result = {0};
    if (!rbc_scope_drained(stack, exit == XR_RBC_EXIT_CANCELLED ? XRT_SCOPE_PARENT_CANCEL :
            exit == XR_RBC_EXIT_EARLY ? XRT_SCOPE_TRANSFER : XRT_SCOPE_NORMAL, source, &result)) {
        stack->group_wait = stack->cancel_masked = true;
        return false;
    }
    XrtTaskScope *handle = rbc_scope_take(stack);
    /* The cancellation goes on outwards and the group is gone, unless the
     * group itself sent it after a member's error, which is then reported. */
    if (exit == XR_RBC_EXIT_CANCELLED && xrt_native_scope_unwinds(handle)) return true;
    if (result.kind == XRT_TASK_ERROR && xrt_native_task_error_taken(result).kind != XRT_TASK_ERROR) {
        if (!error) xrt_fatal_managed(xrt_exec_current(), XRT_MANAGED_ARGUMENT, source);
        stack->failed_group = handle;
        *error = 1;
        return true;
    }
    (void)xrt_native_scope_finish_status(handle, result, source);
    return true;
}
