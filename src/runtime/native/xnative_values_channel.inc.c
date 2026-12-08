/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
static void native_channel_check(XrtManagedStatus status, uint32_t source_id) {
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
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
    if (!types || *types || !element || *element || (kind != XRT_VALUE_I64 && kind != XRT_VALUE_STRING))
        return XRT_MANAGED_ARGUMENT;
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
static XrtManagedStatus native_channel_new(XrtValueRoot *owner, XrtManagedFrame *frame,
    size_t first_owner, XrtValueKind kind, int64_t capacity, uint32_t source) {
    if (!owner || first_owner == SIZE_MAX) return XRT_MANAGED_ARGUMENT;
    XrtManagedSlotLocation sender = {0}, receiver = {0};
    XrtManagedStatus status = xrt_managed_slot_location(frame, first_owner, &sender);
    if (status == XRT_MANAGED_OK) status = xrt_managed_slot_location(frame, first_owner + 1, &receiver);
    if (status != XRT_MANAGED_OK) return status;
    if (!sender.busy || sender.busy != receiver.busy || *sender.busy ||
        !sender.owner || !receiver.owner || sender.owner == receiver.owner ||
        !sender.pending || !receiver.pending || sender.pending->value || sender.pending->allocation_bytes ||
        receiver.pending->value || receiver.pending->allocation_bytes) return XRT_MANAGED_ARGUMENT;
    if (capacity < 0 || (uint64_t)capacity > UINT32_MAX) return XRT_MANAGED_BOUNDS;

    const XrtChannelTypes *types = NULL;
    XrtValuePlan *element = NULL, *owned = NULL;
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
    size_t first_owner, int64_t capacity, XrtValueKind element, uint32_t source) {
    return native_channel_new(xrt_value_root_active(), frame, first_owner, element, capacity, source);
}

XRAY_API void xrt_native_channel_new(XrtManagedFrame *frame, size_t first_owner, int64_t capacity, XrtValueKind element,
    uint32_t source) {
    native_channel_check(native_channel_new(xrt_value_root_current(source), frame, first_owner, element, capacity, source), source);
}

/* The governed SendResult and Recv declarations both place success at zero,
 * the nonblocking miss at one and Closed at three. */
static uint32_t native_channel_send_tag(XrtChannelResult result, uint32_t source_id) {
    switch (result) {
    case XRT_CHANNEL_SENT: return 0;
    case XRT_CHANNEL_FULL: return 1;
    case XRT_CHANNEL_CLOSED: case XRT_CHANNEL_NO_RECEIVERS: return 3;
    default: xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source_id);
    }
}

static uint32_t native_channel_try_recv(XrtManagedHeader *receiver, const XrtValuePlan *plan,
    void *empty, uint32_t source_id) {
    XrtChannelResult result;
    native_channel_check(xrt_channel_try_recv(receiver, plan, empty, &result), source_id);
    switch (result) {
    case XRT_CHANNEL_VALUE: return 0;
    case XRT_CHANNEL_EMPTY: return 1;
    case XRT_CHANNEL_CLOSED:
        xrt_channel_stream_end(receiver, source_id);
        return 3;
    default: xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source_id);
    }
}

XRAY_API uint32_t xrt_native_channel_i64_try_send(XrtManagedHeader *sender, int64_t value, uint32_t source_id) {
    XrtChannelResult result;
    const XrtValuePlan *plan = xrt_channel_endpoint_i64_plan(sender, XRT_VALUE_SENDER_I64);
    native_channel_check(xrt_channel_try_send(sender, plan, &value, &result), source_id);
    return native_channel_send_tag(result, source_id);
}

XRAY_API uint32_t xrt_native_channel_i64_try_recv(XrtManagedHeader *receiver, int64_t *value, uint32_t source_id) {
    return native_channel_try_recv(receiver, xrt_channel_endpoint_i64_plan(receiver, XRT_VALUE_RECEIVER_I64), value, source_id);
}

XRAY_API uint32_t xrt_native_channel_string_try_send(XrtManagedHeader *sender, XrtManagedHeader *value, uint32_t source_id) {
    if (!xrt_backing_string_matches(value)) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source_id);
    XrtChannelResult result;
    native_channel_check(xrt_channel_try_send_string(sender, value, &result), source_id);
    return native_channel_send_tag(result, source_id);
}

XRAY_API uint32_t xrt_native_channel_string_try_recv(XrtManagedHeader *receiver, XrtManagedHeader **empty, uint32_t source_id) {
    if (!empty || *empty) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source_id);
    return native_channel_try_recv(receiver, xrt_channel_endpoint_string_plan(receiver, XRT_VALUE_RECEIVER_STRING), empty, source_id);
}

XRAY_API uint32_t xrt_native_channel_array_u8_try_send(XrtManagedHeader *sender, XrtManagedHeader *value,
    uint32_t source) {
    if (!xrt_backing_array_matches(value, XRT_BACKING_ARRAY_U8)) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    const XrtValuePlan *element = xrt_channel_endpoint_plan(sender, XRT_VALUE_SENDER_ARRAY_U8);
    XrtChannelResult result;
    native_channel_check(xrt_channel_try_send(sender, element, &value, &result), source);
    return native_channel_send_tag(result, source);
}

XRAY_API uint32_t xrt_native_channel_array_u8_try_recv(XrtManagedHeader *receiver, XrtManagedHeader **empty,
    uint32_t source) {
    if (!empty || *empty) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    const XrtValuePlan *element = xrt_channel_endpoint_plan(receiver, XRT_VALUE_RECEIVER_ARRAY_U8);
    return native_channel_try_recv(receiver, element, empty, source);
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
