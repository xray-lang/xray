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
#include "runtime/native/xnative_host_nullable.h"
#include "runtime/native/xnative_net_listener.h"
#include "runtime/native/xnative_task_record.h"
#include "runtime/native/xnative_values.h"
#include "shared/xnative_declaration.h"
#include "shared/xnet_error.h"
#include "xray_native_values.h"
#include "slot_support.h"
#include "runtime_entries.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)

typedef struct ListenerProbe {
    XrtValueImagePlans *plans;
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
            CHECK(xr_cond_wait_for_ns(&gate->changed, &gate->lock, UINT64_C(60000000000)));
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

static void listener_run(void *context) {
    ListenerProbe *probe = context;
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(xrt_value_root_current(1), &billing) == XRT_MANAGED_OK);
    CHECK(xrt_value_image_bind(billing, &listener_image, (XrtManagedLease){0}, &probe->plans) == XRT_MANAGED_OK);
    XrtBoundClass binding = {0};
    CHECK(xrt_value_image_class(probe->plans, 2, &binding) == XRT_MANAGED_OK);
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter_layout(root, &listener_layout, &frame) == XRT_MANAGED_OK);
    const XrtListenerOptions options = {.backlog=8,.force_ipv4=true};
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(SLOT_INTO(frame, 0, xrt_listener_open(binding, options, &slot_out)) == XRT_MANAGED_OOM && !probe->openings);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);

    probe->armed = probe->stop_at != 0;
    CHECK(SLOT_INTO(frame, 0, xrt_listener_open(binding, options, &slot_out)) == XRT_MANAGED_OK);
    if (probe->armed) {
        XrtManagedHeader *unpublished = NULL;
        CHECK(xrt_exec_current()->status == XRT_STATUS_OK);
        CHECK(xrt_managed_slot_borrow(frame, 0, &unpublished) == XRT_MANAGED_OK && !unpublished);
        CHECK(xrt_billing_finalizer_count(billing) == 0);
        CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
        return;
    }
    CHECK(xrt_exec_current()->status == XRT_STATUS_OK);
    CHECK(probe->openings == 1 && probe->port && xrt_billing_finalizer_count(billing) == 1);
    XrtManagedHeader *owner = NULL;
    CHECK(xrt_managed_slot_borrow(frame, 0, &owner) == XRT_MANAGED_OK && owner);
    int64_t port = xrt_net_listener_port(owner, 1);
    CHECK(port == probe->port);
    xrt_net_listener_close(owner, 1);
    CHECK(xrt_billing_finalizer_count(billing) == 0);
    xrt_net_listener_close(owner, 1);
    CHECK(xrt_billing_finalizer_count(billing) == 0);
    port = xrt_net_listener_port(owner, 1);
    CHECK(port == probe->port);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
}

static void listener_run_probe(const XrtLocationOwner *locations, unsigned stop_at) {
    ListenerProbe probe = {.stop_at=stop_at};
    XrtValueRoot values = {0};
    XrtExecutionFailure failure = {0};
    XrtHostExecutionControl control = {.current=request_current,.context=&probe};
    CHECK(!active);
    active = &probe;
    CHECK(xrt_run_embedded_owned_controlled(locations, &failure, listener_run, &probe, &values, &control) ==
        XRT_EXECUTION_COMPLETED);
    active = NULL;
    CHECK(xrt_value_root_empty(&values));
    xrt_value_image_drop(&probe.plans);
    CHECK(probe.polls == stop_at);
    CHECK(probe.openings == (stop_at ? 0u : 1u));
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

static void expect_listener_result(const XrtManagedHeader *listener, XrOsAcceptStatus status, int error) {
    XrOsAcceptResult observed = xrt_listener_last_result(listener);
    CHECK(observed.status == status && observed.error == error);
    int64_t raw = xrt_net_listener_last_errno(listener, 1);
    CHECK(raw == error);
}

static void expect_listener_code(const XrtManagedHeader *listener, XrNetErrorKind expected) {
    int64_t code = xrt_net_listener_last_code(listener, 1);
    CHECK(code == expected);
}

static void accept_exchange(XrtListenerAccept *request, xr_socket_t peer, XrtBillingOwner *billing) {
    XrtManagedHeader *accepted = NULL;
    expect_accept(request, XR_ACCEPT_OK, &accepted);
    CHECK(xrt_billing_finalizer_count(billing) == 2);
    xr_socket_t descriptor = XR_INVALID_SOCKET;
    CHECK(xrt_connect_socket_borrow(accepted, &descriptor));
    accept_check_options(descriptor);
    uint8_t marker = 0xd3;
    CHECK(xr_socket_send(peer, &marker, 1) == 1);
    marker = 0;
    CHECK(receive_marker(descriptor, &marker) == 1 && marker == 0xd3);
    marker = 0x91;
    CHECK(xr_socket_send(descriptor, &marker, 1) == 1);
    marker = 0;
    CHECK(receive_marker(peer, &marker) == 1 && marker == 0x91);
    xrt_net_conn_close(accepted, 1);
    xrt_net_conn_close(accepted, 1);
    CHECK(receive_marker(peer, &marker) == 0);
    CHECK(xrt_billing_finalizer_count(billing) == 1);
    xrt_managed_drop(accepted);
    xr_os_connect_close(&peer);
}

static void accept_waits(XrtManagedHeader *listener, XrtBoundClass connection) {
    XrtListenerAccept first = {0}, second = {0};
    XrtManagedHeader *absent = NULL;
    expect_listener_result(listener, XR_ACCEPT_UNUSED, 0);
    CHECK(xrt_listener_accept_start(listener, connection, 1, &first) == XRT_MANAGED_OK);
    expect_listener_result(listener, XR_ACCEPT_TIMEOUT, 0);
    expect_accept(&first, XR_ACCEPT_TIMEOUT, &absent);
    CHECK(xrt_listener_accept_start(listener, connection, 0, &first) == XRT_MANAGED_OK &&
        first.result.status == XR_ACCEPT_PENDING);
    expect_listener_result(listener, XR_ACCEPT_TIMEOUT, 0);
    /* Set the short test deadline only after admission, before any worker
     * can run. This exercises the provider timeout even on a busy host. */
    first.deadline_ms = xr_time_monotonic_ms() + 40;
    xrt_listener_accept_await(&first);
    expect_accept(&first, XR_ACCEPT_TIMEOUT, &absent);

    const uint64_t deadline = xr_time_monotonic_ms() + 60000;
    CHECK(xrt_listener_accept_start(listener, connection, deadline, &first) == XRT_MANAGED_OK &&
        first.result.status == XR_ACCEPT_PENDING);
    CHECK(xrt_listener_accept_start(listener, connection, deadline, &second) == XRT_MANAGED_OK &&
        second.result.status == XR_ACCEPT_PENDING);
    /* Either accept may release its listener pin on the provider thread. */
    CHECK(xr_signed_rc_read(&listener->references) <= -3);
    xr_thread_t waiter;
    CHECK(xr_thread_create(&waiter, drive_accept, &first));
    xrt_listener_accept_cancel(&first);
    xrt_listener_accept_cancel(&first);
    CHECK(xr_thread_join(waiter, NULL) == 0);
    expect_accept(&first, XR_ACCEPT_CANCELLED, &absent);
    expect_listener_result(listener, XR_ACCEPT_CANCELLED, 0);
    expect_listener_code(listener, XR_NETERR_CANCELLED);
    /* Dropping a pending lease must drain it without closing its listener. */
    xrt_listener_accept_drop(&second);
}

static void accept_close_waits(XrtManagedHeader *listener, XrtBoundClass connection,
    XrtBillingOwner *billing, uint16_t port) {
    XrtListenerAccept first = {0}, second = {0}, after = {0};
    XrtManagedHeader *absent = NULL;
    CHECK(xrt_listener_accept_start(listener, connection, 0, &first) == XRT_MANAGED_OK &&
        first.result.status == XR_ACCEPT_PENDING);
    CHECK(xrt_listener_accept_start(listener, connection, 0, &second) == XRT_MANAGED_OK &&
        second.result.status == XR_ACCEPT_PENDING);
    xrt_net_listener_close(listener, 1);
    xrt_net_listener_close(listener, 1);
    expect_listener_result(listener, XR_ACCEPT_UNUSED, 0);
    CHECK(xrt_billing_finalizer_count(billing) == 1);
    CHECK(xrt_listener_accept_start(listener, connection, 0, &after) == XRT_MANAGED_OK);
    expect_accept(&after, XR_ACCEPT_CLOSED, &absent);
    expect_listener_result(listener, XR_ACCEPT_CLOSED, 0);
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

static void accept_completed(XrtManagedHeader *listener, XrtBoundClass connection,
    XrtBillingOwner *billing, bool ipv6, uint16_t port, bool cancel) {
    XrtListenerAccept request = {0};
    CHECK(xrt_listener_accept_start(listener, connection, xr_time_monotonic_ms() + 60000,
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
        CHECK(xr_cond_wait_for_ns(&gate.changed, &gate.lock, UINT64_C(60000000000)));
    /* The OS has removed the peer from the backlog. Simulate reaching
     * the deadline before the accepting thread publishes that result. */
    if (cancel) xrt_listener_accept_cancel(&request);
    else request.deadline_ms = 1;
    gate.release = true;
    xr_cond_broadcast(&gate.changed);
    xr_mutex_unlock(&gate.lock);
    CHECK(xr_thread_join(worker, NULL) == 0);
    atomic_store_explicit(&accept_gate, NULL, memory_order_release);
    xr_cond_destroy(&gate.changed);
    xr_mutex_destroy(&gate.lock);

    if (!cancel) {
        accept_exchange(&request, peer, billing);
        expect_listener_result(listener, XR_ACCEPT_OK, 0);
        return;
    }
    XrtManagedHeader *absent = NULL;
    expect_accept(&request, XR_ACCEPT_CANCELLED, &absent);
    CHECK(xrt_billing_finalizer_count(billing) == 1);
    uint8_t marker;
    CHECK(receive_marker(peer, &marker) == 0);
    xr_os_connect_close(&peer);
}

static void accept_pair(XrtManagedHeader *listener, XrtBoundClass connection,
    XrtBillingOwner *billing, bool ipv6, uint16_t port) {
    XrtListenerAccept requests[2] = {0};
    xr_thread_t workers[2];
    xr_socket_t peers[2];
    for (size_t i = 0; i < 2; ++i) {
        CHECK(xrt_listener_accept_start(listener, connection, 0, &requests[i]) == XRT_MANAGED_OK &&
            requests[i].result.status == XR_ACCEPT_PENDING);
    }
    for (size_t i = 0; i < 2; ++i) {
        peers[i] = loopback_peer(ipv6, port);
        const uint8_t marker = (uint8_t)i;
        CHECK(xr_socket_send(peers[i], &marker, 1) == 1);
    }
    for (size_t i = 0; i < 2; ++i) {
        requests[i].deadline_ms = xr_time_monotonic_ms() + 60000;
        CHECK(xr_thread_create(&workers[i], drive_accept, &requests[i]));
    }
    unsigned seen = 0;
    for (size_t i = 0; i < 2; ++i) {
        CHECK(xr_thread_join(workers[i], NULL) == 0);
        XrtManagedHeader *accepted = NULL;
        expect_accept(&requests[i], XR_ACCEPT_OK, &accepted);
        xr_socket_t descriptor = XR_INVALID_SOCKET;
        CHECK(xrt_connect_socket_borrow(accepted, &descriptor));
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

/* Listens on one address of one family, as an unrelated process would. A port
 * that another socket already has answers an invalid socket. */
typedef enum OccupantAddress { OCCUPANT_LOOPBACK, OCCUPANT_WILDCARD, OCCUPANT_LOOPBACK_V6 } OccupantAddress;

static xr_socket_t occupy_port(OccupantAddress where, uint16_t port) {
    const bool ipv6 = where == OCCUPANT_LOOPBACK_V6;
    struct sockaddr_in address4 = {.sin_family=AF_INET,.sin_port=htons(port),
        .sin_addr.s_addr=htonl(where == OCCUPANT_WILDCARD ? INADDR_ANY : INADDR_LOOPBACK)};
    struct sockaddr_in6 address6 = {.sin6_family=AF_INET6,.sin6_port=htons(port)};
    CHECK(inet_pton(AF_INET6, "::1", &address6.sin6_addr) == 1);
    CHECK(xr_winsock_init() == 0);
    xr_socket_t occupant = socket(ipv6 ? AF_INET6 : AF_INET, SOCK_STREAM, IPPROTO_TCP);
    CHECK(occupant != XR_INVALID_SOCKET);
    const struct sockaddr *address = ipv6 ? (const struct sockaddr *)&address6 : (const struct sockaddr *)&address4;
    if (bind(occupant, address, (ListenerLength)(ipv6 ? sizeof(address6) : sizeof(address4))) != 0 ||
        listen(occupant, 8) != 0) xr_os_connect_close(&occupant);
    return occupant;
}

/* A listener that asks for any port receives one that nobody else listens on,
 * in either family. Otherwise the older listener takes the connections made to
 * its address, and an accept waits forever. Systems that hand ports out in
 * order reach the occupants, which sit just after the port given last. */
static void ephemeral_port_is_unshared(OccupantAddress where) {
    enum { OCCUPANTS = 16, LISTENERS = 2 * OCCUPANTS, ROUNDS = 4 };
    unsigned occupied = 0;
    for (unsigned round = 0; round < ROUNDS; ++round) {
        xr_socket_t occupants[OCCUPANTS], listeners[LISTENERS];
        uint16_t ports[OCCUPANTS] = {0}, last = 0;
        xr_socket_t probe = XR_INVALID_SOCKET;
        CHECK(xr_os_listener_open(0, 8, false, &probe, &last) && last);
        xr_os_connect_close(&probe);
        for (unsigned i = 0; i < OCCUPANTS; ++i) {
            const unsigned port = last + 1u + i;
            occupants[i] = port > UINT16_MAX ? XR_INVALID_SOCKET : occupy_port(where, (uint16_t)port);
            if (occupants[i] == XR_INVALID_SOCKET) continue;
            ports[i] = (uint16_t)port;
            ++occupied;
        }
        for (unsigned i = 0; i < LISTENERS; ++i) {
            uint16_t port = 0;
            listeners[i] = XR_INVALID_SOCKET;
            CHECK(xr_os_listener_open(0, 8, false, &listeners[i], &port) && port);
            for (unsigned held = 0; held < OCCUPANTS; ++held) CHECK(port != ports[held]);
        }
        for (unsigned i = 0; i < LISTENERS; ++i) xr_os_connect_close(&listeners[i]);
        for (unsigned i = 0; i < OCCUPANTS; ++i) xr_os_connect_close(&occupants[i]);
    }
    CHECK(occupied);
}

/* A requested port that an IPv4 listener has is refused. Both families of a
 * dual-stack listener are claimed together, or it receives nothing by IPv4. */
static void requested_port_is_unshared(void) {
    xr_socket_t probe = XR_INVALID_SOCKET, occupant = XR_INVALID_SOCKET, second = XR_INVALID_SOCKET;
    uint16_t port = 0, bound = 0;
    for (unsigned round = 0; round < 16 && occupant == XR_INVALID_SOCKET; ++round) {
        CHECK(xr_os_listener_open(0, 8, true, &probe, &port) && port);
        xr_os_connect_close(&probe);
        occupant = occupy_port(OCCUPANT_WILDCARD, port);
    }
    CHECK(occupant != XR_INVALID_SOCKET);
    CHECK(!xr_os_listener_open(port, 8, false, &second, &bound) && second == XR_INVALID_SOCKET && !bound);
    xr_os_connect_close(&occupant);
    CHECK(xr_os_listener_open(port, 8, false, &second, &bound) && bound == port);
    xr_os_connect_close(&second);
}

static void accept_run(void *context) {
    (void)context;
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(xrt_value_root_current(1), &billing) == XRT_MANAGED_OK);
    XrtValueImagePlans *plans = NULL;
    CHECK(xrt_value_image_bind(billing, &listener_image, (XrtManagedLease){0}, &plans) == XRT_MANAGED_OK);
    XrtBoundClass binding = {0}, connection = {0};
    CHECK(xrt_value_image_class(plans, 2, &binding) == XRT_MANAGED_OK);
    CHECK(xrt_value_image_class(plans, 3, &connection) == XRT_MANAGED_OK);
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter_layout(root, &listener_layout, &frame) == XRT_MANAGED_OK);

    bool ipv6 = false;
    do {
        const XrtListenerOptions options = {.backlog=8,.force_ipv4=!ipv6};
        CHECK(SLOT_INTO(frame, 0, xrt_listener_open(binding, options, &slot_out)) == XRT_MANAGED_OK);
        XrtManagedHeader *listener = NULL;
        CHECK(xrt_managed_slot_borrow(frame, 0, &listener) == XRT_MANAGED_OK && listener);
        int64_t port = xrt_net_listener_port(listener, 1);
        CHECK(port > 0 && port <= UINT16_MAX);
        XrtListenerAccept request = {0};
        xrt_billing_owner_fail_after(billing, 0);
        CHECK(xrt_listener_accept_start(listener, connection, 0, &request) == XRT_MANAGED_OOM);
        xrt_billing_owner_fail_after(billing, SIZE_MAX);
        CHECK(request.result.status == XR_ACCEPT_UNUSED && !request.listener);
        /* An allocation failure never submitted a provider pin. Preparing
         * the listener graph must also leave the caller's local count alone. */
        CHECK(xr_signed_rc_read(&listener->references) == 1);
        XrtManagedPublication publication = {.billing=billing};
        CHECK(xrt_managed_publication_add(&publication, listener) == XRT_MANAGED_OK);
        xrt_managed_publication_discard(&publication);
        CHECK(xr_signed_rc_read(&listener->references) == 1);
        accept_waits(listener, connection);
        accept_completed(listener, connection, billing, ipv6, (uint16_t)port, true);
        accept_completed(listener, connection, billing, ipv6, (uint16_t)port, false);
        accept_pair(listener, connection, billing, ipv6, (uint16_t)port);
        expect_listener_result(listener, XR_ACCEPT_OK, 0);

        CHECK(xrt_listener_accept_start(listener, connection, xr_time_monotonic_ms() + 60000,
            &request) == XRT_MANAGED_OK && request.result.status == XR_ACCEPT_PENDING);
        xr_thread_t worker;
        CHECK(xr_thread_create(&worker, drive_accept, &request));
        xr_socket_t peer = loopback_peer(ipv6, (uint16_t)port);
        CHECK(xr_thread_join(worker, NULL) == 0);
        accept_exchange(&request, peer, billing);
        xrt_net_listener_close(listener, 1);
        expect_listener_result(listener, XR_ACCEPT_OK, 0);
        CHECK(xrt_billing_finalizer_count(billing) == 0);
        if (ipv6) break;
        ipv6 = ipv6_available();
    } while (ipv6);

    const XrtListenerOptions options = {.backlog=8,.force_ipv4=true};
    CHECK(SLOT_INTO(frame, 0, xrt_listener_open(binding, options, &slot_out)) == XRT_MANAGED_OK);
    XrtManagedHeader *listener = NULL;
    int64_t port = 0;
    CHECK(xrt_managed_slot_borrow(frame, 0, &listener) == XRT_MANAGED_OK && listener);
    port = xrt_net_listener_port(listener, 1);
    CHECK(port > 0 && port <= UINT16_MAX);
    accept_close_waits(listener, connection, billing, (uint16_t)port);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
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
    XrtNativeWait wait;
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
    xrt_native_wait_drop(&probe->wait);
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

/* Store an accept result into the Nullable row as compiled code does: the
 * owner, or None, replaces the committed owner and the tag follows it. */
static void accept_task_store(XrtManagedFrame *frame, XrtManagedHeader *made) {
    XrtHostNullableOwner *row = accept_task_row(frame);
    const bool present = made != NULL;
    if (present) CHECK(xrt_managed_slot_replace(frame, 0, &made) == XRT_MANAGED_OK && !made);
    else CHECK(xrt_managed_slot_drop(frame, 0) == XRT_MANAGED_OK);
    row->present = present;
}

static XrtTaskStep accept_task_resume(void *context, XrtTaskResult ready) {
    AcceptTaskProbe *probe = context;
    XrtManagedFrameLocations locations = {0};
    xrt_managed_frame_resume(probe->root, &probe->owned, &locations);
    CHECK(!probe->owned && locations.frame == probe->frame);
    XrtHostNullableOwner *result = accept_task_row(probe->frame);
    if (probe->mode == ACCEPT_TASK_CANCEL) {
        CHECK(ready.kind == XRT_TASK_CANCELLED && ready.source_id == 1);
        CHECK(result->present == 1 && result->owner == probe->sentinel && probe->wait.request);
        return (XrtTaskStep){.result=ready};
    }
    CHECK(ready.kind == XRT_TASK_VALUE && !result->present && !result->owner);
    XrOsAcceptResult accepted = {0};
    XrtManagedHeader *made = NULL;
    CHECK(xrt_native_accept_finish(&probe->wait, &accepted, &made) == XRT_MANAGED_OK && !probe->wait.request);
    accept_task_store(probe->frame, made);
    if (probe->mode == ACCEPT_TASK_PEER) {
        CHECK(accepted.status == XR_ACCEPT_OK && result->present && result->owner);
        xr_socket_t socket = XR_INVALID_SOCKET;
        CHECK(xrt_connect_socket_borrow(result->owner, &socket));
        uint8_t marker = 0;
        CHECK(receive_marker(socket, &marker) == 1 && marker == 0x41);
        marker = 0x72;
        CHECK(xr_socket_send(socket, &marker, 1) == 1);
    } else if (probe->mode == ACCEPT_TASK_IO) {
        CHECK(accepted.status == XR_ACCEPT_IO && accepted.error == ACCEPT_TEST_POLL_ERROR &&
            !result->present && !result->owner);
        expect_listener_result(probe->batch->listener, XR_ACCEPT_IO,
            ACCEPT_TEST_POLL_ERROR);
        expect_listener_code(probe->batch->listener, XR_NETERR_IO);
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
    const XrtNativeAcceptCall call = {.listener=batch->listener,.connection=batch->connection,
        .deadline_ms=probe->mode == ACCEPT_TASK_TIMEOUT ? xr_time_monotonic_ms() + 250 : 0};
    if (probe->mode == ACCEPT_TASK_CANCEL) {
        XrtManagedHeader *sentinel = NULL;
        CHECK(xrt_connect_socket_prepare(batch->connection, &sentinel) == XRT_MANAGED_OK);
        probe->sentinel = sentinel;
        CHECK(xrt_managed_slot_replace(probe->frame, 0, &sentinel) == XRT_MANAGED_OK && !sentinel);
        ((XrtHostNullableOwner *)accept_task_row(probe->frame))->present = 1;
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
        CHECK(xrt_listener_accept_start(foreign.listener, foreign.connection,
            0, &rejected) == XRT_MANAGED_ARGUMENT && !rejected.listener);
        XrtManagedHeader *refused = NULL;
        CHECK(xrt_native_accept_begin(&foreign, &probe->wait, &sentinel, &refused) == XRT_MANAGED_ARGUMENT &&
            sentinel.status == XR_ACCEPT_IO && sentinel.error == 233 && !probe->wait.request && !refused);
        xrt_managed_ops_drop(foreign.connection.ops);
        xrt_billing_owner_drop(unrelated);
        /* The allocation fault applies to all users of this billing owner. */
        if (batch->scheduler->requested_workers == 1) {
            xrt_billing_owner_fail_after(billing, 0);
            CHECK(xrt_native_accept_begin(&call, &probe->wait, &sentinel, &refused) == XRT_MANAGED_OOM &&
                sentinel.status == XR_ACCEPT_IO && sentinel.error == 233 && !probe->wait.request && !refused);
            xrt_billing_owner_fail_after(billing, SIZE_MAX);
        }
    }
    XrOsAcceptResult result;
    XrtManagedHeader *immediate = NULL;
    CHECK(xrt_native_accept_begin(&call, &probe->wait, &result, &immediate) == XRT_MANAGED_OK && !immediate);
    if (!probe->wait.request) {
        CHECK(probe->mode == ACCEPT_TASK_TIMEOUT && result.status == XR_ACCEPT_TIMEOUT);
        accept_task_drop(probe);
        return (XrtTaskStep){0};
    }
    CHECK(probe->wait.ready == XRT_TASK_PARKED && result.status == XR_ACCEPT_PENDING);
    CHECK(xrt_managed_frame_park(probe->root, probe->frame, &probe->owned) == XRT_MANAGED_OK);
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
        CHECK(xr_cond_wait_for_ns(&batch->changed, &batch->lock, UINT64_C(60000000000)));
    xr_mutex_unlock(&batch->lock);
    if (batch->tasks[0].mode == ACCEPT_TASK_CANCEL) {
        /* Submission precedes the return of the wait step. Cancelling an
         * armed wait only requests revocation at step end, so an immediate
         * close could still win. Start with both accept waits committed. */
        const uint64_t limit = xr_time_monotonic_ms() + 60000;
        for (size_t i = 0; i < batch->count; ++i) {
            XrtTaskHandle task = batch->tasks[i].task;
            while (xrt_park_phase(atomic_load_explicit(&((const XrtTask *)task)->park, memory_order_acquire)) != XRT_PARK_PARKED) {
                CHECK(xr_time_monotonic_ms() < limit);
                xr_thread_yield();
            }
        }
        CHECK(xrt_sched_cancel(batch->scheduler, batch->tasks[0].task, 1) == XRT_MANAGED_OK);
        XrtManagedHeader *alias = batch->published_alias ? batch->published_alias : batch->listener;
        int64_t port = xrt_net_listener_port(alias, 1);
        CHECK(port == batch->port);
        xrt_net_listener_close(alias, 1);
        if (batch->published_alias) {
            xrt_net_listener_close(alias, 1);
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
    const XrtListenerOptions options = {.backlog=64,.force_ipv4=!ipv6};
    CHECK(SLOT_INTO(frame, 0, xrt_listener_open(batch.binding, options, &slot_out)) == XRT_MANAGED_OK);
    CHECK(xrt_managed_slot_borrow(frame, 0, &batch.listener) == XRT_MANAGED_OK && batch.listener);
    int64_t port = xrt_net_listener_port(batch.listener, 1);
    CHECK(port > 0 && port <= UINT16_MAX);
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
        CHECK(sched_spawn(batch.scheduler, accept_task_begin, probe, 0, NULL, 0, &probe->task) == XRT_MANAGED_OK);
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
    xrt_net_listener_close(batch.listener, 1);
    const uint64_t limit = xr_time_monotonic_ms() + 60000;
    while (xrt_billing_finalizer_count(billing) && xr_time_monotonic_ms() < limit) xr_time_sleep_ms(1);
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
    const XrtValuePlan *connection_plan;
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
    const XrtNativeAcceptCall accept = {.listener=foreign->listener,.connection=local_result,
        .deadline_ms=xr_time_monotonic_ms()+60000};
    XrtNativeWait accepting = {0};
    XrOsAcceptResult unchanged = {XR_ACCEPT_IO, 411};
    XrtManagedHeader *refused = NULL;
    CHECK(xrt_native_accept_begin(&accept, &accepting, &unchanged, &refused) == XRT_MANAGED_ARGUMENT);
    CHECK(!accepting.request && !accepting.ready && !refused && unchanged.status == XR_ACCEPT_IO && unchanged.error == 411);
    /* Every read and write of a connection asks this first. */
    CHECK(!xrt_connect_io_billing(foreign->connection, billing));
    const XrtBackingTypes *types = NULL;
    CHECK(xrt_native_values_backings(xrt_value_root_current(1), &types) == XRT_MANAGED_OK);
    const uint8_t octet = 41;
    CHECK(SLOT_INTO(frame, 0, xrt_array_backing_u8_create(types, &octet, 1, 1, &slot_out)) == XRT_MANAGED_OK);
    XrtManagedHeader *bytes = NULL;
    CHECK(xrt_managed_slot_borrow(frame, 0, &bytes) == XRT_MANAGED_OK && bytes);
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
    CHECK(SLOT_INTO(frame, 0, xrt_listener_open(listener, (XrtListenerOptions){.backlog=4,.force_ipv4=true},
        &slot_out)) == XRT_MANAGED_OK);
    NetDomainProbe resources = {.connection_plan=connection.plan,.origin_scheduler=xrt_execution_tasks(),.origin_values=xrt_value_root_current(1)};
    CHECK(xrt_managed_slot_borrow(frame, 0, &resources.listener) == XRT_MANAGED_OK);
    int64_t port = xrt_net_listener_port(resources.listener, 1);
    xr_socket_t client = loopback_peer(false, (uint16_t)port);
    CHECK(xrt_connect_socket_prepare(connection, &resources.connection) == XRT_MANAGED_OK);
    xrt_connect_socket_attach(resources.connection, &client);
    CHECK(xrt_managed_publish(billing, resources.listener) == XRT_MANAGED_OK);
    CHECK(xrt_managed_publish(billing, resources.connection) == XRT_MANAGED_OK);
    XrtValueRoot other = {0};
    XrtExecutionFailure failure = {0};
    CHECK(run_embedded_with(locations, &failure, reject_foreign_net_input, &resources,
        &other) == XRT_EXECUTION_COMPLETED && xrt_value_root_empty(&other));
    CHECK(resources.other_bytes && resources.other_bytes->ops->billing != billing);
    CHECK(xrt_connect_io_billing(resources.connection, billing));
    xrt_managed_drop(resources.other_bytes);
    resources.other_bytes = NULL;
    resources.shared_billing = true;
    XrtValueRoot shared = {0};
    CHECK(xrt_native_values_prepare_shared_billing(&shared, billing) == XRT_MANAGED_OK);
    CHECK(run_embedded_with(locations, &failure, reject_foreign_net_input, &resources,
        &shared) == XRT_EXECUTION_COMPLETED && xrt_value_root_empty(&shared));
    CHECK(xrt_billing_finalizer_count(billing) == 2);

    XrtListenerAccept request = {0};
    CHECK(xrt_listener_accept_start(resources.listener, connection, xr_time_monotonic_ms()+60000,
        &request) == XRT_MANAGED_OK);
    if (request.result.status == XR_ACCEPT_PENDING) {
        xr_thread_t waiter;
        CHECK(xr_thread_create(&waiter, drive_accept, &request));
        CHECK(xr_thread_join(waiter, NULL) == 0);
    }
    XrtManagedHeader *server = NULL;
    expect_accept(&request, XR_ACCEPT_OK, &server);
    xr_socket_t descriptor = XR_INVALID_SOCKET;
    CHECK(xrt_connect_socket_borrow(server, &descriptor));
    const uint8_t marker = 73;
    CHECK(xr_socket_send(descriptor, &marker, 1) == 1);
    CHECK(xrt_connect_socket_borrow(resources.connection, &descriptor));
    uint8_t received = 0;
    CHECK(receive_marker(descriptor, &received) == 1 && received == marker);
    xrt_net_conn_close(server, 1);
    xrt_managed_drop(server);
    xrt_net_conn_close(resources.connection, 1);
    xrt_managed_drop(resources.connection);
    xrt_net_listener_close(resources.listener, 1);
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
    CHECK(run_embedded_with(locations, &outer, published_resources_stay_in_execution, (void *)locations,
        &resources) == XRT_EXECUTION_COMPLETED && xrt_value_root_empty(&resources));
    for (uint8_t workers = 1; workers <= 2; ++workers) {
        XrtExecutionFailure failure = {0};
        XrtValueRoot values = {0};
        CHECK(run_embedded_with(locations, &failure, accept_published_alias, &workers, &values) ==
            XRT_EXECUTION_COMPLETED);
        CHECK(xrt_value_root_empty(&values));
    }
}

XR_FUNC void test_native_listener(const XrtLocationOwner *locations) {
    ephemeral_port_is_unshared(OCCUPANT_LOOPBACK);
    ephemeral_port_is_unshared(OCCUPANT_WILDCARD);
    if (ipv6_available()) {
        ephemeral_port_is_unshared(OCCUPANT_LOOPBACK_V6);
        requested_port_is_unshared();
    }
    for (unsigned stop_at = 0; stop_at <= 1; ++stop_at)
        listener_run_probe(locations, stop_at);
    XrtExecutionFailure failure = {0};
    CHECK(run_embedded(locations, &failure, accept_run, NULL) == XRT_EXECUTION_COMPLETED);
    XrtValueRoot values = {0};
    CHECK(run_embedded_with(locations, &failure, accept_scheduler_run, NULL, &values) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&values));
}
