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

static XrtChannelI64SelectResult channel_i64_select_poll(XrtChannelI64Select *token, int64_t delay, uint32_t source) {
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
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    if (failed) xrt_channel_stream_raise(&failure, copied, source);
    switch (winner.choice) {
    case XRT_CHANNEL_SELECTED:
        if (kind == XRT_CHANNEL_ARM_SEND) (void)xrt_channel_i64_outcome(true, winner.result, 0, source);
        return result;
    case XRT_CHANNEL_DEFAULT: case XRT_CHANNEL_TIMEOUT:
        return result;
    case XRT_CHANNEL_IMPOSSIBLE:
        /* A cancellation can arrive after the resume check, while the task
         * runs, and before the closes this poll found; it is then the only
         * way the wait can end, so it wins over the deadlock. */
        xrt_sched_checkpoint(xrt_execution_tasks(), source);
        xrt_typed_panic(XR_ERR_CORO_DEADLOCK, source);
    case XRT_CHANNEL_STOPPED: xrt_sched_raise_wait_cancelled(xrt_execution_tasks(), source);
    case XRT_CHANNEL_CLOCK_FAILED: xrt_execution_timer_clock_failure(source);
    default: xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    }
}

XRAY_API XrtChannelI64SelectResult xrt_native_channel_i64_select_resume(XrtChannelI64Select *token,
    uint32_t source) {
    if (!token || !token->selection || !token->watch || !token->ready)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    xrt_channel_select_watch_drop(token->watch);
    token->watch = NULL;
    token->ready = 0;
    /* A wake that committed nothing leaves the task at its suspension point,
     * so a cancellation that lost the race to the wake is delivered here
     * instead of waiting for a later checkpoint. An arm a peer committed is
     * a delivery and wins. */
    XrtScheduler *scheduler = xrt_execution_tasks();
    XrtTaskResult cancelled;
    if (XR_UNLIKELY(xrt_sched_cancel_due(scheduler)) && !xrt_channel_select_committed(token->selection) &&
        xrt_native_task_take_cancel(source, &cancelled)) {
        xrt_native_channel_i64_select_drop(token);
        xrt_native_task_check_result(cancelled, source);
    }
    return channel_i64_select_poll(token, 0, source);
}

XRAY_API XrtChannelI64SelectArm *xrt_native_channel_i64_select_arms_new(uint32_t count, uint32_t source) {
    if (!count || count >= 65536) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtScheduler *scheduler = xrt_execution_tasks();
    XrtManagedStatus status = scheduler->billing ? XRT_MANAGED_OK :
        xrt_native_values_prepare(scheduler->values, &scheduler->billing);
    void *arms = NULL;
    if (status == XRT_MANAGED_OK)
        status = xrt_managed_metadata_allocate(scheduler->billing, count * sizeof(XrtChannelI64SelectArm), &arms);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return arms;
}
XRAY_API void xrt_native_channel_i64_select_arms_drop(XrtChannelI64SelectArm *arms, uint32_t count) {
    if (arms) xrt_managed_metadata_free(xrt_execution_tasks()->billing, arms, count * sizeof(*arms));
}

static XrtChannelI64SelectResult channel_i64_select_begin(const XrtChannelI64SelectArm *arms,
    XrtChannelI64SelectArm *owned,
    uint32_t count, XrtChannelI64Fallback fallback, int64_t ms, XrtChannelI64Select *empty, uint32_t source) {
    if (!empty || empty->selection || empty->deadline || empty->watch || empty->ready || empty->count ||
        !arms || !count || count >= 65536 || fallback < XRT_SELECT_I64_WAIT || fallback > XRT_SELECT_I64_AFTER) {
        xrt_native_channel_i64_select_arms_drop(owned, count);
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    }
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
        default: status = XRT_MANAGED_ARGUMENT; continue;
        }
        bool send = kind == XRT_CHANNEL_ARM_SEND;
        bool text = arms[i].kind >= XRT_SELECT_STRING_RECEIVE;
        if (send && text && !xrt_backing_string_matches(arms[i].text)) { status = XRT_MANAGED_ARGUMENT; break; }
        const XrtValuePlan *plan = text ? xrt_channel_endpoint_string_plan(arms[i].endpoint,
            send ? XRT_VALUE_SENDER_STRING : XRT_VALUE_RECEIVER_STRING) :
            xrt_channel_endpoint_i64_plan(arms[i].endpoint, send ? XRT_VALUE_SENDER_I64 : XRT_VALUE_RECEIVER_I64);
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
        if (ms < 0 || ms > XRT_TIMER_MAX_DELAY_MS) status = XRT_MANAGED_BOUNDS;
        else if (!ms) status = xrt_channel_deadline_new(scheduler, 0, &empty->deadline);
    }
    if (status != XRT_MANAGED_OK) {
        xrt_native_channel_i64_select_drop(empty);
        xrt_native_managed_failure(status, source);
    }
    empty->count = count;
    return channel_i64_select_poll(empty, fallback == XRT_SELECT_I64_AFTER ? ms : 0, source);
}

XRAY_API XrtChannelI64SelectResult xrt_native_channel_i64_select_begin(const XrtChannelI64SelectArm *arms,
    uint32_t count, XrtChannelI64Fallback fallback, int64_t ms, XrtChannelI64Select *empty, uint32_t source) {
    return channel_i64_select_begin(arms, NULL, count, fallback, ms, empty, source);
}
XRAY_API XrtChannelI64SelectResult xrt_native_channel_i64_select_begin_owned(XrtChannelI64SelectArm *arms,
    uint32_t count, XrtChannelI64Fallback fallback, int64_t ms, XrtChannelI64Select *empty, uint32_t source) {
    return channel_i64_select_begin(arms, arms, count, fallback, ms, empty, source);
}

XRAY_API void *xrt_native_channel_i64_select_spill(size_t size, XrtChannelI64Select *token, uint32_t source) {
    if (!token || !token->selection || !token->watch || !token->ready) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    void *frame = NULL;
    XrtManagedStatus status = xrt_sched_frame_allocate(xrt_execution_tasks(), size, &frame);
    if (status != XRT_MANAGED_OK) {
        xrt_native_channel_i64_select_drop(token);
        xrt_native_managed_failure(status, source);
    }
    return frame;
}
