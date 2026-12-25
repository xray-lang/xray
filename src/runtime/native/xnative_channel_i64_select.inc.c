/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
XRAY_API void xrt_native_channel_i64_select_drop(XrtChannelI64Select *token) {
    if (!token) return;
    xrt_channel_select_watch_drop(token->watch);
    xrt_channel_deadline_drop(token->deadline);
    xrt_channel_select_drop(token->selection);
    *token = (XrtChannelI64Select){0};
}

static XrtChannelI64SelectResult channel_i64_select_finish(XrtExec *exec, XrtChannelI64Select *token,
    XrtManagedStatus status, XrtChannelWinner winner, uint32_t source);
/* The winning arm, or a parked token; a failure is recorded in exec. A
 * fresh select that is decided here has not waited, so it spends budget. */
static XrtChannelI64SelectResult channel_i64_select_poll(XrtExec *exec, XrtChannelI64Select *token,
    bool fresh, int64_t delay, uint32_t source) {
    XrtChannelWinner winner = {0};
    XrtManagedStatus status;
    for (;;) {
        uint64_t entropy;
        xr_random_bytes((unsigned char *)&entropy, sizeof(entropy));
        status = token->deadline ? xrt_channel_select_poll_until(token->selection, token->deadline, entropy, &winner) :
            xrt_channel_select_poll(token->selection, entropy, false, &winner);
        if (status != XRT_MANAGED_OK) break;
        if (winner.choice == XRT_CHANNEL_REROLL) continue;
        if (winner.choice != XRT_CHANNEL_PENDING || !delay) break;
        /* A positive wait budget starts only after the first pending probe.
         * Once armed, the same deadline participates in all later probes. */
        status = xrt_channel_deadline_new(xrt_execution_tasks(), delay, &token->deadline);
        if (status != XRT_MANAGED_OK) break;
        delay = 0;
    }
    if (status == XRT_MANAGED_OK && winner.choice == XRT_CHANNEL_PENDING) {
        status = xrt_channel_select_park(xrt_execution_tasks(), token->selection, token->deadline, &token->watch);
        if (status == XRT_MANAGED_OK) {
            token->ready = XRT_TASK_PARKED;
            return (XrtChannelI64SelectResult){0};
        }
    }
    if (fresh && status == XRT_MANAGED_OK &&
        (winner.choice == XRT_CHANNEL_SELECTED || winner.choice == XRT_CHANNEL_TIMEOUT) &&
        xrt_channel_select_yield(xrt_execution_tasks(), token->selection, winner)) {
        token->ready = XRT_TASK_PARKED;
        return (XrtChannelI64SelectResult){0};
    }
    return channel_i64_select_finish(exec, token, status, winner, source);
}
static XrtChannelI64SelectResult channel_i64_select_finish(XrtExec *exec, XrtChannelI64Select *token,
    XrtManagedStatus status, XrtChannelWinner winner, uint32_t source) {
    XrtChannelI64SelectResult result = {.arm=token->count};
    XrtChannelArmKind kind = XRT_CHANNEL_ARM_CLOSED;
    XrtExecutionFailure failure = {0};
    bool failed = false, copied = false;
    if (status == XRT_MANAGED_OK && winner.choice == XRT_CHANNEL_SELECTED) {
        status = xrt_channel_select_outcome(token->selection, winner, &kind, &result);
        result.arm = winner.arm;
        result.received = kind == XRT_CHANNEL_ARM_RECEIVE;
        failed = status == XRT_MANAGED_OK &&
            xrt_channel_select_stream_failure(token->selection, winner, &failure, &copied);
    }
    xrt_native_channel_i64_select_drop(token);
    if (status != XRT_MANAGED_OK) {
        xrt_fatal_managed(exec, status, source);
    }
    if (failed) {
        (void)xrt_channel_stream_deliver(exec, &failure, copied, source);
        return (XrtChannelI64SelectResult){0};
    }
    switch (winner.choice) {
    case XRT_CHANNEL_SELECTED:
        XRT_PROVEN(kind != XRT_CHANNEL_ARM_SEND || winner.result == XRT_CHANNEL_SENT, "a selected send was sent");
        return result;
    case XRT_CHANNEL_DEFAULT: case XRT_CHANNEL_TIMEOUT:
        return result;
    case XRT_CHANNEL_IMPOSSIBLE:
        /* A cancellation can arrive after the resume check, while the task
         * runs, and before the closes this poll found; it is then the only
         * way the wait can end, so it wins over the deadlock. */
        if (xrt_sched_checkpoint(exec, xrt_execution_tasks(), source) == XRT_STATUS_OK)
            xrt_fatal_typed(exec, XR_ERR_CORO_DEADLOCK, source);
        return (XrtChannelI64SelectResult){0};
    case XRT_CHANNEL_STOPPED:
        (void)xrt_sched_fail_wait_cancelled(exec, xrt_execution_tasks(), source);
        return (XrtChannelI64SelectResult){0};
    case XRT_CHANNEL_CLOCK_FAILED:
        xrt_fatal_timer_clock(exec, source);
    default:
        XRT_PROVEN(false, "a select poll ends selected, by default, timed out, impossible, stopped or clock failed");
        XR_UNREACHABLE();
    }
}

XRAY_API XrtChannelI64SelectResult xrt_native_channel_i64_select_resume(XrtChannelI64Select *token,
    uint32_t source) {
    XRT_PROVEN(token && token->selection && token->ready, "a select resumes the token it parked");
    bool decided = !token->watch;
    xrt_channel_select_watch_drop(token->watch);
    token->watch = NULL;
    token->ready = 0;
    if (decided)
        return channel_i64_select_finish(xrt_exec_current(), token, XRT_MANAGED_OK,
            xrt_channel_select_decided(token->selection), source);
    /* A wake that committed nothing leaves the task at its suspension point,
     * so a cancellation that lost the race to the wake is delivered here
     * instead of waiting for a later checkpoint. An arm a peer committed is
     * a delivery and wins. */
    XrtScheduler *scheduler = xrt_execution_tasks();
    XrtExec *exec = xrt_exec_current();
    XrtChannelI64SelectResult result = {0};
    XrtTaskResult cancelled;
    if (XR_UNLIKELY(xrt_sched_cancel_due(scheduler)) && !xrt_channel_select_committed(token->selection) &&
        xrt_native_task_take_cancel(source, &cancelled)) {
        xrt_native_channel_i64_select_drop(token);
        (void)xrt_task_result_fail(exec, cancelled, source);
    } else result = channel_i64_select_poll(exec, token, false, 0, source);
    return result;
}

XRAY_API XrtChannelI64SelectArm *xrt_native_channel_i64_select_arms_new(uint32_t count, uint32_t source) {
    XRT_PROVEN(count && count < 65536, "the verifier bounds a select's arms");
    XrtScheduler *scheduler = xrt_execution_tasks();
    XrtManagedStatus status = scheduler->billing ? XRT_MANAGED_OK :
        xrt_native_values_prepare(scheduler->values, &scheduler->billing);
    void *arms = NULL;
    if (status == XRT_MANAGED_OK)
        status = xrt_managed_metadata_allocate(scheduler->billing, count * sizeof(XrtChannelI64SelectArm), &arms);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, source);
    return arms;
}
XRAY_API void xrt_native_channel_i64_select_arms_drop(XrtChannelI64SelectArm *arms, uint32_t count) {
    if (arms) xrt_managed_metadata_free(xrt_execution_tasks()->billing, arms, count * sizeof(*arms));
}

static const XrtValuePlan *select_arm_plan(const XrtManagedHeader *endpoint, bool text, bool sending) {
    return text ? xrt_channel_endpoint_owner_plan(endpoint, sending) :
        xrt_channel_endpoint_i64_plan(endpoint, sending ? XRT_VALUE_SENDER_I64 : XRT_VALUE_RECEIVER_I64);
}
static XrtChannelI64SelectResult channel_i64_select_begin(XrtExec *exec, const XrtChannelI64SelectArm *arms,
    XrtChannelI64SelectArm *owned,
    uint32_t count, XrtChannelI64Fallback fallback, int64_t ms, XrtChannelI64Select *empty, uint32_t source) {
    XRT_PROVEN(empty && !empty->selection && !empty->deadline && !empty->watch && !empty->ready && !empty->count &&
        arms && count && count < 65536 && fallback >= XRT_SELECT_I64_WAIT && fallback <= XRT_SELECT_I64_AFTER,
        "a select begins on an empty token with verified arms");
    XrtScheduler *scheduler = xrt_execution_tasks();
    XrtManagedStatus status = scheduler->billing ? XRT_MANAGED_OK :
        xrt_native_values_prepare(scheduler->values, &scheduler->billing);
    XrtChannelArm local[8];
    size_t bytes = count * sizeof(*local);
    void *storage = NULL;
    if (status == XRT_MANAGED_OK && count > sizeof(local) / sizeof(*local))
        status = xrt_managed_metadata_allocate(scheduler->billing, bytes, &storage);
    XrtChannelArm *inputs = storage ? storage : local;
    for (uint32_t i = 0; status == XRT_MANAGED_OK && i < count; ++i) {
        XrtChannelArmKind kind;
        switch (arms[i].kind) {
        case XRT_SELECT_I64_RECEIVE: case XRT_SELECT_STRING_RECEIVE: kind = XRT_CHANNEL_ARM_RECEIVE; break;
        case XRT_SELECT_I64_SEND: case XRT_SELECT_STRING_SEND: kind = XRT_CHANNEL_ARM_SEND; break;
        case XRT_SELECT_I64_CLOSED: case XRT_SELECT_STRING_CLOSED: kind = XRT_CHANNEL_ARM_CLOSED; break;
        default: XRT_PROVEN(false, "select arms come from a closed kind set"); XR_UNREACHABLE();
        }
        bool send = kind == XRT_CHANNEL_ARM_SEND;
        bool text = arms[i].kind >= XRT_SELECT_STRING_RECEIVE;
        XRT_PROVEN(!send || !text || xrt_backing_string_matches(arms[i].text), "a String send arm carries a String");
        const XrtValuePlan *plan = select_arm_plan(arms[i].endpoint, text, send);
        /* Either end of a channel says that it closed. */
        if (!plan && kind == XRT_CHANNEL_ARM_CLOSED) plan = select_arm_plan(arms[i].endpoint, text, true);
        inputs[i] = (XrtChannelArm){.kind=kind, .endpoint=arms[i].endpoint, .element=plan,
            .message=send ? (text ? (const void *)&arms[i].text : (const void *)&arms[i].value) : NULL};
    }
    if (status == XRT_MANAGED_OK) {
        XrtChannelFallback mode = fallback == XRT_SELECT_I64_WAIT ? XRT_CHANNEL_WAIT :
            fallback == XRT_SELECT_I64_DEFAULT ? XRT_CHANNEL_OTHERWISE : XRT_CHANNEL_AFTER;
        status = xrt_channel_select_new(scheduler->billing, inputs, count, mode, &empty->selection);
    }
    xrt_native_channel_i64_select_arms_drop(owned, count);
    if (storage) xrt_managed_metadata_free(scheduler->billing, storage, bytes);
    if (status == XRT_MANAGED_OK && fallback == XRT_SELECT_I64_AFTER) {
        ms = xrt_timer_delay(ms);
        if (!ms) status = xrt_channel_deadline_new(scheduler, 0, &empty->deadline);
    }
    if (status != XRT_MANAGED_OK) {
        xrt_native_channel_i64_select_drop(empty);
        xrt_fatal_managed(exec, status, source);
    }
    empty->count = count;
    return channel_i64_select_poll(exec, empty, true, fallback == XRT_SELECT_I64_AFTER ? ms : 0, source);
}

XRAY_API XrtChannelI64SelectResult xrt_native_channel_i64_select_begin_status(const XrtChannelI64SelectArm *arms,
    uint32_t count, XrtChannelI64Fallback fallback, int64_t ms, XrtChannelI64Select *empty, uint32_t source) {
    return channel_i64_select_begin(xrt_exec_current(), arms, NULL, count, fallback, ms, empty, source);
}
XRAY_API XrtChannelI64SelectResult xrt_native_channel_i64_select_begin_owned_status(XrtChannelI64SelectArm *arms,
    uint32_t count, XrtChannelI64Fallback fallback, int64_t ms, XrtChannelI64Select *empty, uint32_t source) {
    return channel_i64_select_begin(xrt_exec_current(), arms, arms, count, fallback, ms, empty, source);
}

XRAY_API void *xrt_native_channel_i64_select_spill(size_t size, XrtChannelI64Select *token, uint32_t source) {
    XRT_PROVEN(token && token->selection && token->ready, "a select spills the token it parked");
    void *frame = NULL;
    XrtManagedStatus status = xrt_sched_frame_allocate(xrt_execution_tasks(), size, &frame);
    if (status != XRT_MANAGED_OK) {
        xrt_native_channel_i64_select_drop(token);
        xrt_fatal_managed(xrt_exec_current(), status, source);
    }
    return frame;
}
