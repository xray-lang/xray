/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "os/os_net_connect.h"
#include "os/os_net_listener.h"
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_net_listener.h"
#include "runtime/native/xnative_values.h"
#include "shared/xnative_declaration.h"
#include "xray_native_values.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)

typedef struct ListenerProbe {
    XrtValueImagePlans *plans, *foreign_plans;
    unsigned polls, stop_at, openings;
    uint16_t port;
    bool armed;
} ListenerProbe;
static ListenerProbe *active;

XR_FUNC bool xr_test_os_listener_open(uint16_t port, int backlog, bool force_ipv4,
    xr_socket_t *descriptor, uint16_t *actual_port);

XR_FUNC bool xr_os_listener_open(uint16_t port, int backlog, bool force_ipv4,
    xr_socket_t *descriptor, uint16_t *actual_port) {
    bool opened = xr_test_os_listener_open(port, backlog, force_ipv4, descriptor, actual_port);
    if (active) {
        ++active->openings;
        if (opened) active->port = *actual_port;
    }
    return opened;
}

static const size_t listener_owner_offset = 0;
static const XrtValueImageType listener_types[] = {
    {.kind=XRT_VALUE_RECORD,.size=1,.alignment=1},
    {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,
        .element=1,.class_storage=XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE},
};
static const XrtValueImage listener_image = {.types=listener_types,.type_count=2,
    .owned_offsets=&listener_owner_offset,.owned_count=1};
static const size_t listener_offsets[] = {offsetof(XrtHostNullableOwner, owner), sizeof(XrtHostNullableOwner)};
static const XrtManagedFrameSpec listener_layout = {.slot_count=2,
    .payload_size=sizeof(XrtHostNullableOwner) + sizeof(void *),.payload_alignment=_Alignof(XrtHostNullableOwner),
    .owned_offsets=listener_offsets};

static bool request_current(void *context) {
    ListenerProbe *probe = context;
    return !probe->armed || ++probe->polls < probe->stop_at;
}

static void listener_invalid_homes(XrtBillingOwner *billing, XrtBoundClass binding) {
    XrtManagedRoot *foreign_root = NULL;
    XrtManagedFrame *foreign_frame = NULL;
    CHECK(xrt_managed_root_new(billing, &foreign_root) == XRT_MANAGED_OK);
    CHECK(xrt_managed_frame_enter_layout(foreign_root, &listener_layout, &foreign_frame) == XRT_MANAGED_OK);
    XrtHostNullableSlots foreign = {foreign_frame, 0, 1, 0, listener_offsets[1]};
    CHECK(xrt_listener_open(&foreign, binding, (XrtListenerOptions){.backlog=8,.force_ipv4=true}, 1) ==
        XRT_MANAGED_ARGUMENT);
    CHECK(xrt_managed_frame_leave(foreign_root, foreign_frame) == XRT_MANAGED_OK);
    CHECK(xrt_managed_root_destroy(&foreign_root) == XRT_MANAGED_OK);
}

static void listener_run(void *context) {
    ListenerProbe *probe = context;
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(xrt_value_root_current(1), &billing) == XRT_MANAGED_OK);
    CHECK(xrt_value_image_bind(billing, &listener_image, (XrtManagedLease){0}, &probe->plans) == XRT_MANAGED_OK);
    CHECK(xrt_value_image_bind(billing, &listener_image, (XrtManagedLease){0}, &probe->foreign_plans) == XRT_MANAGED_OK);
    XrtBoundClass binding = {0}, foreign = {0};
    CHECK(xrt_value_image_class(probe->plans, 2, &binding) == XRT_MANAGED_OK);
    CHECK(xrt_value_image_class(probe->foreign_plans, 2, &foreign) == XRT_MANAGED_OK);
    CHECK(binding.plan != foreign.plan);
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter_layout(root, &listener_layout, &frame) == XRT_MANAGED_OK);
    const XrtHostNullableSlots result = {frame, 0, 1, 0, listener_offsets[1]};
    const XrtListenerOptions options = {.backlog=8,.force_ipv4=true};
    XrtBoundClass mismatch = {.ops=binding.ops,.plan=foreign.plan};
    CHECK(xrt_listener_open(&result, mismatch, options, 1) == XRT_MANAGED_ARGUMENT);
    listener_invalid_homes(billing, binding);
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_listener_open(&result, binding, options, 1) == XRT_MANAGED_OOM && !probe->openings);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);

    probe->armed = probe->stop_at != 0;
    CHECK(xrt_listener_open(&result, binding, options, 1) == XRT_MANAGED_OK && !probe->armed);
    CHECK(probe->openings == 1 && probe->port && xrt_billing_finalizer_count(billing) == 1);
    XrtManagedHeader *owner = NULL;
    CHECK(xrt_managed_slot_borrow(frame, result.destination, &owner) == XRT_MANAGED_OK && owner);
    int64_t port;
    CHECK(xrt_listener_port(owner, foreign.plan, &port) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_listener_port(owner, binding.plan, &port) == XRT_MANAGED_OK && port == probe->port);
    CHECK(xrt_listener_close(owner, foreign.plan) == XRT_MANAGED_ARGUMENT && xrt_billing_finalizer_count(billing) == 1);
    CHECK(xrt_listener_close(owner, binding.plan) == XRT_MANAGED_OK && xrt_billing_finalizer_count(billing) == 0);
    CHECK(xrt_listener_close(owner, binding.plan) == XRT_MANAGED_OK && xrt_billing_finalizer_count(billing) == 0);
    CHECK(xrt_listener_port(owner, binding.plan, &port) == XRT_MANAGED_OK && port == probe->port);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
}

static void listener_run_probe(const XrtLocationOwner *locations, unsigned stop_at) {
    ListenerProbe probe = {.stop_at=stop_at};
    XrtValueRoot values = {0};
    XrtExecutionFailure failure = {0};
    XrtHostExecutionControl control = {.current=request_current,.context=&probe};
    CHECK(!active);
    active = &probe;
    const XrtExecutionStatus expected = stop_at ? XRT_EXECUTION_FAILURE : XRT_EXECUTION_COMPLETED;
    CHECK(xrt_run_embedded_owned_controlled(locations, &failure, listener_run, &probe, &values, &control) == expected);
    active = NULL;
    CHECK(xrt_value_root_empty(&values));
    if (stop_at)
        CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_CANCELLED);
    xrt_execution_failure_drop(&failure);
    xrt_value_image_drop(&probe.foreign_plans);
    xrt_value_image_drop(&probe.plans);
    CHECK(probe.polls == stop_at);
    CHECK(probe.openings == (stop_at == 0 || stop_at == 3 ? 1u : 0u));
    if (probe.port) {
        xr_socket_t descriptor = XR_INVALID_SOCKET;
        uint16_t port = 0;
        CHECK(xr_os_listener_open(probe.port, 8, true, &descriptor, &port) && probe.port == port);
        xr_os_connect_close(&descriptor);
    }
}

XR_FUNC void test_native_listener(const XrtLocationOwner *locations) {
    for (unsigned stop_at = 0; stop_at <= 3; ++stop_at)
        listener_run_probe(locations, stop_at);
}
