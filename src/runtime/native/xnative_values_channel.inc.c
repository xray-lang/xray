/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
static void native_channel_check(XrtManagedStatus status, uint32_t source_id) {
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}

XR_FUNC XrtManagedStatus xrt_native_values_channel_i64(XrtValueRoot *owner,
    const XrtChannelTypes **types, XrtValuePlan **element) {
    if (!types || *types || !element || *element) return XRT_MANAGED_ARGUMENT;
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(owner, &billing);
    if (status != XRT_MANAGED_OK) return status;
    struct XrtNativeValues *v = owner->managed;
    if (!v->channel_i64) {
        XrtValuePlanSpec scalar = {.kind=XRT_VALUE_I64, .size=sizeof(int64_t), .alignment=_Alignof(int64_t)};
        status = xrt_value_plan_new(billing, &scalar, &v->channel_i64);
        if (status != XRT_MANAGED_OK) return status;
    }
    if (!v->channels.ops) status = xrt_channel_types_init(billing, &v->channels);
    if (status == XRT_MANAGED_OK) {
        *types = &v->channels;
        *element = v->channel_i64;
    }
    return status;
}

XRAY_API void xrt_native_channel_i64_new(XrtManagedFrame *frame, size_t first_owner,
    int64_t capacity, uint32_t source_id) {
    XrtManagedSlotLocation sender = {0}, receiver = {0};
    native_channel_check(xrt_managed_slot_location(frame, first_owner, &sender), source_id);
    if (first_owner == SIZE_MAX) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source_id);
    native_channel_check(xrt_managed_slot_location(frame, first_owner + 1, &receiver), source_id);
    const XrtChannelTypes *types = NULL;
    XrtValuePlan *element = NULL;
    native_channel_check(xrt_native_values_channel_i64(xrt_value_root_current(source_id), &types, &element), source_id);
    XrtChannelPair pair = {0};
    native_channel_check(xrt_channel_new(types, element, capacity, &pair), source_id);
    if (!sender.busy || sender.busy != receiver.busy || *sender.busy) {
        xrt_managed_drop(pair.sender);
        xrt_managed_drop(pair.receiver);
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source_id);
    }
    *sender.busy = true;
    if (!sender.owner || !receiver.owner || sender.owner == receiver.owner ||
        !sender.pending || !receiver.pending || sender.pending->value || sender.pending->allocation_bytes ||
        receiver.pending->value || receiver.pending->allocation_bytes) {
        *sender.busy = false;
        xrt_managed_drop(pair.sender);
        xrt_managed_drop(pair.receiver);
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source_id);
    }
    XrtManagedHeader *old_sender = *sender.owner, *old_receiver = *receiver.owner;
    *sender.owner = pair.sender;
    *receiver.owner = pair.receiver;
    xrt_managed_drop(old_sender);
    xrt_managed_drop(old_receiver);
    *sender.busy = false;
}

/* The governed SendResult and Recv declarations both place success at zero,
 * the nonblocking miss at one and Closed at three. */
XRAY_API uint32_t xrt_native_channel_i64_try_send(XrtManagedHeader *sender, int64_t value, uint32_t source_id) {
    XrtChannelResult result;
    native_channel_check(xrt_channel_try_send(sender, xrt_channel_endpoint_i64_plan(sender, XRT_VALUE_SENDER_I64), &value, &result), source_id);
    switch (result) {
    case XRT_CHANNEL_SENT: return 0;
    case XRT_CHANNEL_FULL: return 1;
    case XRT_CHANNEL_CLOSED: case XRT_CHANNEL_NO_RECEIVERS: return 3;
    default: xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source_id);
    }
}

XRAY_API uint32_t xrt_native_channel_i64_try_recv(XrtManagedHeader *receiver, int64_t *value, uint32_t source_id) {
    XrtChannelResult result;
    native_channel_check(xrt_channel_try_recv(receiver, xrt_channel_endpoint_i64_plan(receiver, XRT_VALUE_RECEIVER_I64), value, &result), source_id);
    switch (result) {
    case XRT_CHANNEL_VALUE: return 0;
    case XRT_CHANNEL_EMPTY: return 1;
    case XRT_CHANNEL_CLOSED: return 3;
    default: xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source_id);
    }
}

XRAY_API int64_t xrt_native_channel_capacity(XrtManagedHeader *endpoint, uint32_t source_id) {
    int64_t capacity = 0;
    native_channel_check(xrt_channel_capacity(endpoint, &capacity), source_id);
    return capacity;
}

XRAY_API bool xrt_native_channel_is_closed(XrtManagedHeader *endpoint, uint32_t source_id) {
    bool closed = false;
    native_channel_check(xrt_channel_is_closed(endpoint, &closed), source_id);
    return closed;
}

XRAY_API void xrt_native_channel_close(XrtManagedHeader *endpoint, uint32_t source_id) {
    native_channel_check(xrt_channel_close(endpoint), source_id);
}
