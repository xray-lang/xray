/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
/* Records a storage failure in exec; only the public entry leaves. */
static XrtStatus native_channel_status(XrtExec *exec, XrtManagedStatus status, uint32_t source_id) {
    return status == XRT_MANAGED_OK ? XRT_STATUS_OK : xrt_fail_managed(exec, status, source_id);
}

static XrtManagedStatus native_channel_plan(XrtBillingOwner *billing, XrtValueKind element, XrtValuePlan **empty) {
    size_t offset = 0;
    XrtValuePlanSpec spec = {.kind=element,.size=sizeof(int64_t),.alignment=_Alignof(int64_t)};
    if (element != XRT_VALUE_I64) {
        spec.size = sizeof(XrtManagedHeader *);
        spec.alignment = _Alignof(XrtManagedHeader *);
        spec.owned_count = 1;
        spec.owned_offsets = &offset;
    }
    return xrt_value_plan_new(billing, &spec, empty);
}

static XrtManagedStatus native_channel_types(struct XrtNativeValues *values, XrtBillingOwner *billing,
    const XrtChannelTypes **types) {
    XrtManagedStatus status = values->channels.ops ? XRT_MANAGED_OK : xrt_channel_types_init(billing, &values->channels);
    if (status == XRT_MANAGED_OK) *types = &values->channels;
    return status;
}

static XrtManagedStatus native_values_channel(XrtValueRoot *owner, XrtValueKind kind,
    const XrtChannelTypes **types, XrtValuePlan **element) {
    XRT_PROVEN(types && !*types && element && !*element && (kind == XRT_VALUE_I64 || kind == XRT_VALUE_STRING),
        "channel types are delivered into empty outputs for an i64 or String element");
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(owner, &billing);
    if (status != XRT_MANAGED_OK) return status;
    struct XrtNativeValues *values = owner->managed;
    XrtValuePlan **cached = kind == XRT_VALUE_STRING ? &values->channel_string : &values->channel_i64;
    if (!*cached) status = native_channel_plan(billing, kind, cached);
    if (status == XRT_MANAGED_OK) status = native_channel_types(values, billing, types);
    if (status == XRT_MANAGED_OK) *element = *cached;
    return status;
}

XR_FUNC XrtManagedStatus xrt_native_values_channel_i64(XrtValueRoot *owner,
    const XrtChannelTypes **types, XrtValuePlan **element) {
    return native_values_channel(owner, XRT_VALUE_I64, types, element);
}
static XrtManagedStatus native_channel_new(XrtValueRoot *owner, XrtValueKind kind, int64_t capacity,
    uint32_t source, XrtManagedHeader **sender, XrtManagedHeader **receiver) {
    XRT_PROVEN(owner && sender && !*sender && receiver && !*receiver && sender != receiver,
        "a channel pair is delivered into two distinct empty outputs");
    if (capacity < 0 || (uint64_t)capacity > UINT32_MAX) return XRT_MANAGED_BOUNDS;
    const XrtChannelTypes *types = NULL;
    XrtValuePlan *element = NULL, *owned = NULL;
    XrtManagedStatus status;
    if (kind == XRT_VALUE_ARRAY_U8) {
        XrtBillingOwner *billing = NULL;
        status = xrt_native_values_prepare(owner, &billing);
        if (status == XRT_MANAGED_OK) status = native_channel_types(owner->managed, billing, &types);
        if (status == XRT_MANAGED_OK) status = native_channel_plan(billing, kind, &owned);
        element = owned;
    } else status = native_values_channel(owner, kind, &types, &element);
    XrtChannelPair pair = {0};
    if (status == XRT_MANAGED_OK) status = xrt_channel_new(types, element, capacity, source, &pair);
    xrt_value_plan_drop(owned);
    if (status != XRT_MANAGED_OK) return status;
    *sender = pair.sender;
    *receiver = pair.receiver;
    return XRT_MANAGED_OK;
}

XRAY_API XrtManagedStatus xrt_native_channel_new_checked(int64_t capacity, XrtValueKind element, uint32_t source,
    XrtManagedHeader **sender, XrtManagedHeader **receiver) {
    return native_channel_new(xrt_value_root_active(), element, capacity, source, sender, receiver);
}

XRAY_API void xrt_native_channel_new(int64_t capacity, XrtValueKind element, XrtManagedHeader **sender,
    XrtManagedHeader **receiver, uint32_t source) {
    /* A failure leaves both ends empty and stays pending. */
    (void)native_channel_status(xrt_exec_current(),
        native_channel_new(xrt_value_root_current(source), element, capacity, source, sender, receiver), source);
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
    case XRT_CHANNEL_CLOSED:
        (void)xrt_channel_stream_end(exec, receiver, source_id);
        return 3;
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

XRAY_API uint32_t xrt_native_channel_array_u8_try_send(XrtManagedHeader *sender, XrtManagedHeader *value,
    uint32_t source) {
    XRT_PROVEN(xrt_backing_array_matches(value, XRT_BACKING_ARRAY_U8), "a byte channel sends only byte Arrays");
    XrtExec *exec = xrt_exec_current();
    XrtChannelResult result = XRT_CHANNEL_SENT;
    const XrtValuePlan *element = xrt_channel_endpoint_plan(sender, XRT_VALUE_SENDER_ARRAY_U8);
    (void)native_channel_status(exec, xrt_channel_try_send(sender, element, &value, &result), source);
    xrt_exec_bridge(exec);
    return native_channel_send_tag(result);
}

XRAY_API uint32_t xrt_native_channel_array_u8_try_recv(XrtManagedHeader *receiver, XrtManagedHeader **empty,
    uint32_t source) {
    XRT_PROVEN(empty && !*empty, "a byte receive lands in an empty owner");
    XrtExec *exec = xrt_exec_current();
    uint32_t tag = native_channel_try_recv(exec, receiver,
        xrt_channel_endpoint_plan(receiver, XRT_VALUE_RECEIVER_ARRAY_U8), empty, source);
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
