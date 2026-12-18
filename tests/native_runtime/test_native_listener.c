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
#include "runtime/native/xnative_array_backing.h"
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_net_listener.h"
#include "runtime/native/xnative_net_read.h"
#include "runtime/native/xnative_task_record.h"
#include "runtime/native/xnative_values.h"
#include "shared/xnative_declaration.h"
#include "shared/xnet_error.h"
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
static _Atomic(bool) accept_poller_failure;
enum { ACCEPT_TEST_POLL_ERROR = 1733 };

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

XR_FUNC XrOsAcceptResult xr_test_os_accept_poller_wait(XrOsAcceptPoller *, const XrOsAcceptKey *,
    size_t count, int delay, uint32_t *ready);

XR_FUNC XrOsAcceptResult xr_os_accept_poller_wait(XrOsAcceptPoller *poller, const XrOsAcceptKey *keys,
    size_t count, int delay, uint32_t *ready) {
    if (count && atomic_exchange_explicit(&accept_poller_failure, false, memory_order_acq_rel)) {
        *ready = 0;
        return (XrOsAcceptResult){XR_ACCEPT_IO, ACCEPT_TEST_POLL_ERROR};
    }
    return xr_test_os_accept_poller_wait(poller, keys, count, delay, ready);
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
    XrtBillingOwner *unrelated = NULL;
    XrtBoundClass foreign_budget = {.plan=binding.plan};
    CHECK(xrt_billing_owner_new(NULL, SIZE_MAX, &unrelated) == XRT_MANAGED_OK);
    CHECK(xrt_class_backing_bind(unrelated, foreign_budget.plan, &foreign_budget.ops) == XRT_MANAGED_OK);
    CHECK(xrt_listener_open(&result, foreign_budget, options, 1) == XRT_MANAGED_ARGUMENT && !probe->openings);
    xrt_managed_ops_drop(foreign_budget.ops);
    xrt_billing_owner_drop(unrelated);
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

static void expect_listener_result(const XrtManagedHeader *listener, const XrtValuePlan *plan,
    XrOsAcceptStatus status, int error) {
    XrOsAcceptResult observed = {0};
    CHECK(xrt_listener_last_result(listener, plan, &observed) == XRT_MANAGED_OK);
    CHECK(observed.status == status && observed.error == error);
    int64_t raw = -1;
    CHECK(xrt_listener_last_errno(listener, plan, &raw) == XRT_MANAGED_OK && raw == error);
}

static void expect_listener_code(const XrtManagedHeader *listener, const XrtValuePlan *plan,
    XrNetErrorKind expected) {
    int64_t code = -1;
    CHECK(xrt_listener_last_code(listener, plan, &code) == XRT_MANAGED_OK);
    CHECK(code == expected);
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
    expect_listener_result(listener, binding.plan, XR_ACCEPT_UNUSED, 0);
    CHECK(xrt_listener_accept_start(listener, binding.plan, connection, 1, &first) == XRT_MANAGED_OK);
    expect_listener_result(listener, binding.plan, XR_ACCEPT_TIMEOUT, 0);
    expect_accept(&first, XR_ACCEPT_TIMEOUT, &absent);
    CHECK(xrt_listener_accept_start(listener, binding.plan, connection, 0, &first) == XRT_MANAGED_OK &&
        first.result.status == XR_ACCEPT_PENDING);
    expect_listener_result(listener, binding.plan, XR_ACCEPT_TIMEOUT, 0);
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
    /* Either accept may release its listener pin on the provider thread. */
    CHECK(xr_signed_rc_read(&listener->references) <= -3);
    xr_thread_t waiter;
    CHECK(xr_thread_create(&waiter, drive_accept, &first));
    xrt_listener_accept_cancel(&first);
    xrt_listener_accept_cancel(&first);
    CHECK(xr_thread_join(waiter, NULL) == 0);
    expect_accept(&first, XR_ACCEPT_CANCELLED, &absent);
    expect_listener_result(listener, binding.plan, XR_ACCEPT_CANCELLED, 0);
    expect_listener_code(listener, binding.plan, XR_NETERR_CANCELLED);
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
    expect_listener_result(listener, binding.plan, XR_ACCEPT_UNUSED, 0);
    CHECK(xrt_billing_finalizer_count(billing) == 1);
    CHECK(xrt_listener_accept_start(listener, binding.plan, connection, 0, &after) == XRT_MANAGED_OK);
    expect_accept(&after, XR_ACCEPT_CLOSED, &absent);
    expect_listener_result(listener, binding.plan, XR_ACCEPT_CLOSED, 0);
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
        XrOsAcceptResult rejected_result = {XR_ACCEPT_IO, 123};
        CHECK(xrt_listener_last_result(listener, other_listener.plan, &rejected_result) == XRT_MANAGED_ARGUMENT);
        CHECK(rejected_result.status == XR_ACCEPT_IO && rejected_result.error == 123);
        CHECK(xrt_listener_accept_start(listener, other_listener.plan, connection, 0, &request) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_listener_accept_start(listener, binding.plan, binding, 0, &request) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_listener_accept_start(listener, binding.plan, mismatch, 0, &request) == XRT_MANAGED_ARGUMENT);
        xrt_billing_owner_fail_after(billing, 0);
        CHECK(xrt_listener_accept_start(listener, binding.plan, connection, 0, &request) == XRT_MANAGED_OOM);
        xrt_billing_owner_fail_after(billing, SIZE_MAX);
        CHECK(request.result.status == XR_ACCEPT_UNUSED && !request.listener);
        /* An allocation failure never submitted a provider pin. Preparing
         * the listener graph must also leave the caller's local count alone. */
        CHECK(xr_signed_rc_read(&listener->references) == 1);
        XrtManagedPublication publication = {.billing=billing};
        CHECK(xrt_managed_publication_add(&publication, listener) == XRT_MANAGED_OK);
        xrt_managed_publication_discard(&publication);
        CHECK(xr_signed_rc_read(&listener->references) == 1);
        accept_waits(listener, binding, connection);
        accept_cancel_completed(listener, binding, connection, billing, ipv6, (uint16_t)port);
        accept_pair(listener, binding, connection, billing, ipv6, (uint16_t)port);
        expect_listener_result(listener, binding.plan, XR_ACCEPT_OK, 0);

        CHECK(xrt_listener_accept_start(listener, binding.plan, connection, xr_time_monotonic_ms() + 2000,
            &request) == XRT_MANAGED_OK && request.result.status == XR_ACCEPT_PENDING);
        xr_thread_t worker;
        CHECK(xr_thread_create(&worker, drive_accept, &request));
        xr_socket_t peer = loopback_peer(ipv6, (uint16_t)port);
        CHECK(xr_thread_join(worker, NULL) == 0);
        accept_exchange(locations, &request, peer, connection, billing);
        CHECK(xrt_listener_close(listener, binding.plan) == XRT_MANAGED_OK);
        expect_listener_result(listener, binding.plan, XR_ACCEPT_OK, 0);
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

enum { SCHEDULED_ACCEPT_COUNT = XR_OS_ACCEPT_BATCH + 2 };
typedef enum AcceptTaskMode {
    ACCEPT_TASK_PEER, ACCEPT_TASK_CANCEL, ACCEPT_TASK_CLOSE, ACCEPT_TASK_TIMEOUT, ACCEPT_TASK_IO
} AcceptTaskMode;
typedef struct AcceptTaskBatch AcceptTaskBatch;
typedef struct AcceptTaskProbe {
    AcceptTaskBatch *batch;
    AcceptTaskMode mode;
    XrtTaskHandle task;
    XrtManagedRoot *root;
    XrtManagedFrame *frame, *owned;
    const XrtManagedHeader *sentinel;
    XrtAcceptWait wait;
} AcceptTaskProbe;

struct AcceptTaskBatch {
    XrtScheduler *scheduler;
    XrtManagedHeader *listener, *published_alias;
    XrtBoundClass binding, connection;
    AcceptTaskProbe tasks[SCHEDULED_ACCEPT_COUNT];
    xr_mutex_t lock;
    xr_cond_t changed;
    size_t count, submitted;
    uint16_t port;
    bool ipv6;
};

static void accept_task_drop(void *context) {
    AcceptTaskProbe *probe = context;
    xrt_native_accept_drop(&probe->wait);
    if (probe->owned) CHECK(xrt_managed_frame_discard(&probe->owned) == XRT_MANAGED_OK);
    else CHECK(xrt_managed_frame_leave(probe->root, probe->frame) == XRT_MANAGED_OK);
    probe->frame = NULL;
}

static void *accept_task_row(XrtManagedFrame *frame) {
    size_t bytes = 0;
    void *row = NULL;
    CHECK(xrt_managed_frame_payload(frame, &row, &bytes) == XRT_MANAGED_OK &&
        bytes == listener_layout.payload_size);
    return row;
}

static XrtTaskStep accept_task_resume(void *context, XrtTaskResult ready) {
    AcceptTaskProbe *probe = context;
    XrtManagedFrameLocations locations = {0};
    CHECK(xrt_managed_frame_resume(probe->root, &probe->owned, &locations) == XRT_MANAGED_OK);
    XrtHostNullableOwner *result = accept_task_row(probe->frame);
    if (probe->mode == ACCEPT_TASK_CANCEL) {
        CHECK(ready.kind == XRT_TASK_CANCELLED && ready.source_id == 1 && !ready.cancel_scope);
        CHECK(result->present == 1 && result->owner == probe->sentinel && probe->wait.request);
        return (XrtTaskStep){.result=ready};
    }
    CHECK(ready.kind == XRT_TASK_VALUE && !result->present && !result->owner);
    XrOsAcceptResult accepted = {0};
    CHECK(xrt_native_accept_finish(&probe->wait, &accepted) == XRT_MANAGED_OK && !probe->wait.request);
    if (probe->mode == ACCEPT_TASK_PEER) {
        CHECK(accepted.status == XR_ACCEPT_OK && result->present && result->owner);
        const XrtValuePlan *plan = probe->batch->connection.plan;
        xr_socket_t socket = XR_INVALID_SOCKET;
        CHECK(xrt_connect_socket_borrow(result->owner, plan, &socket));
        uint8_t marker = 0;
        CHECK(receive_marker(socket, &marker) == 1 && marker == 0x41);
        marker = 0x72;
        CHECK(xr_socket_send(socket, &marker, 1) == 1);
    } else if (probe->mode == ACCEPT_TASK_IO) {
        CHECK(accepted.status == XR_ACCEPT_IO && accepted.error == ACCEPT_TEST_POLL_ERROR &&
            !result->present && !result->owner);
        expect_listener_result(probe->batch->listener, probe->batch->binding.plan, XR_ACCEPT_IO,
            ACCEPT_TEST_POLL_ERROR);
        expect_listener_code(probe->batch->listener, probe->batch->binding.plan, XR_NETERR_IO);
    } else {
        CHECK(accepted.status == (probe->mode == ACCEPT_TASK_CLOSE ? XR_ACCEPT_CLOSED : XR_ACCEPT_TIMEOUT) &&
            !result->present && !result->owner);
    }
    return (XrtTaskStep){0};
}

static XrtTaskStep accept_task_begin(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    AcceptTaskProbe *probe = context;
    AcceptTaskBatch *batch = probe->batch;
    CHECK(!count);
    probe->root = xrt_native_managed_root(1);
    CHECK(xrt_managed_frame_enter_layout(probe->root, &listener_layout, &probe->frame) == XRT_MANAGED_OK);
    const XrtNativeAcceptCall call = {.listener=batch->listener,.listener_plan=batch->binding.plan,
        .connection=batch->connection,.output={probe->frame,0,1,0,listener_offsets[1]},
        .deadline_ms=probe->mode == ACCEPT_TASK_TIMEOUT ? xr_time_monotonic_ms() + 250 : 0};
    if (probe->mode == ACCEPT_TASK_CANCEL) {
        XrtManagedHeader *sentinel = NULL;
        XrtHostNullablePlaces places;
        CHECK(xrt_host_nullable_prepare(&call.output, probe->root, &places) == XRT_MANAGED_OK);
        CHECK(xrt_connect_socket_prepare(batch->connection, &sentinel) == XRT_MANAGED_OK);
        probe->sentinel = sentinel;
        CHECK(xrt_managed_slot_adopt(probe->frame, 1, &sentinel) == XRT_MANAGED_OK && !sentinel);
        CHECK(xrt_host_nullable_publish(&places, true) == XRT_MANAGED_OK);
    }
    if (probe == batch->tasks) {
        XrtBillingOwner *billing = NULL;
        CHECK(xrt_native_values_prepare(xrt_value_root_current(1), &billing) == XRT_MANAGED_OK);
        XrOsAcceptResult sentinel = {XR_ACCEPT_IO, 233};
        XrtBillingOwner *unrelated = NULL;
        XrtNativeAcceptCall foreign = call;
        foreign.connection.ops = NULL;
        CHECK(xrt_billing_owner_new(NULL, SIZE_MAX, &unrelated) == XRT_MANAGED_OK);
        CHECK(xrt_class_backing_bind(unrelated, foreign.connection.plan, &foreign.connection.ops) == XRT_MANAGED_OK);
        XrtListenerAccept rejected = {0};
        CHECK(xrt_listener_accept_start(foreign.listener, foreign.listener_plan, foreign.connection,
            0, &rejected) == XRT_MANAGED_ARGUMENT && !rejected.listener);
        CHECK(xrt_native_accept_begin(&foreign, &probe->wait, &sentinel) == XRT_MANAGED_ARGUMENT &&
            sentinel.status == XR_ACCEPT_IO && sentinel.error == 233 && !probe->wait.request);
        xrt_managed_ops_drop(foreign.connection.ops);
        xrt_billing_owner_drop(unrelated);
        XrtNativeAcceptCall invalid = call;
        invalid.output.temporary_owner_offset = 0;
        CHECK(xrt_native_accept_begin(&invalid, &probe->wait, &sentinel) == XRT_MANAGED_ARGUMENT &&
            sentinel.status == XR_ACCEPT_IO && sentinel.error == 233 && !probe->wait.request);
        /* The allocation fault applies to all users of this billing owner. */
        if (batch->scheduler->requested_workers == 1) {
            xrt_billing_owner_fail_after(billing, 0);
            CHECK(xrt_native_accept_begin(&call, &probe->wait, &sentinel) == XRT_MANAGED_OOM &&
                sentinel.status == XR_ACCEPT_IO && sentinel.error == 233 && !probe->wait.request);
            xrt_billing_owner_fail_after(billing, SIZE_MAX);
        }
    }
    XrOsAcceptResult result;
    CHECK(xrt_native_accept_begin(&call, &probe->wait, &result) == XRT_MANAGED_OK);
    if (!probe->wait.request) {
        CHECK(probe->mode == ACCEPT_TASK_TIMEOUT && result.status == XR_ACCEPT_TIMEOUT);
        accept_task_drop(probe);
        return (XrtTaskStep){0};
    }
    CHECK(probe->wait.ready == XRT_TASK_PARKED && result.status == XR_ACCEPT_PENDING);
    if (probe == batch->tasks) {
        const XrtTaskFrameCapture captures[] = {{.borrowed=probe->task}, {0}};
        const uint32_t before = atomic_load_explicit(&probe->task->owners, memory_order_relaxed);
        CHECK(xrt_native_net_accept_park(&probe->wait, probe->root, probe->frame, &probe->owned,
            NULL, 0, captures, 2) == XRT_MANAGED_ARGUMENT);
        CHECK(!probe->owned && atomic_load_explicit(&probe->task->owners, memory_order_relaxed) == before);
        (void)accept_task_row(probe->frame);
    }
    CHECK(xrt_native_net_accept_park(&probe->wait, probe->root, probe->frame, &probe->owned,
        NULL, 0, NULL, 0) == XRT_MANAGED_OK);
    xr_mutex_lock(&batch->lock);
    ++batch->submitted;
    xr_cond_broadcast(&batch->changed);
    xr_mutex_unlock(&batch->lock);
    return (XrtTaskStep){.wait_for=probe->wait.ready,.resume=accept_task_resume,.frame=probe,
        .drop_frame=accept_task_drop,.wait_source=1};
}

static void *accept_task_controller(void *context) {
    AcceptTaskBatch *batch = context;
    xr_mutex_lock(&batch->lock);
    while (batch->submitted < batch->count)
        CHECK(xr_cond_wait_for_ns(&batch->changed, &batch->lock, UINT64_C(10000000000)));
    xr_mutex_unlock(&batch->lock);
    if (batch->tasks[0].mode == ACCEPT_TASK_CANCEL) {
        /* Submission precedes the return of the wait step. Cancelling an
         * armed wait only requests revocation at step end, so an immediate
         * close could still win. Start with both accept waits committed. */
        const uint64_t limit = xr_time_monotonic_ms() + 10000;
        for (size_t i = 0; i < batch->count; ++i) {
            XrtTaskHandle task = batch->tasks[i].task;
            while (xrt_park_phase(atomic_load_explicit(&task->park, memory_order_acquire)) != XRT_PARK_PARKED) {
                CHECK(xr_time_monotonic_ms() < limit);
                xr_thread_yield();
            }
        }
        CHECK(xrt_sched_cancel(batch->scheduler, batch->tasks[0].task, 1) == XRT_MANAGED_OK);
        XrtManagedHeader *alias = batch->published_alias ? batch->published_alias : batch->listener;
        int64_t port = 0;
        CHECK(xrt_listener_port(alias, batch->binding.plan, &port) == XRT_MANAGED_OK && port == batch->port);
        CHECK(xrt_listener_close(alias, batch->binding.plan) == XRT_MANAGED_OK);
        if (batch->published_alias) {
            CHECK(xrt_listener_close(alias, batch->binding.plan) == XRT_MANAGED_OK);
            xrt_managed_drop(alias);
        }
        return NULL;
    }
    for (size_t i = 0; i < batch->count; ++i) {
        xr_socket_t peer = loopback_peer(batch->ipv6, batch->port);
        uint8_t marker = 0x41;
        CHECK(xr_socket_send(peer, &marker, 1) == 1);
        CHECK(receive_marker(peer, &marker) == 1 && marker == 0x72);
        CHECK(receive_marker(peer, &marker) == 0);
        xr_os_connect_close(&peer);
    }
    return NULL;
}

static void accept_scheduler_case(AcceptTaskMode mode, size_t count, bool ipv6, bool publish) {
    AcceptTaskBatch batch = {.scheduler=xrt_execution_tasks(),.count=count,.ipv6=ipv6};
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(xrt_value_root_current(1), &billing) == XRT_MANAGED_OK);
    XrtValueImagePlans *plans = NULL;
    CHECK(xrt_value_image_bind(billing, &listener_image, (XrtManagedLease){0}, &plans) == XRT_MANAGED_OK);
    CHECK(xrt_value_image_class(plans, 2, &batch.binding) == XRT_MANAGED_OK);
    CHECK(xrt_value_image_class(plans, 3, &batch.connection) == XRT_MANAGED_OK);
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter_layout(root, &listener_layout, &frame) == XRT_MANAGED_OK);
    const XrtHostNullableSlots output = {frame,0,1,0,listener_offsets[1]};
    const XrtListenerOptions options = {.backlog=64,.force_ipv4=!ipv6};
    CHECK(xrt_listener_open(&output, batch.binding, options, 1) == XRT_MANAGED_OK);
    CHECK(xrt_managed_slot_borrow(frame, 0, &batch.listener) == XRT_MANAGED_OK && batch.listener);
    int64_t port;
    CHECK(xrt_listener_port(batch.listener, batch.binding.plan, &port) == XRT_MANAGED_OK &&
        port > 0 && port <= UINT16_MAX);
    batch.port = (uint16_t)port;
    if (publish) {
        CHECK(mode == ACCEPT_TASK_CANCEL);
        CHECK(xrt_managed_publish(billing, batch.listener) == XRT_MANAGED_OK);
        CHECK(xrt_managed_retain(batch.listener));
        batch.published_alias = batch.listener;
    }
    xr_mutex_init(&batch.lock);
    xr_cond_init(&batch.changed);
    for (size_t i = 0; i < count; ++i) {
        AcceptTaskProbe *probe = &batch.tasks[i];
        probe->batch = &batch;
        probe->mode = mode == ACCEPT_TASK_CANCEL && i ? ACCEPT_TASK_CLOSE : mode;
        CHECK(xrt_sched_spawn(batch.scheduler, accept_task_begin, probe, 0, NULL, 0, &probe->task) == XRT_MANAGED_OK);
    }
    xr_thread_t controller = {0};
    bool control = mode == ACCEPT_TASK_PEER || mode == ACCEPT_TASK_CANCEL;
    if (control) CHECK(xr_thread_create(&controller, accept_task_controller, &batch));
    for (size_t i = 0; i < count; ++i) {
        AcceptTaskProbe *probe = &batch.tasks[i];
        XrtTaskResult result;
        CHECK(xrt_sched_await(batch.scheduler, probe->task, &result) == XRT_MANAGED_OK);
        CHECK(result.kind == (probe->mode == ACCEPT_TASK_CANCEL ? XRT_TASK_CANCELLED : XRT_TASK_VALUE));
        CHECK(!probe->wait.request && !probe->frame && !probe->owned);
    }
    if (control) CHECK(xr_thread_join(controller, NULL) == 0);
    for (size_t i = 0; i < count; ++i)
        CHECK(xrt_sched_release(batch.scheduler, batch.tasks[i].task) == XRT_MANAGED_OK);
    CHECK(xrt_listener_close(batch.listener, batch.binding.plan) == XRT_MANAGED_OK);
    const uint64_t limit = xr_time_monotonic_ms() + 3000;
    while (xrt_billing_finalizer_count(billing) && xr_time_monotonic_ms() < limit) xr_thread_sleep_ms(1);
    CHECK(xrt_billing_finalizer_count(billing) == 0);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
    xr_cond_destroy(&batch.changed);
    xr_mutex_destroy(&batch.lock);
    xrt_value_image_drop(&plans);
}

static void accept_scheduler_run(void *context) {
    (void)context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    atomic_store_explicit(&accept_poller_failure, true, memory_order_release);
    accept_scheduler_case(ACCEPT_TASK_IO, 1, false, false);
    CHECK(!atomic_load_explicit(&accept_poller_failure, memory_order_acquire));
    accept_scheduler_case(ACCEPT_TASK_PEER, SCHEDULED_ACCEPT_COUNT, false, false);
    if (ipv6_available()) accept_scheduler_case(ACCEPT_TASK_PEER, 1, true, false);
    accept_scheduler_case(ACCEPT_TASK_CANCEL, 2, false, false);
    accept_scheduler_case(ACCEPT_TASK_TIMEOUT, 1, false, false);
}

static void accept_published_alias(void *context) {
    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = *(const uint8_t *)context;
    CHECK(xrt_sched_init(scheduler) == XRT_MANAGED_OK);
    accept_scheduler_case(ACCEPT_TASK_CANCEL, 2, false, true);
}

typedef struct NetDomainProbe {
    XrtManagedHeader *listener, *connection;
    const XrtValuePlan *listener_plan, *connection_plan;
    XrtScheduler *origin_scheduler;
    XrtValueRoot *origin_values;
    bool shared_billing;
    XrtManagedHeader *other_bytes;
} NetDomainProbe;

static void reject_foreign_net_input(void *context) {
    NetDomainProbe *foreign = context;
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_sched_init(xrt_execution_tasks()) == XRT_MANAGED_OK);
    CHECK(xrt_native_values_prepare(xrt_value_root_current(1), &billing) == XRT_MANAGED_OK);
    CHECK(xrt_execution_tasks() != foreign->origin_scheduler);
    CHECK(xrt_value_root_current(1) != foreign->origin_values);
    CHECK((billing == foreign->listener->ops->billing) == foreign->shared_billing);
    CHECK((billing == foreign->connection->ops->billing) == foreign->shared_billing);
    const size_t owned_finalizers = xrt_billing_finalizer_count(billing);
    CHECK(owned_finalizers == (foreign->shared_billing ? 2u : 0u));
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter_layout(root, &listener_layout, &frame) == XRT_MANAGED_OK);
    XrtBoundClass local_result = {.plan=foreign->connection_plan};
    CHECK(xrt_class_backing_bind(billing, local_result.plan, &local_result.ops) == XRT_MANAGED_OK);
    const XrtNativeAcceptCall accept = {.listener=foreign->listener,.listener_plan=foreign->listener_plan,
        .connection=local_result,.output={frame,0,1,0,listener_offsets[1]},.deadline_ms=xr_time_monotonic_ms()+1000};
    XrtAcceptWait accepting = {0};
    XrOsAcceptResult unchanged = {XR_ACCEPT_IO, 411};
    CHECK(xrt_native_accept_begin(&accept, &accepting, &unchanged) == XRT_MANAGED_ARGUMENT);
    CHECK(!accepting.request && !accepting.ready && unchanged.status == XR_ACCEPT_IO && unchanged.error == 411);
    XrtNativeTcpReadWait reading = {0};
    const XrtNativeTcpReadCall read = {.connection=foreign->connection,.maximum=1,.deadline_ms=xr_time_monotonic_ms()+1000};
    CHECK(xrt_net_tcp_read_begin(&reading, &read, foreign->connection_plan, 1) == XRT_MANAGED_ARGUMENT);
    CHECK(!reading.request && !reading.ready && !reading.rejected_limit);
    const XrtBackingTypes *types = NULL;
    CHECK(xrt_native_values_backings(xrt_value_root_current(1), &types) == XRT_MANAGED_OK);
    const uint8_t octet = 41;
    CHECK(xrt_array_backing_u8_create(frame, 0, types, &octet, 1, 1) == XRT_MANAGED_OK);
    XrtManagedHeader *bytes = NULL;
    CHECK(xrt_managed_slot_borrow(frame, 0, &bytes) == XRT_MANAGED_OK && bytes);
    XrtNetWriteInput capture = {0};
    CHECK(xrt_net_write_capture(&capture, foreign->connection, bytes,
        foreign->connection_plan, 1) == XRT_MANAGED_ARGUMENT);
    CHECK(!capture.bytes && !capture.poller && xr_signed_rc_read(&bytes->references) == 1);
    if (!foreign->shared_billing) {
        CHECK(!foreign->other_bytes && xrt_managed_retain(bytes));
        foreign->other_bytes = bytes;
    }
    CHECK(xrt_billing_finalizer_count(billing) == owned_finalizers);
    xrt_managed_ops_drop(local_result.ops);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
}

static void published_resources_stay_in_execution(void *context) {
    const XrtLocationOwner *locations = context;
    XrtScheduler *origin = xrt_execution_tasks();
    if (origin) CHECK(xrt_sched_init(origin) == XRT_MANAGED_OK);
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(xrt_value_root_current(1), &billing) == XRT_MANAGED_OK);
    CHECK(xrt_net_actor_execution(billing) == (origin ? origin->execution_id : 0));
    XrtValueImagePlans *plans = NULL;
    CHECK(xrt_value_image_bind(billing, &listener_image, (XrtManagedLease){0}, &plans) == XRT_MANAGED_OK);
    XrtBoundClass listener = {0}, connection = {0};
    CHECK(xrt_value_image_class(plans, 2, &listener) == XRT_MANAGED_OK);
    CHECK(xrt_value_image_class(plans, 3, &connection) == XRT_MANAGED_OK);
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter_layout(root, &listener_layout, &frame) == XRT_MANAGED_OK);
    const XrtHostNullableSlots output = {frame,0,1,0,listener_offsets[1]};
    CHECK(xrt_listener_open(&output, listener, (XrtListenerOptions){.backlog=4,.force_ipv4=true}, 1) == XRT_MANAGED_OK);
    NetDomainProbe resources = {.listener_plan=listener.plan,.connection_plan=connection.plan,
        .origin_scheduler=xrt_execution_tasks(),.origin_values=xrt_value_root_current(1)};
    CHECK(xrt_managed_slot_borrow(frame, output.destination, &resources.listener) == XRT_MANAGED_OK);
    int64_t port = 0;
    CHECK(xrt_listener_port(resources.listener, listener.plan, &port) == XRT_MANAGED_OK);
    xr_socket_t client = loopback_peer(false, (uint16_t)port);
    CHECK(xrt_connect_socket_prepare(connection, &resources.connection) == XRT_MANAGED_OK);
    xrt_connect_socket_attach(resources.connection, &client);
    CHECK(xrt_managed_publish(billing, resources.listener) == XRT_MANAGED_OK);
    CHECK(xrt_managed_publish(billing, resources.connection) == XRT_MANAGED_OK);
    XrtValueRoot other = {0};
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded_owned(locations, &failure, reject_foreign_net_input, &resources,
        &other) == XRT_EXECUTION_COMPLETED && xrt_value_root_empty(&other));
    CHECK(resources.other_bytes && resources.other_bytes->ops->billing != billing);
    if (origin) {
        /* Return a valid byte owner to the local socket's execution. Its
         * independent budget cannot authorize a write, even at positive RC. */
        XrtNetWriteInput capture = {0};
        CHECK(xrt_net_write_capture(&capture, resources.connection, resources.other_bytes,
            resources.connection_plan, 1) == XRT_MANAGED_ARGUMENT);
        CHECK(!capture.bytes && !capture.poller && xr_signed_rc_read(&resources.other_bytes->references) == 1);
    }
    xrt_managed_drop(resources.other_bytes);
    resources.other_bytes = NULL;
    resources.shared_billing = true;
    XrtValueRoot shared = {0};
    CHECK(xrt_native_values_prepare_shared_billing(&shared, billing) == XRT_MANAGED_OK);
    CHECK(xrt_run_embedded_owned(locations, &failure, reject_foreign_net_input, &resources,
        &shared) == XRT_EXECUTION_COMPLETED && xrt_value_root_empty(&shared));
    CHECK(xrt_billing_finalizer_count(billing) == 2);

    XrtListenerAccept request = {0};
    CHECK(xrt_listener_accept_start(resources.listener, listener.plan, connection, xr_time_monotonic_ms()+2000,
        &request) == XRT_MANAGED_OK);
    if (request.result.status == XR_ACCEPT_PENDING) {
        xr_thread_t waiter;
        CHECK(xr_thread_create(&waiter, drive_accept, &request));
        CHECK(xr_thread_join(waiter, NULL) == 0);
    }
    XrtManagedHeader *server = NULL;
    expect_accept(&request, XR_ACCEPT_OK, &server);
    xr_socket_t descriptor = XR_INVALID_SOCKET;
    CHECK(xrt_connect_socket_borrow(server, connection.plan, &descriptor));
    const uint8_t marker = 73;
    CHECK(xr_socket_send(descriptor, &marker, 1) == 1);
    CHECK(xrt_connect_socket_borrow(resources.connection, connection.plan, &descriptor));
    uint8_t received = 0;
    CHECK(receive_marker(descriptor, &received) == 1 && received == marker);
    CHECK(xrt_connect_socket_close(server, connection.plan) == XRT_MANAGED_OK);
    xrt_managed_drop(server);
    CHECK(xrt_connect_socket_close(resources.connection, connection.plan) == XRT_MANAGED_OK);
    xrt_managed_drop(resources.connection);
    CHECK(xrt_listener_close(resources.listener, listener.plan) == XRT_MANAGED_OK);
    CHECK(xrt_billing_finalizer_count(billing) == 0);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
    xrt_value_image_drop(&plans);
}

XR_FUNC void test_published_listener(const XrtLocationOwner *locations) {
    /* A synchronous host can legitimately open resources with a value root
     * but no scheduler. It keeps using them after embedded executions return. */
    XrtValueRoot detached = {0};
    CHECK(!xrt_execution_tasks());
    XrtValueBinding previous = xrt_value_root_bind((XrtValueBinding){.root=&detached,.sources=1});
    published_resources_stay_in_execution((void *)locations);
    CHECK(xrt_value_root_drain(&detached) == XR_OS_IO_OK && xrt_value_root_empty(&detached));
    (void)xrt_value_root_bind(previous);
    XrtValueRoot resources = {0};
    XrtExecutionFailure outer = {0};
    CHECK(xrt_run_embedded_owned(locations, &outer, published_resources_stay_in_execution, (void *)locations,
        &resources) == XRT_EXECUTION_COMPLETED && xrt_value_root_empty(&resources));
    for (uint8_t workers = 1; workers <= 2; ++workers) {
        XrtExecutionFailure failure = {0};
        XrtValueRoot values = {0};
        CHECK(xrt_run_embedded_owned(locations, &failure, accept_published_alias, &workers, &values) ==
            XRT_EXECUTION_COMPLETED);
        CHECK(xrt_value_root_empty(&values));
    }
}

XR_FUNC void test_native_listener(const XrtLocationOwner *locations) {
    for (unsigned stop_at = 0; stop_at <= 3; ++stop_at)
        listener_run_probe(locations, stop_at);
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded(locations, &failure, accept_run, (void *)locations) == XRT_EXECUTION_COMPLETED);
    XrtValueRoot values = {0};
    CHECK(xrt_run_embedded_owned(locations, &failure, accept_scheduler_run, NULL, &values) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&values));
}
