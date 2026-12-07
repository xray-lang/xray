/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "os/os_net_connect.h"
#include "os/os_net_listener.h"
#include "os/os_thread.h"
#include "os/os_time.h"
#include "runtime/native/xnative_connect.h"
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

typedef struct AcceptCompletionGate {
    xr_mutex_t lock;
    xr_cond_t changed;
    bool received, release;
} AcceptCompletionGate;
static _Atomic(AcceptCompletionGate *) accept_gate;

XR_FUNC XrOsAcceptResult xr_test_os_accept_await(const XrOsAcceptSource *, xr_mutex_t *,
    XrOsAcceptOperation *, uint64_t deadline, xr_socket_t *empty);

XR_FUNC XrOsAcceptResult xr_os_accept_await(const XrOsAcceptSource *source, xr_mutex_t *source_lock,
    XrOsAcceptOperation *operation, uint64_t deadline, xr_socket_t *empty) {
    XrOsAcceptResult result = xr_test_os_accept_await(source, source_lock, operation, deadline, empty);
    AcceptCompletionGate *gate = atomic_load_explicit(&accept_gate, memory_order_acquire);
    if (gate) {
        CHECK(result.status == XR_ACCEPT_OK && *empty != XR_INVALID_SOCKET);
        xr_mutex_lock(&gate->lock);
        gate->received = true;
        xr_cond_broadcast(&gate->changed);
        while (!gate->release)
            CHECK(xr_cond_wait_for_ns(&gate->changed, &gate->lock, UINT64_C(5000000000)));
        xr_mutex_unlock(&gate->lock);
    }
    return result;
}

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
    {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,
        .element=1,.class_storage=XR_NATIVE_DECLARATION_NET_CONN_STORAGE},
};
static const XrtValueImage listener_image = {.types=listener_types,.type_count=3,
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

#ifdef XR_OS_WINDOWS
typedef int ListenerLength;
#else
typedef socklen_t ListenerLength;
#endif

static xr_socket_t loopback_peer(bool ipv6, uint16_t port) {
    CHECK(xr_winsock_init() == 0);
    xr_socket_t peer = socket(ipv6 ? AF_INET6 : AF_INET, SOCK_STREAM, IPPROTO_TCP);
    CHECK(peer != XR_INVALID_SOCKET);
    struct sockaddr_in address4 = {.sin_family=AF_INET,.sin_port=htons(port),.sin_addr.s_addr=htonl(INADDR_LOOPBACK)};
    struct sockaddr_in6 address6 = {.sin6_family=AF_INET6,.sin6_port=htons(port)};
    CHECK(inet_pton(AF_INET6, "::1", &address6.sin6_addr) == 1);
    const struct sockaddr *address = ipv6 ? (const struct sockaddr *)&address6 : (const struct sockaddr *)&address4;
    ListenerLength size = (ListenerLength)(ipv6 ? sizeof(address6) : sizeof(address4));
    CHECK(connect(peer, address, size) == 0);
    return peer;
}

static bool ipv6_available(void) {
    CHECK(xr_winsock_init() == 0);
    xr_socket_t socket6 = socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
    if (socket6 == XR_INVALID_SOCKET) {
        xr_winsock_cleanup();
        return false;
    }
    struct sockaddr_in6 address = {.sin6_family=AF_INET6};
    CHECK(inet_pton(AF_INET6, "::1", &address.sin6_addr) == 1);
    bool bound = bind(socket6, (const struct sockaddr *)&address, (ListenerLength)sizeof(address)) == 0;
    xr_os_connect_close(&socket6);
    return bound;
}

static ssize_t receive_marker(xr_socket_t socket, uint8_t *marker) {
#ifdef XR_OS_WINDOWS
    fd_set ready;
    FD_ZERO(&ready);
    FD_SET(socket, &ready);
    struct timeval limit = {.tv_sec=2};
    CHECK(select(0, &ready, NULL, NULL, &limit) == 1);
#else
    struct pollfd ready = {.fd=socket,.events=POLLIN};
    CHECK(xr_os_connect_poll(&ready, 1, 2000) == 1);
#endif
    return xr_socket_recv(socket, marker, 1);
}

static void accept_check_options(xr_socket_t descriptor) {
#ifdef XR_OS_WINDOWS
    DWORD flags = 0;
    CHECK(GetHandleInformation((HANDLE)descriptor, &flags) && !(flags & HANDLE_FLAG_INHERIT));
#else
    int descriptor_flags = fcntl(descriptor, F_GETFD);
    int file_flags = fcntl(descriptor, F_GETFL);
    CHECK(descriptor_flags >= 0 && (descriptor_flags & FD_CLOEXEC));
    CHECK(file_flags >= 0 && (file_flags & O_NONBLOCK));
#endif
}

static void *drive_accept(void *context) {
    CHECK(!xrt_value_root_active());
    xrt_listener_accept_await(context);
    return NULL;
}

static void expect_accept(XrtListenerAccept *request, XrOsAcceptStatus expected, XrtManagedHeader **connection) {
    XrOsAcceptResult result = {0};
    CHECK(xrt_listener_accept_take(request, &result, connection) == XRT_MANAGED_OK);
    CHECK(result.status == expected && result.error == 0);
    CHECK((*connection != NULL) == (expected == XR_ACCEPT_OK));
}

static void take_in_foreign_root(void *context) {
    CHECK(xrt_native_managed_root(1));
    XrtManagedHeader *connection = NULL;
    XrOsAcceptResult result = {XR_ACCEPT_IO, 123};
    CHECK(xrt_listener_accept_take(context, &result, &connection) == XRT_MANAGED_ARGUMENT);
    CHECK(result.status == XR_ACCEPT_IO && result.error == 123 && !connection);
}

static void accept_exchange(const XrtLocationOwner *locations, XrtListenerAccept *request, xr_socket_t peer,
    XrtBoundClass connection, XrtBillingOwner *billing) {
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded(locations, &failure, take_in_foreign_root, request) == XRT_EXECUTION_COMPLETED);
    XrtManagedHeader *accepted = NULL;
    expect_accept(request, XR_ACCEPT_OK, &accepted);
    CHECK(xrt_billing_finalizer_count(billing) == 2);
    xr_socket_t descriptor = XR_INVALID_SOCKET;
    CHECK(xrt_connect_socket_borrow(accepted, connection.plan, &descriptor));
    accept_check_options(descriptor);
    uint8_t marker = 0xd3;
    CHECK(xr_socket_send(peer, &marker, 1) == 1);
    marker = 0;
    CHECK(receive_marker(descriptor, &marker) == 1 && marker == 0xd3);
    marker = 0x91;
    CHECK(xr_socket_send(descriptor, &marker, 1) == 1);
    marker = 0;
    CHECK(receive_marker(peer, &marker) == 1 && marker == 0x91);
    CHECK(xrt_connect_socket_close(accepted, connection.plan) == XRT_MANAGED_OK);
    CHECK(xrt_connect_socket_close(accepted, connection.plan) == XRT_MANAGED_OK);
    CHECK(receive_marker(peer, &marker) == 0);
    CHECK(xrt_billing_finalizer_count(billing) == 1);
    xrt_managed_drop(accepted);
    xr_os_connect_close(&peer);
}

static void accept_waits(XrtManagedHeader *listener, XrtBoundClass binding, XrtBoundClass connection) {
    XrtListenerAccept first = {0}, second = {0};
    XrtManagedHeader *absent = NULL;
    CHECK(xrt_listener_accept_start(listener, binding.plan, connection, 1, &first) == XRT_MANAGED_OK);
    expect_accept(&first, XR_ACCEPT_TIMEOUT, &absent);
    CHECK(xrt_listener_accept_start(listener, binding.plan, connection, 0, &first) == XRT_MANAGED_OK &&
        first.result.status == XR_ACCEPT_PENDING);
    /* Set the short test deadline only after admission, before any worker
     * can run. This exercises the provider timeout even on a busy host. */
    first.deadline_ms = xr_time_monotonic_ms() + 40;
    xrt_listener_accept_await(&first);
    expect_accept(&first, XR_ACCEPT_TIMEOUT, &absent);

    const uint64_t deadline = xr_time_monotonic_ms() + 2000;
    CHECK(xrt_listener_accept_start(listener, binding.plan, connection, deadline, &first) == XRT_MANAGED_OK &&
        first.result.status == XR_ACCEPT_PENDING);
    CHECK(xrt_listener_accept_start(listener, binding.plan, connection, deadline, &second) == XRT_MANAGED_OK &&
        second.result.status == XR_ACCEPT_PENDING);
    xr_thread_t waiter;
    CHECK(xr_thread_create(&waiter, drive_accept, &first));
    xrt_listener_accept_cancel(&first);
    xrt_listener_accept_cancel(&first);
    CHECK(xr_thread_join(waiter, NULL) == 0);
    expect_accept(&first, XR_ACCEPT_CANCELLED, &absent);
    /* Dropping a pending lease must drain it without closing its listener. */
    xrt_listener_accept_drop(&second);
}

static void accept_close_waits(XrtManagedHeader *listener, XrtBoundClass binding, XrtBoundClass connection,
    XrtBillingOwner *billing, uint16_t port) {
    XrtListenerAccept first = {0}, second = {0}, after = {0};
    XrtManagedHeader *absent = NULL;
    CHECK(xrt_listener_accept_start(listener, binding.plan, connection, 0, &first) == XRT_MANAGED_OK &&
        first.result.status == XR_ACCEPT_PENDING);
    CHECK(xrt_listener_accept_start(listener, binding.plan, connection, 0, &second) == XRT_MANAGED_OK &&
        second.result.status == XR_ACCEPT_PENDING);
    CHECK(xrt_listener_close(listener, binding.plan) == XRT_MANAGED_OK);
    CHECK(xrt_listener_close(listener, binding.plan) == XRT_MANAGED_OK);
    CHECK(xrt_billing_finalizer_count(billing) == 1);
    CHECK(xrt_listener_accept_start(listener, binding.plan, connection, 0, &after) == XRT_MANAGED_OK);
    expect_accept(&after, XR_ACCEPT_CLOSED, &absent);
    xrt_listener_accept_await(&first);
    expect_accept(&first, XR_ACCEPT_CLOSED, &absent);
    CHECK(xrt_billing_finalizer_count(billing) == 1);
    xrt_listener_accept_await(&second);
    expect_accept(&second, XR_ACCEPT_CLOSED, &absent);
    CHECK(xrt_billing_finalizer_count(billing) == 0);

    xr_socket_t descriptor = XR_INVALID_SOCKET;
    uint16_t rebound = 0;
    CHECK(xr_os_listener_open(port, 8, true, &descriptor, &rebound) && rebound == port);
    xr_os_connect_close(&descriptor);
}

static void accept_cancel_completed(XrtManagedHeader *listener, XrtBoundClass binding, XrtBoundClass connection,
    XrtBillingOwner *billing, bool ipv6, uint16_t port) {
    XrtListenerAccept request = {0};
    CHECK(xrt_listener_accept_start(listener, binding.plan, connection, xr_time_monotonic_ms() + 3000,
        &request) == XRT_MANAGED_OK && request.result.status == XR_ACCEPT_PENDING);
    AcceptCompletionGate gate = {0};
    xr_mutex_init(&gate.lock);
    xr_cond_init(&gate.changed);
    atomic_store_explicit(&accept_gate, &gate, memory_order_release);
    xr_thread_t worker;
    CHECK(xr_thread_create(&worker, drive_accept, &request));
    xr_socket_t peer = loopback_peer(ipv6, port);
    xr_mutex_lock(&gate.lock);
    while (!gate.received)
        CHECK(xr_cond_wait_for_ns(&gate.changed, &gate.lock, UINT64_C(5000000000)));
    xrt_listener_accept_cancel(&request);
    gate.release = true;
    xr_cond_broadcast(&gate.changed);
    xr_mutex_unlock(&gate.lock);
    CHECK(xr_thread_join(worker, NULL) == 0);
    atomic_store_explicit(&accept_gate, NULL, memory_order_release);
    xr_cond_destroy(&gate.changed);
    xr_mutex_destroy(&gate.lock);

    XrtManagedHeader *absent = NULL;
    expect_accept(&request, XR_ACCEPT_CANCELLED, &absent);
    CHECK(xrt_billing_finalizer_count(billing) == 1);
    uint8_t marker;
    CHECK(receive_marker(peer, &marker) == 0);
    xr_os_connect_close(&peer);
}

static void accept_pair(XrtManagedHeader *listener, XrtBoundClass binding, XrtBoundClass connection,
    XrtBillingOwner *billing, bool ipv6, uint16_t port) {
    XrtListenerAccept requests[2] = {0};
    xr_thread_t workers[2];
    xr_socket_t peers[2];
    for (size_t i = 0; i < 2; ++i) {
        CHECK(xrt_listener_accept_start(listener, binding.plan, connection, 0, &requests[i]) == XRT_MANAGED_OK &&
            requests[i].result.status == XR_ACCEPT_PENDING);
    }
    for (size_t i = 0; i < 2; ++i) {
        peers[i] = loopback_peer(ipv6, port);
        const uint8_t marker = (uint8_t)i;
        CHECK(xr_socket_send(peers[i], &marker, 1) == 1);
    }
    for (size_t i = 0; i < 2; ++i) {
        requests[i].deadline_ms = xr_time_monotonic_ms() + 5000;
        CHECK(xr_thread_create(&workers[i], drive_accept, &requests[i]));
    }
    unsigned seen = 0;
    for (size_t i = 0; i < 2; ++i) {
        CHECK(xr_thread_join(workers[i], NULL) == 0);
        XrtManagedHeader *accepted = NULL;
        expect_accept(&requests[i], XR_ACCEPT_OK, &accepted);
        xr_socket_t descriptor = XR_INVALID_SOCKET;
        CHECK(xrt_connect_socket_borrow(accepted, connection.plan, &descriptor));
        uint8_t marker = 255;
        CHECK(receive_marker(descriptor, &marker) == 1 && marker < 2);
        const unsigned bit = 1u << marker;
        CHECK(!(seen & bit));
        seen |= bit;
        xrt_managed_drop(accepted);
    }
    CHECK(seen == 3 && xrt_billing_finalizer_count(billing) == 1);
    for (size_t i = 0; i < 2; ++i) {
        uint8_t marker;
        CHECK(receive_marker(peers[i], &marker) == 0);
        xr_os_connect_close(&peers[i]);
    }
}

static void accept_run(void *context) {
    const XrtLocationOwner *locations = context;
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(xrt_value_root_current(1), &billing) == XRT_MANAGED_OK);
    XrtValueImagePlans *plans = NULL, *other_plans = NULL;
    CHECK(xrt_value_image_bind(billing, &listener_image, (XrtManagedLease){0}, &plans) == XRT_MANAGED_OK);
    CHECK(xrt_value_image_bind(billing, &listener_image, (XrtManagedLease){0}, &other_plans) == XRT_MANAGED_OK);
    XrtBoundClass binding = {0}, connection = {0}, other_listener = {0}, other_connection = {0};
    CHECK(xrt_value_image_class(plans, 2, &binding) == XRT_MANAGED_OK);
    CHECK(xrt_value_image_class(plans, 3, &connection) == XRT_MANAGED_OK);
    CHECK(xrt_value_image_class(other_plans, 2, &other_listener) == XRT_MANAGED_OK);
    CHECK(xrt_value_image_class(other_plans, 3, &other_connection) == XRT_MANAGED_OK);
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter_layout(root, &listener_layout, &frame) == XRT_MANAGED_OK);
    const XrtHostNullableSlots result = {frame, 0, 1, 0, listener_offsets[1]};

    bool ipv6 = false;
    do {
        const XrtListenerOptions options = {.backlog=8,.force_ipv4=!ipv6};
        CHECK(xrt_listener_open(&result, binding, options, 1) == XRT_MANAGED_OK);
        XrtManagedHeader *listener = NULL;
        CHECK(xrt_managed_slot_borrow(frame, result.destination, &listener) == XRT_MANAGED_OK && listener);
        int64_t port = 0;
        CHECK(xrt_listener_port(listener, binding.plan, &port) == XRT_MANAGED_OK && port > 0 && port <= UINT16_MAX);
        XrtListenerAccept request = {0};
        XrtBoundClass mismatch = {.ops=connection.ops,.plan=other_connection.plan};
        CHECK(xrt_listener_accept_start(listener, other_listener.plan, connection, 0, &request) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_listener_accept_start(listener, binding.plan, binding, 0, &request) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_listener_accept_start(listener, binding.plan, mismatch, 0, &request) == XRT_MANAGED_ARGUMENT);
        xrt_billing_owner_fail_after(billing, 0);
        CHECK(xrt_listener_accept_start(listener, binding.plan, connection, 0, &request) == XRT_MANAGED_OOM);
        xrt_billing_owner_fail_after(billing, SIZE_MAX);
        CHECK(request.result.status == XR_ACCEPT_UNUSED && !request.listener);
        accept_waits(listener, binding, connection);
        accept_cancel_completed(listener, binding, connection, billing, ipv6, (uint16_t)port);
        accept_pair(listener, binding, connection, billing, ipv6, (uint16_t)port);

        CHECK(xrt_listener_accept_start(listener, binding.plan, connection, xr_time_monotonic_ms() + 2000,
            &request) == XRT_MANAGED_OK && request.result.status == XR_ACCEPT_PENDING);
        xr_thread_t worker;
        CHECK(xr_thread_create(&worker, drive_accept, &request));
        xr_socket_t peer = loopback_peer(ipv6, (uint16_t)port);
        CHECK(xr_thread_join(worker, NULL) == 0);
        accept_exchange(locations, &request, peer, connection, billing);
        CHECK(xrt_listener_close(listener, binding.plan) == XRT_MANAGED_OK);
        CHECK(xrt_billing_finalizer_count(billing) == 0);
        if (ipv6) break;
        ipv6 = ipv6_available();
    } while (ipv6);

    const XrtListenerOptions options = {.backlog=8,.force_ipv4=true};
    CHECK(xrt_listener_open(&result, binding, options, 1) == XRT_MANAGED_OK);
    XrtManagedHeader *listener = NULL;
    int64_t port = 0;
    CHECK(xrt_managed_slot_borrow(frame, result.destination, &listener) == XRT_MANAGED_OK && listener);
    CHECK(xrt_listener_port(listener, binding.plan, &port) == XRT_MANAGED_OK && port > 0 && port <= UINT16_MAX);
    accept_close_waits(listener, binding, connection, billing, (uint16_t)port);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
    xrt_value_image_drop(&other_plans);
    xrt_value_image_drop(&plans);
}

XR_FUNC void test_native_listener(const XrtLocationOwner *locations) {
    for (unsigned stop_at = 0; stop_at <= 3; ++stop_at)
        listener_run_probe(locations, stop_at);
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded(locations, &failure, accept_run, (void *)locations) == XRT_EXECUTION_COMPLETED);
}
