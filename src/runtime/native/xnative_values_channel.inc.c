/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
/* Records a storage failure in exec; only the public entry leaves. */
static XrtStatus native_channel_status(XrtExec *exec, XrtManagedStatus status, uint32_t source_id) {
    return status == XRT_MANAGED_OK ? XRT_STATUS_OK : xrt_fail_managed(exec, status, source_id);
}

static XrtManagedStatus native_values_channel(XrtValueRoot *owner, bool string,
    const XrtChannelTypes **types, XrtValuePlan **element) {
    if (!types || *types || !element || *element) return XRT_MANAGED_ARGUMENT;
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(owner, &billing);
    if (status != XRT_MANAGED_OK) return status;
    struct XrtNativeValues *v = owner->managed;
    XrtValuePlan **cached = string ? &v->channel_string : &v->channel_i64;
    if (!*cached) {
        size_t offset = 0;
        XrtValuePlanSpec scalar = string ?
            (XrtValuePlanSpec){.kind=XRT_VALUE_STRING,.size=sizeof(XrtManagedHeader *),.alignment=_Alignof(XrtManagedHeader *),
                .owned_count=1,.owned_offsets=&offset} :
            (XrtValuePlanSpec){.kind=XRT_VALUE_I64,.size=sizeof(int64_t),.alignment=_Alignof(int64_t)};
        status = xrt_value_plan_new(billing, &scalar, cached);
        if (status != XRT_MANAGED_OK) return status;
    }
    if (!v->channels.ops) status = xrt_channel_types_init(billing, &v->channels);
    if (status == XRT_MANAGED_OK) {
        *types = &v->channels;
        *element = *cached;
    }
    return status;
}

XR_FUNC XrtManagedStatus xrt_native_values_channel_i64(XrtValueRoot *owner,
    const XrtChannelTypes **types, XrtValuePlan **element) {
    return native_values_channel(owner,false,types,element);
}
static XrtManagedStatus native_channel_new(XrtValueRoot *owner, XrtManagedFrame *frame,
    size_t first_owner, bool string, int64_t capacity, uint32_t source) {
    if (!owner || first_owner == SIZE_MAX) return XRT_MANAGED_ARGUMENT;
    XrtManagedSlotLocation sender = {0}, receiver = {0};
    XrtManagedStatus status = xrt_managed_slot_location(frame, first_owner, &sender);
    if (status == XRT_MANAGED_OK) status = xrt_managed_slot_location(frame, first_owner + 1, &receiver);
    if (status != XRT_MANAGED_OK) return status;
    if (!sender.busy || sender.busy != receiver.busy || *sender.busy ||
        !sender.owner || !receiver.owner || sender.owner == receiver.owner ||
        !sender.pending || !receiver.pending || sender.pending->value || sender.pending->allocation_bytes ||
        receiver.pending->value || receiver.pending->allocation_bytes) return XRT_MANAGED_ARGUMENT;

    const XrtChannelTypes *types = NULL;
    XrtValuePlan *element = NULL;
    status = native_values_channel(owner, string, &types, &element);
    if (status != XRT_MANAGED_OK) return status;
    XrtChannelPair pair = {0};
    status = xrt_channel_new(types, element, capacity, source, &pair);
    if (status != XRT_MANAGED_OK) return status;

    *sender.busy = true;
    XrtManagedHeader *old_sender = *sender.owner, *old_receiver = *receiver.owner;
    *sender.owner = pair.sender;
    *receiver.owner = pair.receiver;
    xrt_managed_drop(old_sender);
    xrt_managed_drop(old_receiver);
    *sender.busy = false;
    return XRT_MANAGED_OK;
}

XRAY_API XrtManagedStatus xrt_native_channel_new_checked(XrtManagedFrame *frame,
    size_t first_owner, int64_t capacity, bool string, uint32_t source) {
    return native_channel_new(xrt_value_root_active(), frame, first_owner, string, capacity, source);
}

static void native_channel_new_entry(XrtManagedFrame *frame, size_t first_owner, bool string, int64_t capacity,
    uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    (void)native_channel_status(exec,
        native_channel_new(xrt_value_root_current(source), frame, first_owner, string, capacity, source), source);
    xrt_exec_bridge(exec);
}
XRAY_API void xrt_native_channel_i64_new(XrtManagedFrame *frame,size_t first_owner,int64_t capacity,uint32_t source) {
    native_channel_new_entry(frame, first_owner, false, capacity, source);
}
XRAY_API void xrt_native_channel_string_new(XrtManagedFrame *frame,size_t first_owner,int64_t capacity,uint32_t source) {
    native_channel_new_entry(frame, first_owner, true, capacity, source);
}

/* The governed SendResult and Recv declarations both place success at zero,
 * the nonblocking miss at one and Closed at three. */
static uint32_t native_channel_send_tag(XrtChannelResult result) {
    switch (result) {
    case XRT_CHANNEL_SENT: return 0;
    case XRT_CHANNEL_FULL: return 1;
    case XRT_CHANNEL_CLOSED: case XRT_CHANNEL_NO_RECEIVERS: return 3;
    default:
        XRT_PROVEN(false, "a nonblocking send reports only sent, full or closed");
        XR_UNREACHABLE();
    }
}

static uint32_t native_channel_try_recv(XrtExec *exec, XrtManagedHeader *receiver, const XrtValuePlan *plan,
    void *empty, uint32_t source_id) {
    XrtChannelResult result = XRT_CHANNEL_EMPTY;
    if (native_channel_status(exec, xrt_channel_try_recv(receiver, plan, empty, &result), source_id) != XRT_STATUS_OK)
        return 0;
    switch (result) {
    case XRT_CHANNEL_VALUE: return 0;
    case XRT_CHANNEL_EMPTY: return 1;
    case XRT_CHANNEL_CLOSED: return 3;
    default:
        XRT_PROVEN(false, "a nonblocking receive reports only value, empty or closed");
        XR_UNREACHABLE();
    }
}

XRAY_API uint32_t xrt_native_channel_i64_try_send(XrtManagedHeader *sender, int64_t value, uint32_t source_id) {
    XrtExec *exec = xrt_exec_current();
    XrtChannelResult result = XRT_CHANNEL_SENT;
    const XrtValuePlan *plan = xrt_channel_endpoint_i64_plan(sender, XRT_VALUE_SENDER_I64);
    (void)native_channel_status(exec, xrt_channel_try_send(sender, plan, &value, &result), source_id);
    xrt_exec_bridge(exec);
    return native_channel_send_tag(result);
}

XRAY_API uint32_t xrt_native_channel_i64_try_recv(XrtManagedHeader *receiver, int64_t *value, uint32_t source_id) {
    XrtExec *exec = xrt_exec_current();
    uint32_t tag = native_channel_try_recv(exec, receiver,
        xrt_channel_endpoint_i64_plan(receiver, XRT_VALUE_RECEIVER_I64), value, source_id);
    xrt_exec_bridge(exec);
    return tag;
}

XRAY_API uint32_t xrt_native_channel_string_try_send(XrtManagedHeader *sender, XrtManagedHeader *value, uint32_t source_id) {
    XRT_PROVEN(xrt_backing_string_matches(value), "a string channel sends only managed strings");
    XrtExec *exec = xrt_exec_current();
    XrtChannelResult result = XRT_CHANNEL_SENT;
    (void)native_channel_status(exec, xrt_channel_try_send_string(sender, value, &result), source_id);
    xrt_exec_bridge(exec);
    return native_channel_send_tag(result);
}

XRAY_API uint32_t xrt_native_channel_string_try_recv(XrtManagedHeader *receiver, XrtManagedHeader **empty, uint32_t source_id) {
    XRT_PROVEN(empty && !*empty, "a string receive lands in an empty owner");
    XrtExec *exec = xrt_exec_current();
    uint32_t tag = native_channel_try_recv(exec, receiver,
        xrt_channel_endpoint_string_plan(receiver, XRT_VALUE_RECEIVER_STRING), empty, source_id);
    xrt_exec_bridge(exec);
    return tag;
}

XRAY_API int64_t xrt_native_channel_capacity(XrtManagedHeader *endpoint, uint32_t source_id) {
    XrtExec *exec = xrt_exec_current();
    int64_t capacity = 0;
    (void)native_channel_status(exec, xrt_channel_capacity(endpoint, &capacity), source_id);
    xrt_exec_bridge(exec);
    return capacity;
}

XRAY_API bool xrt_native_channel_is_closed(XrtManagedHeader *endpoint, uint32_t source_id) {
    XrtExec *exec = xrt_exec_current();
    bool closed = false;
    (void)native_channel_status(exec, xrt_channel_is_closed(endpoint, &closed), source_id);
    xrt_exec_bridge(exec);
    return closed;
}

XRAY_API void xrt_native_channel_close(XrtManagedHeader *endpoint, uint32_t source_id) {
    XrtExec *exec = xrt_exec_current();
    (void)native_channel_status(exec, xrt_channel_close(endpoint), source_id);
    xrt_exec_bridge(exec);
}
