/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XNATIVE_CHANNEL_H
#define XNATIVE_CHANNEL_H
#include "xnative_value_plan.h"

typedef struct XrtChannelTypes {
    XrtBillingOwner *billing;
    XrtManagedOps *ops;
} XrtChannelTypes;

typedef struct XrtChannelPair {
    XrtManagedHeader *sender, *receiver;
} XrtChannelPair;

typedef enum XrtChannelResult {
    XRT_CHANNEL_SENT, XRT_CHANNEL_VALUE, XRT_CHANNEL_FULL, XRT_CHANNEL_EMPTY,
    XRT_CHANNEL_CLOSED, XRT_CHANNEL_NO_RECEIVERS
} XrtChannelResult;

/* Prepare endpoint metadata once per execution. A pair owns two independent
 * managed references; ordinary managed copies/drops implement endpoint aliasing. */
XR_FUNC XrtManagedStatus xrt_channel_types_init(XrtBillingOwner *, XrtChannelTypes *empty);
XR_FUNC void xrt_channel_types_drop(XrtChannelTypes *);
XR_FUNC XrtManagedStatus xrt_channel_new(const XrtChannelTypes *, XrtValuePlan *element,
    int64_t capacity, XrtChannelPair *empty);
XR_FUNC XrtManagedStatus xrt_channel_close(XrtManagedHeader *endpoint);
XR_FUNC XrtManagedStatus xrt_channel_is_closed(XrtManagedHeader *endpoint, bool *closed);
XR_FUNC XrtManagedStatus xrt_channel_capacity(XrtManagedHeader *endpoint, int64_t *capacity);

/* The caller has a real typed value (or empty destination) for the same
 * element plan. NO_RECEIVERS is distinct from sending on a closed sender. */
XR_FUNC XrtManagedStatus xrt_channel_try_send(XrtManagedHeader *sender,
    const XrtValuePlan *element, const void *value, XrtChannelResult *);
XR_FUNC XrtManagedStatus xrt_channel_try_recv(XrtManagedHeader *receiver,
    const XrtValuePlan *element, void *empty, XrtChannelResult *);
typedef enum XrtChannelArmKind {
    XRT_CHANNEL_ARM_RECEIVE, XRT_CHANNEL_ARM_SEND, XRT_CHANNEL_ARM_CLOSED
} XrtChannelArmKind;

typedef struct XrtChannelArm {
    XrtChannelArmKind kind;
    XrtManagedHeader *endpoint;
    const XrtValuePlan *element;
    const void *message;
} XrtChannelArm;
typedef struct XrtChannelSelection XrtChannelSelection;
typedef enum XrtChannelChoice {
    XRT_CHANNEL_PENDING, XRT_CHANNEL_REROLL, XRT_CHANNEL_SELECTED, XRT_CHANNEL_DEFAULT,
    XRT_CHANNEL_TIMEOUT, XRT_CHANNEL_IMPOSSIBLE
} XrtChannelChoice;
typedef enum XrtChannelFallback {
    XRT_CHANNEL_WAIT, XRT_CHANNEL_OTHERWISE, XRT_CHANNEL_AFTER
} XrtChannelFallback;
typedef struct XrtChannelWinner {
    XrtChannelChoice choice;
    uint32_t arm;
    XrtChannelResult result;
} XrtChannelWinner;

/* Preparation owns the endpoints and send messages. Polling takes a joint
 * snapshot and commits at most one arm. Entropy must be uniform; REROLL
 * requests another draw. The timer owner supplies due against its deadline.
 * A received value remains owned until take or selection drop. */
XR_FUNC XrtManagedStatus xrt_channel_select_new(XrtBillingOwner *, const XrtChannelArm *,
    uint32_t count, XrtChannelFallback, XrtChannelSelection **empty);
XR_FUNC XrtManagedStatus xrt_channel_select_poll(XrtChannelSelection *, uint64_t entropy,
    bool due, XrtChannelWinner *);
XR_FUNC XrtManagedStatus xrt_channel_select_take(XrtChannelSelection *, const XrtValuePlan *, void *empty);
XR_FUNC void xrt_channel_select_drop(XrtChannelSelection *);
#endif
