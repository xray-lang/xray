/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "base/xmalloc.h"
#include "os/os_file_metadata.h"
#include "os/os_net.h"
#include "os/os_thread.h"
#include "os/os_time.h"
#include "runtime/native/xnative_connect.h"
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_managed.h"
#include "runtime/native/xnative_net_listener.h"
#include "runtime/native/xnative_net_read.h"
#include "runtime/native/xnative_net_ready.h"
#include "runtime/native/xnative_task_record.h"
#include "runtime/native/xnative_values.h"
#include "shared/xnative_declaration.h"
#include "xray_native_values.h"
#include "slot_support.h"
#include "proven_rejection.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)

enum { CONNECT_BATCH = 12 };
typedef enum ConnectMode { ACCEPT, REFUSE, DEADLINE, CANCEL } ConnectMode;
typedef struct Probe {
    xr_mutex_t lock;
    xr_cond_t changed;
    XrtManagedRoot *root;
    XrtManagedFrame *frame;
    XrtTaskHandle child, peer;
    XrtConnectWait wait;
    XrtBoundClass binding;
    struct Probe *batch_gate;
    unsigned submitted;
    uint8_t batch_index;
    ConnectMode mode;
    uint16_t port;
    uint64_t deadline;
    xr_socket_t listener, provider_fd;
    bool entered, released, retired;
} Probe;

static _Atomic(Probe *) gated;
#ifdef XR_OS_WINDOWS
typedef int SocketLength;
XR_FUNC XrOsConnectStatus xr_test_os_connect_open(HANDLE, const char *, uint16_t, XrOsConnectOperation *, xr_socket_t *);
#else
typedef socklen_t SocketLength;
XR_FUNC XrOsConnectStatus xr_test_os_connect_open(const char *, uint16_t, xr_socket_t *);
#endif

/* Hold the provider while the runtime arms, withdraws or times out a real
 * operation. On Windows the overlapped request already has a packet due. */
static void wait_for_probe(Probe *probe) {
    CHECK(!xrt_execution_tasks());
    if (probe->mode != DEADLINE) {
        xr_mutex_lock(&probe->lock);
        probe->entered = true;
        xr_cond_broadcast(&probe->changed);
        while (!probe->released)
            CHECK(xr_cond_wait_for_ns(&probe->changed, &probe->lock, UINT64_C(10000000000)));
        xr_mutex_unlock(&probe->lock);
    } else {
        CHECK(probe->mode == DEADLINE);
        while (xr_time_monotonic_ms() < probe->deadline) xr_thread_sleep_ms(1);
    }
}

#ifdef XR_OS_WINDOWS
XR_FUNC XrOsConnectStatus xr_os_connect_open(HANDLE wait_port, const char *literal, uint16_t port,
    XrOsConnectOperation *operation, xr_socket_t *descriptor) {
    Probe *probe = atomic_load_explicit(&gated, memory_order_acquire);
    XrOsConnectStatus status = xr_test_os_connect_open(wait_port, literal, port, operation, descriptor);
    if (probe) wait_for_probe(probe);
#else
XR_FUNC XrOsConnectStatus xr_os_connect_open(const char *literal, uint16_t port, xr_socket_t *descriptor) {
    Probe *probe = atomic_load_explicit(&gated, memory_order_acquire);
    if (probe) wait_for_probe(probe);
    XrOsConnectStatus status = xr_test_os_connect_open(literal, port, descriptor);
#endif
    if (!probe) return status;
    CHECK(status == XR_OS_CONNECT_OK || status == XR_OS_CONNECT_PENDING);
    if (probe->mode != ACCEPT) probe->provider_fd = *descriptor;
    return status;
}

static bool socket_is_open(xr_socket_t fd) {
    int kind = 0;
    SocketLength size = (SocketLength)sizeof(kind);
    return getsockopt(fd, SOL_SOCKET, SO_TYPE, (char *)&kind, &size) == 0 && kind == SOCK_STREAM;
}

static xr_socket_t listener(uint16_t *port) {
    xr_socket_t fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    CHECK(fd != XR_INVALID_SOCKET);
    struct sockaddr_in address = {.sin_family=AF_INET,.sin_addr.s_addr=htonl(INADDR_LOOPBACK)};
    CHECK(bind(fd, (const struct sockaddr *)&address, (SocketLength)sizeof(address)) == 0);
    CHECK(listen(fd, CONNECT_BATCH) == 0);
    SocketLength size = (SocketLength)sizeof(address);
    CHECK(getsockname(fd, (struct sockaddr *)&address, &size) == 0);
    *port = ntohs(address.sin_port);
    return fd;
}

/* Each peer sees its alias marker followed by the original client's FIN.
 * The provider may already have reused the client's descriptor number. */
static void check_batch_peers(xr_socket_t listener_fd) {
    uint32_t seen = 0;
    for (unsigned i = 0; i < CONNECT_BATCH; ++i) {
        xr_socket_t peer = accept(listener_fd, NULL, NULL);
        CHECK(peer != XR_INVALID_SOCKET);
#ifdef XR_OS_WINDOWS
        const DWORD timeout = 3000;
#else
        const struct timeval timeout = {.tv_sec=3};
#endif
        CHECK(setsockopt(peer, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout,
            (SocketLength)sizeof(timeout)) == 0);
        uint8_t marker;
        CHECK(xr_socket_recv(peer, &marker, sizeof(marker)) == 1 && marker < CONNECT_BATCH);
        const uint32_t bit = UINT32_C(1) << marker;
        CHECK(!(seen & bit));
        seen |= bit;
        CHECK(xr_socket_recv(peer, &marker, sizeof(marker)) == 0);
        CHECK(xr_closesocket(peer) == 0);
    }
}

typedef struct DeadlineUpdate {
    XrtManagedHeader *socket;
    const XrtValuePlan *plan;
    _Atomic bool started;
} DeadlineUpdate;

static void *write_deadlines(void *context) {
    DeadlineUpdate *update = context;
    atomic_store_explicit(&update->started, true, memory_order_release);
    for (int64_t deadline = 1; deadline <= 256; ++deadline) {
        bool changed = false;
        CHECK(xrt_connect_socket_set_deadline(update->socket, update->plan, deadline, 2, &changed) ==
            XRT_MANAGED_OK && changed);
    }
    return NULL;
}

static void check_deadlines(XrtManagedHeader *socket, const XrtValuePlan *plan) {
    XrtConnectDeadlines snapshot = {.read_ms=1234,.write_ms=5678};
    bool changed = false;
    CHECK(xrt_connect_socket_deadlines(socket, plan, &snapshot) == XRT_MANAGED_OK &&
        !snapshot.read_ms && !snapshot.write_ms);
    CHECK(xrt_connect_socket_set_deadline(socket, plan, INT64_MAX, 0, &changed) == XRT_MANAGED_OK && changed);
    CHECK(xrt_connect_socket_set_deadline(socket, plan, 42, 1, &changed) == XRT_MANAGED_OK && changed);
    CHECK(xrt_connect_socket_set_deadline(socket, plan, -1, 2, &changed) == XRT_MANAGED_OK && !changed);
    CHECK(xrt_connect_socket_set_deadline(socket, plan, 0, 3, &changed) == XRT_MANAGED_OK && !changed);
    CHECK(xrt_connect_socket_deadlines(socket, plan, &snapshot) == XRT_MANAGED_OK &&
        snapshot.read_ms == INT64_MAX && snapshot.write_ms == 42);
    CHECK(xrt_connect_socket_set_deadline(socket, plan, 0, 2, &changed) == XRT_MANAGED_OK && changed);

    DeadlineUpdate update = {.socket=socket,.plan=plan};
    atomic_init(&update.started, false);
    xr_thread_t writer;
    CHECK(xr_thread_create(&writer, write_deadlines, &update));
    while (!atomic_load_explicit(&update.started, memory_order_acquire)) xr_thread_yield();
    for (unsigned n = 0; n < 256; ++n)
        CHECK(xrt_connect_socket_deadlines(socket, plan, &snapshot) == XRT_MANAGED_OK &&
            snapshot.read_ms == snapshot.write_ms);
    CHECK(xr_thread_join(writer, NULL) == 0);
    CHECK(xrt_connect_socket_deadlines(socket, plan, &snapshot) == XRT_MANAGED_OK &&
        snapshot.read_ms == 256 && snapshot.write_ms == 256);
}

static XrtTaskStep cancel_connect(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    Probe *probe = context;
    CHECK(!count && xrt_park_phase(atomic_load_explicit(&probe->child->park, memory_order_acquire)) ==
        XRT_PARK_PARKED);
    xr_mutex_lock(&probe->lock);
    while (!probe->entered)
        CHECK(xr_cond_wait_for_ns(&probe->changed, &probe->lock, UINT64_C(10000000000)));
    xr_mutex_unlock(&probe->lock);
    CHECK(xrt_sched_cancel(xrt_execution_tasks(), probe->child, 1) == XRT_MANAGED_OK);
    return (XrtTaskStep){0};
}

static void drop_receiver(void *context) {
    Probe *probe = context;
    xrt_native_connect_drop(&probe->wait);
    CHECK(xrt_managed_frame_leave(probe->root, probe->frame) == XRT_MANAGED_OK);
    probe->frame = NULL;
}

static XrtTaskStep finish_connect(void *context, XrtTaskResult ready) {
    Probe *probe = context;
    XrtManagedHeader *owner = NULL;
    if (probe->mode == CANCEL) {
        CHECK(ready.kind == XRT_TASK_CANCELLED && probe->wait.request);
        CHECK(!xrt_billing_finalizer_count(xrt_execution_tasks()->billing));
        return (XrtTaskStep){.result=ready};
    }
    CHECK(ready.kind == XRT_TASK_VALUE);
    XrOsConnectStatus status;
    XrtBillingOwner *billing = xrt_execution_tasks()->billing;
    if (!probe->batch_gate) xrt_billing_owner_fail_after(billing, 0);
    CHECK(SLOT_INTO(probe->frame, 1, xrt_native_connect_finish(&probe->wait, &slot_out, &status)) == XRT_MANAGED_OK);
    if (!probe->batch_gate) xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(xrt_managed_slot_borrow(probe->frame, 1, &owner) == XRT_MANAGED_OK);
    XrOsConnectStatus observed;
    CHECK(xrt_connect_socket_status(owner, probe->binding.plan, &observed) && observed == status);
    if (probe->mode == ACCEPT) {
        xr_socket_t fd = XR_INVALID_SOCKET;
        CHECK(status == XR_OS_CONNECT_OK && xrt_connect_socket_borrow(owner, probe->binding.plan, &fd));
        if (probe->batch_gate) {
            struct sockaddr_in address = {0};
            SocketLength size = (SocketLength)sizeof(address);
            CHECK(getpeername(fd, (struct sockaddr *)&address, &size) == 0 &&
                address.sin_family == AF_INET && ntohs(address.sin_port) == probe->port);
        } else {
            CHECK(xrt_billing_finalizer_count(billing) == 1);
            xr_socket_t peer = accept(probe->listener, NULL, NULL);
            CHECK(peer != XR_INVALID_SOCKET && send(fd, "c", 1, 0) == 1);
            char byte = 0;
            CHECK(recv(peer, &byte, 1, 0) == 1 && byte == 'c');
            CHECK(xr_closesocket(peer) == 0);
            check_deadlines(owner, probe->binding.plan);
        }
        CHECK(xrt_managed_retain(owner));
        XrtManagedHeader *alias = owner;
        CHECK(xrt_managed_slot_adopt(probe->frame, 2, &alias) == XRT_MANAGED_OK && !alias);
        CHECK(xrt_managed_slot_drop(probe->frame, 1) == XRT_MANAGED_OK);
        if (probe->batch_gate) {
            CHECK(xrt_managed_slot_borrow(probe->frame, 2, &alias) == XRT_MANAGED_OK &&
                xrt_connect_socket_borrow(alias, probe->binding.plan, &fd));
            CHECK(xr_socket_send(fd, &probe->batch_index, sizeof(probe->batch_index)) == 1);
            if (probe->batch_index % 2 == 0) {
                size_t finalizers = xrt_billing_finalizer_count(billing);
                CHECK(finalizers && xrt_connect_socket_close(alias, probe->binding.plan) == XRT_MANAGED_OK);
                CHECK(!xrt_connect_socket_borrow(alias, probe->binding.plan, &fd));
                if (!probe->batch_index) {
                    XrtConnectDeadlines unused = {.read_ms=1234,.write_ms=5678};
                    bool changed = true;
                    CHECK(xrt_connect_socket_set_deadline(alias, probe->binding.plan, 0, 2, &changed) ==
                        XRT_MANAGED_OK && !changed);
                    CHECK(xrt_connect_socket_deadlines(alias, probe->binding.plan, &unused) == XRT_MANAGED_CLOSED &&
                        unused.read_ms == 1234 && unused.write_ms == 5678);
                }
                CHECK(xrt_billing_finalizer_count(billing) == finalizers - 1);
                CHECK(xrt_connect_socket_close(alias, probe->binding.plan) == XRT_MANAGED_OK);
                CHECK(xrt_billing_finalizer_count(billing) == finalizers - 1);
            }
        } else {
            CHECK(socket_is_open(fd));
            CHECK(xrt_billing_finalizer_count(billing) == 1);
        }
        CHECK(xrt_managed_slot_drop(probe->frame, 2) == XRT_MANAGED_OK);
        if (!probe->batch_gate) {
            CHECK(!socket_is_open(fd));
            CHECK(!xrt_billing_finalizer_count(billing));
        }
    } else {
        CHECK(!xrt_billing_finalizer_count(billing));
        xr_socket_t fd = XR_INVALID_SOCKET;
        CHECK(!xrt_connect_socket_borrow(owner, probe->binding.plan, &fd) &&
            status == (probe->mode == REFUSE ? XR_OS_CONNECT_REFUSED : XR_OS_CONNECT_TIMEOUT));
        CHECK(xrt_connect_socket_close(owner, probe->binding.plan) == XRT_MANAGED_OK);
        CHECK(!xrt_billing_finalizer_count(billing));
    }
    return (XrtTaskStep){0};
}

static XrtTaskStep begin_connect(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    Probe *probe = context;
    CHECK(!count);
    probe->root = xrt_native_managed_root(1);
    CHECK(xrt_managed_frame_enter(probe->root, 3, &probe->frame) == XRT_MANAGED_OK);
    slot_keep(probe->frame, 0, xrt_native_string_create("127.0.0.1", sizeof("127.0.0.1") - 1, 1));
    XrtManagedHeader *address = NULL;
    CHECK(xrt_managed_slot_borrow(probe->frame, 0, &address) == XRT_MANAGED_OK && address);
    probe->deadline = xr_time_monotonic_ms() + (probe->mode == DEADLINE ? 250u : 3000u);
    XrOsConnectStatus status;
    if (probe->mode == ACCEPT && !probe->batch_gate) {
        XrtBillingOwner *billing = NULL;
        CHECK(xrt_native_values_prepare(xrt_value_root_active(), &billing) == XRT_MANAGED_OK);
        xrt_billing_owner_fail_after(billing, 0);
        XrtManagedHeader *refused = NULL;
        CHECK(xrt_native_connect_begin((const XrtStringBacking *)address, probe->port,
            (int64_t)probe->deadline, probe->binding, &probe->wait, &refused, &status) == XRT_MANAGED_OOM &&
            !probe->wait.request && !probe->wait.payload && !refused);
        xrt_billing_owner_fail_after(billing, SIZE_MAX);
    }
    XrtManagedHeader *immediate = NULL;
    CHECK(xrt_native_connect_begin((const XrtStringBacking *)address, probe->port,
        (int64_t)probe->deadline, probe->binding, &probe->wait, &immediate, &status) == XRT_MANAGED_OK);
    CHECK(status == XR_OS_CONNECT_PENDING && probe->wait.ready == XRT_TASK_PARKED && probe->wait.payload && !immediate);
    if (probe->batch_gate) {
        Probe *gate = probe->batch_gate;
        xr_mutex_lock(&gate->lock);
        if (++gate->submitted == CONNECT_BATCH) {
            gate->released = true;
            xr_cond_broadcast(&gate->changed);
        }
        xr_mutex_unlock(&gate->lock);
    }
    if (probe->mode == CANCEL)
        CHECK(xrt_sched_spawn(xrt_execution_tasks(), cancel_connect, probe, 0, NULL, 0, &probe->peer) ==
            XRT_MANAGED_OK);
    return (XrtTaskStep){.wait_for=probe->wait.ready,.resume=finish_connect,.frame=probe,
        .drop_frame=drop_receiver,.wait_source=1};
}

static const size_t socket_owner_offset = 0;
static const XrtValueImageType socket_types[] = {
    {.kind=XRT_VALUE_RECORD,.size=1,.alignment=1},
    {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.element=1,
        .class_storage=XR_NATIVE_DECLARATION_NET_CONN_STORAGE},
};
static const XrtValueImage socket_image = {.types=socket_types,.type_count=2,
    .owned_offsets=&socket_owner_offset,.owned_count=1};

static XrtValueImagePlans *socket_binding(XrtBoundClass *binding) {
    XrtBillingOwner *billing = NULL;
    XrtValueImagePlans *plans = NULL;
    CHECK(xrt_native_values_prepare(xrt_value_root_active(), &billing) == XRT_MANAGED_OK);
    CHECK(xrt_value_image_bind(billing, &socket_image, (XrtManagedLease){0}, &plans) == XRT_MANAGED_OK);
    CHECK(xrt_value_image_class(plans, 2, binding) == XRT_MANAGED_OK);
    return plans;
}

#include "test_native_read_into.inc.c"
#include "test_native_tcp_read.inc.c"
#include "test_native_tcp_write.inc.c"
#include "test_native_udp_send.inc.c"
#include "test_native_udp_read.inc.c"

static void connect_run(void *context) {
    Probe *probe = context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    XrtValueImagePlans *plans = socket_binding(&probe->binding);
    CHECK(xrt_sched_spawn(s, begin_connect, probe, 0, NULL, 0, &probe->child) == XRT_MANAGED_OK);
    XrtTaskResult ready;
    CHECK(xrt_sched_await(s, probe->child, &ready) == XRT_MANAGED_OK && !probe->frame &&
        !probe->wait.request);
    CHECK(ready.kind == (probe->mode == CANCEL ? XRT_TASK_CANCELLED : XRT_TASK_VALUE));
    CHECK(xrt_sched_release(s, probe->child) == XRT_MANAGED_OK);
    if (probe->mode == CANCEL) {
        CHECK(xrt_sched_release(s, probe->peer) == XRT_MANAGED_OK);
        xr_mutex_lock(&probe->lock);
        CHECK(probe->entered && !probe->released);
        probe->released = true;
        xr_cond_broadcast(&probe->changed);
        xr_mutex_unlock(&probe->lock);
    }
    xrt_value_image_drop(&plans);
}

/* Gate the first provider call until the same execution has enrolled
 * every independent waiter, then let the real socket readiness drive them. */
static void connect_batch(void *context) {
    Probe *probes = context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    XrtBoundClass binding = {0};
    XrtValueImagePlans *plans = socket_binding(&binding);
    for (size_t i = 0; i < CONNECT_BATCH; ++i) {
        probes[i].binding = binding;
        CHECK(xrt_sched_spawn(s, begin_connect, &probes[i], 0, NULL, 0, &probes[i].child) ==
            XRT_MANAGED_OK);
    }
    for (size_t i = 0; i < CONNECT_BATCH; ++i) {
        Probe *probe = &probes[i];
        XrtTaskResult ready;
        CHECK(xrt_sched_await(s, probe->child, &ready) == XRT_MANAGED_OK && ready.kind == XRT_TASK_VALUE);
        CHECK(!probe->frame && !probe->wait.request);
        CHECK(xrt_sched_release(s, probe->child) == XRT_MANAGED_OK);
    }
    CHECK(probes[0].batch_gate->submitted == CONNECT_BATCH);
    CHECK(!xrt_billing_finalizer_count(s->billing));
    check_batch_peers(probes[0].batch_gate->listener);
    xrt_value_image_drop(&plans);
}

static void connect_retired(void *context) {
    Probe *probe = context;
    CHECK(!xrt_execution_tasks()->core);
    if (probe->mode == CANCEL || probe->mode == DEADLINE)
        CHECK(probe->provider_fd != XR_INVALID_SOCKET && !socket_is_open(probe->provider_fd));
    probe->retired = true;
}

XR_FUNC void test_native_listener(const XrtLocationOwner *);
XR_FUNC void test_published_listener(const XrtLocationOwner *);
#ifdef XR_OS_POSIX
XR_FUNC void test_native_exec_fd(const char *);
XR_FUNC int test_native_exec_fd_child(const char *, const char *);
#endif

int main(int argc, char **argv) {
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    if (argc == 2 && argv[1][0] != '-' && rejection_probe(argv[1])) {
        XrtNativeTcpReadWait read = {.ready=XRT_TASK_PARKED};
        XrtNativeTcpWriteWait write = {.ready=XRT_TASK_PARKED};
        XrtNativeUdpReceiveWait receive = {.ready=XRT_TASK_PARKED};
        XrtNativeUdpSendWait send_wait = {.ready=XRT_TASK_PARKED};
        XrtNetReadResult result = {0};
        XrtNetReadInto into = {.prepared=true};
        XrtPlace place = {0};
        REJECT_PROVEN("a TCP read delivers to an empty result after wake", xrt_net_tcp_read_collect(&read, &result));
        REJECT_PROVEN("a TCP write finishes a woken wait", xrt_native_net_tcp_write_finish(&write, 1));
        REJECT_PROVEN("a datagram receive finishes a woken wait",
            xrt_native_net_udp_receive_into_finish(&receive, &into, place, 1));
        REJECT_PROVEN("a datagram send finishes a woken wait", xrt_native_net_udp_send_finish(&send_wait, 1));
        REJECT_PROVEN("a readInto reservation starts empty", xrt_net_read_into_prepare(&into, place, 8));
        REJECT_PROVEN("a listener reports its OS error to a result", xrt_listener_last_errno(NULL, NULL, NULL));
        REJECT_PROVEN("a poller lookup writes an empty output", xrt_net_poller_for_execution(NULL, NULL, NULL));
        REJECT_PROVEN("a connection reports its descriptor through its own plan", xrt_connect_socket_fd(NULL, NULL, NULL));
        REJECT_PROVEN("a datagram starts with an empty output and a verified socket",
            xrt_udp_receive_begin(NULL, NULL, NULL, NULL, 1, 1));
        REJECT_PROVEN("a datagram is finished once after it completed", xrt_datagram_finish(NULL, NULL));
        REJECT_PROVEN("a TCP read starts with an empty output and a verified socket",
            xrt_tcp_read_begin_billed(NULL, NULL, NULL, NULL, 1, NULL));
        REJECT_PROVEN("a TCP write is finished once after it completed", xrt_tcp_write_finish(NULL, NULL));
        REJECT_PROVEN("a TLS context plan lookup fills an empty output", xrt_native_tls_context_plan(NULL, 0, NULL, NULL));
        REJECT_PROVEN("a connection names its call", xrt_native_net_connect_begin(NULL, NULL, NULL, 1));
        REJECT_PROVEN("an accept names its call", xrt_native_net_accept_begin(NULL, NULL, NULL, 1));
        return 1;
    }
#endif
#ifdef XR_OS_POSIX
    if (argc == 4 && !strcmp(argv[1], "--check-accepted-fd")) return test_native_exec_fd_child(argv[2], argv[3]);
#endif
    const bool udp4 = argc == 2 && !strcmp(argv[1], "--udp-receive-v4");
    const bool udp6 = argc == 2 && !strcmp(argv[1], "--udp-receive-v6");
    const bool published = argc == 2 && !strcmp(argv[1], "--published-listener");
    const bool duplex = argc == 2 && !strcmp(argv[1], "--tcp-duplex");
    CHECK(argc == 1 || udp4 || udp6 || published || duplex);
#ifdef XR_OS_POSIX
    if (argc == 1) test_native_exec_fd(argv[0]);
#endif
    CHECK(xr_winsock_init() == 0);
    XrtSourceLocation source={.path="connect",.path_length=7,.line=1,.column=1};
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(&source, 1, &locations) == XRT_LOCATION_OK);
    if (udp4 || udp6 || published || duplex) {
        int result = 0;
        if (duplex) { test_tcp_read(locations); test_tcp_write(locations); }
        else if (published) test_published_listener(locations);
        else result = test_udp_read(locations, udp6);
        xrt_locations_release(locations);
        xr_winsock_cleanup();
        return result;
    }
    const ConnectMode modes[] = {ACCEPT, REFUSE, DEADLINE, CANCEL};
    for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); ++i) {
        Probe probe = {.mode=modes[i],.provider_fd=XR_INVALID_SOCKET};
        probe.listener = listener(&probe.port);
        if (probe.mode == REFUSE) {
            CHECK(xr_closesocket(probe.listener) == 0);
            probe.listener = XR_INVALID_SOCKET;
        }
        xr_mutex_init(&probe.lock);
        xr_cond_init(&probe.changed);
        if (probe.mode == CANCEL || probe.mode == DEADLINE)
            atomic_store_explicit(&gated, &probe, memory_order_release);
        XrtTestRetirementHook retirement = {.retiring=connect_retired,.context=&probe};
        XrtValueRoot values = {0};
        XrtExecutionFailure failure = {0};
        CHECK(xrt_run_embedded_test_action(locations, &failure, connect_run, &probe, &values,
            xr_os_io_file_metadata_close, &retirement, NULL, (XrtTestActionOptions){0}) == XRT_EXECUTION_COMPLETED);
        CHECK(probe.retired && xrt_value_root_empty(&values));
        atomic_store_explicit(&gated, NULL, memory_order_release);
        xr_cond_destroy(&probe.changed);
        xr_mutex_destroy(&probe.lock);
        if (probe.listener != XR_INVALID_SOCKET) CHECK(xr_closesocket(probe.listener) == 0);
    }
    Probe gate = {0}, probes[CONNECT_BATCH] = {0};
    gate.listener = listener(&gate.port);
    xr_mutex_init(&gate.lock);
    xr_cond_init(&gate.changed);
    for (size_t i = 0; i < CONNECT_BATCH; ++i)
        probes[i] = (Probe){.batch_gate=&gate,.batch_index=(uint8_t)i,.port=gate.port};
    atomic_store_explicit(&gated, &gate, memory_order_release);
    XrtValueRoot values = {0};
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded_owned(locations, &failure, connect_batch, probes, &values) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&values) && gate.entered);
    atomic_store_explicit(&gated, NULL, memory_order_release);
    xr_cond_destroy(&gate.changed);
    xr_mutex_destroy(&gate.lock);
    CHECK(xr_closesocket(gate.listener) == 0);
    test_tcp_read(locations);
    test_tcp_write(locations);
    test_udp_send(locations);
    test_native_listener(locations);
    xrt_locations_release(locations);
    xr_winsock_cleanup();
}
