/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */

typedef enum ConnectState { CONNECT_PENDING, CONNECT_DONE, CONNECT_REVOKED } ConnectState;

typedef struct XrtConnectRequest {
    struct XrtConnectRequest *next;
    XrtScheduler *scheduler;
    XrtBillingOwner *billing;
    _Atomic(unsigned) references;
    XrtTaskPark park;
    ConnectState state;
    XrtManagedStatus managed;
    XrOsConnectStatus status;
    uint64_t deadline;
    xr_socket_t descriptor;
    uint16_t port;
    char literal[XR_OS_RESOLVE_ADDRESS_TEXT];
#ifdef XR_OS_WINDOWS
    XrOsConnectOperation operation;
    xr_socket_t pending_descriptor;
    struct XrtConnectRequest *active_next, **active_link;
#endif
} XrtConnectRequest;

typedef struct XrtConnectService {
    XrtScheduler *scheduler;
    xr_thread_t worker;
    XrtConnectRequest *first, *last;
#ifdef XR_OS_WINDOWS
    HANDLE port;
#else
    int interrupt[2];
#endif
    bool closing;
} XrtConnectService;

typedef enum ConnectTransport {
    CONNECT_CLOSED, CONNECT_TCP, CONNECT_UPGRADE, CONNECT_ENCRYPTED,
    CONNECT_DATAGRAM
} ConnectTransport;

typedef struct XrtNetDescriptor XrtNetDescriptor;

struct XrtTcpRead {
    XrtBillingOwner *billing;
    XrtNetDescriptor *socket;
    XrtNetPoller *poller;
    XrtManagedHeader *connection;
    XrtNetReadiness *waiting; /* Published under the connection's transport lock. */
    uint64_t deadline;
    XrtManagedStatus status;
    XrtTcpReadResult result;
    bool complete;
};

struct XrtTcpWrite {
    XrtBillingOwner *billing;
    XrtNetDescriptor *socket;
    XrtNetPoller *poller;
    XrtManagedHeader *connection;
    XrtNetReadiness *waiting;
    uint64_t deadline;
    size_t length;
    XrtManagedStatus status;
    XrtTcpWriteResult result;
    bool complete;
};

/* The poller can retire its descriptor reference on any thread. It never
 * owns a guest connection or accesses the task's send or payload. */
struct XrtNetDescriptor {
    XrtBillingOwner *billing;
    xr_socket_t descriptor;
    atomic_size_t references;
};

static bool net_descriptor_retain(void *context) {
    XrtNetDescriptor *socket = context;
    size_t refs = atomic_load_explicit(&socket->references, memory_order_relaxed);
    while (refs && refs != SIZE_MAX) {
        if (atomic_compare_exchange_weak_explicit(&socket->references, &refs, refs + 1,
            memory_order_relaxed, memory_order_relaxed)) return true;
    }
    return false;
}

static void net_descriptor_drop(void *context) {
    XrtNetDescriptor *socket = context;
    if (!socket || atomic_fetch_sub_explicit(&socket->references, 1, memory_order_acq_rel) != 1) return;
    if (socket->descriptor != XR_INVALID_SOCKET) {
        /* The peer sees the close at once and may read the live handle count. */
        xrt_billing_finalizer_unregister(socket->billing);
        xr_os_connect_close(&socket->descriptor);
    }
    XrtBillingOwner *billing = socket->billing;
    xrt_managed_metadata_free(billing, socket, sizeof(*socket));
    xrt_billing_owner_drop(billing);
}

typedef struct XrtDatagramWatch {
    struct XrtDatagramWatch *next;
    XrtNetReadiness *waiting;
} XrtDatagramWatch;

typedef struct XrtConnectSocket {
    XrtManagedHeader header;
    int64_t execution_id;
    xr_lock_t transport_lock;
    xr_socket_t descriptor;
    XrtManagedHeader *encrypted;
    XrtTcpRead *reader;
    XrtTcpWrite *writer;
    XrtDatagramWatch *datagrams, *datagram_reader;
    XrtNetDescriptor *shared_descriptor;
    XrOsUdpPeer last_peer;
    XrtNetReadiness *secure_io_wait;
    XrOsConnectStatus status;
    /* The public descriptor snapshot survives an upgrade that transfers the handle to TLS. */
    int64_t socket_id;
    XrNetErrorKind last_code;
    int last_errno;
    ConnectTransport transport;
    XrtConnectDeadlines deadlines;
    bool established_tls;
    bool read_shutdown, write_shutdown;
} XrtConnectSocket;

static XrtManagedStatus net_descriptor_create(XrtBillingOwner *billing, xr_socket_t descriptor, XrtNetDescriptor **out) {
    void *memory = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(billing,sizeof(XrtNetDescriptor),&memory);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_billing_owner_retain(billing)) {
        xrt_managed_metadata_free(billing,memory,sizeof(XrtNetDescriptor));
        return XRT_MANAGED_REFCOUNT;
    }
    XrtNetDescriptor *socket = memory;
    socket->billing = billing;
    socket->descriptor = descriptor;
    atomic_init(&socket->references,1);
    *out = socket;
    return XRT_MANAGED_OK;
}

/* With transport_lock held, the connection retains one descriptor and each
 * direction takes an independent reference. Poll registrations retain it too. */
static XrtManagedStatus connect_hold_descriptor(XrtConnectSocket *owner, XrtNetDescriptor **out) {
    if (!owner->shared_descriptor) {
        XrtManagedStatus status = net_descriptor_create(owner->header.ops->billing,owner->descriptor,&owner->shared_descriptor);
        if (status != XRT_MANAGED_OK) return status;
    }
    if (!net_descriptor_retain(owner->shared_descriptor)) return XRT_MANAGED_REFCOUNT;
    *out = owner->shared_descriptor;
    return XRT_MANAGED_OK;
}

/* Store one terminal operation's portable and raw results together under
 * transport_lock, or while the fresh socket is still unpublished. */
static void connect_record(XrtConnectSocket *owner, XrNetErrorKind code, int error) {
    owner->last_code = code;
    owner->last_errno = error;
}

/* Move the active owner under the same hold used by upgrade and raw loan.
 * Its provider finalizer runs outside the hold. */
static void connect_socket_close(XrtConnectSocket *owner) {
    xr_lock_acquire(&owner->transport_lock);
    XrtNetDescriptor *shared = owner->shared_descriptor;
    xr_socket_t descriptor = shared ? XR_INVALID_SOCKET : owner->descriptor;
    XrtManagedHeader *encrypted = owner->encrypted;
    owner->shared_descriptor = NULL;
    owner->descriptor = XR_INVALID_SOCKET;
    owner->encrypted = NULL;
    if (owner->transport != CONNECT_CLOSED) connect_record(owner, XR_NETERR_CLOSED, 0);
    owner->transport = CONNECT_CLOSED;
    if (owner->reader) xrt_net_ready_cancel(owner->reader->waiting);
    if (owner->writer) xrt_net_ready_cancel(owner->writer->waiting);
    for (XrtDatagramWatch *watch = owner->datagrams; watch; watch = watch->next)
        xrt_net_ready_cancel(watch->waiting);
    xrt_net_ready_cancel(owner->secure_io_wait);
    xr_lock_release(&owner->transport_lock);
    if (descriptor != XR_INVALID_SOCKET) {
        xrt_billing_finalizer_unregister(owner->header.ops->billing);
        xr_os_connect_close(&descriptor);
    }
    net_descriptor_drop(shared);
    xrt_managed_drop(encrypted);
}

static void connect_socket_drop(XrtManagedHeader *header, void *context) {
    (void)context;
    connect_socket_close((XrtConnectSocket *)header);
}

static XrtManagedStatus connect_socket_owners(XrtManagedHeader *header, void *unused,
    XrtManagedOwnerVisitor visit, void *context) {
    (void)unused;
    XrtConnectSocket *owner = (XrtConnectSocket *)header;
    xr_lock_acquire(&owner->transport_lock);
    XrtManagedStatus status = visit(context, &owner->encrypted);
    xr_lock_release(&owner->transport_lock);
    return status;
}

XR_FUNC XrtManagedStatus xrt_host_connect_bind(XrtBillingOwner *billing, XrtManagedLease identity,
    XrtManagedOps **empty) {
    XrtRuntimeTypePlan *plan = NULL;
    XrtRuntimeTypeSpec spec = {.fixed_size=sizeof(XrtConnectSocket),.alignment=_Alignof(XrtConnectSocket),
        .capacity_offset=SIZE_MAX,.drop_payload=connect_socket_drop,.code=identity};
    XrtManagedStatus status = xrt_runtime_type_plan_new_dynamic(billing, &spec, connect_socket_owners, &plan);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(billing, plan, empty);
    xrt_runtime_type_plan_drop(plan);
    return status;
}

static bool connect_storage(const XrtValuePlan *plan) {
    XrtValuePlanSpec spec;
    return xrt_value_plan_view(plan, &spec) == XRT_MANAGED_OK && spec.kind == XRT_VALUE_CLASS &&
        spec.class_storage == XR_NATIVE_DECLARATION_NET_CONN_STORAGE;
}

/* Budgets account for allocations. Distinct executions can use the same budget. */
XR_FUNC int64_t xrt_net_actor_execution(const XrtBillingOwner *actor) {
    const XrtScheduler *scheduler = xrt_execution_tasks();
    const XrtValueRoot *active = xrt_value_root_active();
    if (!scheduler || !active || !xrt_native_values_has_billing(active, actor)) return 0;
    return active == scheduler->values || active->worker_execution_id == scheduler->execution_id ?
        scheduler->execution_id : 0;
}

XR_FUNC bool xrt_net_resource_billing(const XrtManagedHeader *header, int64_t execution_id,
    const XrtBillingOwner *actor) {
    if (!actor) return false;
    /* Standalone host kernels may operate on a standalone resource. An
     * execution must present its own nonzero identity even when budgets match. */
    if (!execution_id) return !xrt_execution_tasks() && header->ops->billing == actor;
    if (execution_id != xrt_net_actor_execution(actor)) return false;
    if (header->ops->billing == actor) return true;
    int32_t references = xr_signed_rc_read(&header->references);
    return references < 0 && references != XR_SIGNED_RC_IMMORTAL;
}

XR_FUNC bool xrt_connect_io_billing(const XrtManagedHeader *header, const XrtValuePlan *plan,
    const XrtBillingOwner *actor) {
    return connect_storage(plan) && xrt_class_backing_matches(header, plan) &&
        xrt_net_resource_billing(header, ((const XrtConnectSocket *)header)->execution_id, actor);
}

XR_FUNC bool xrt_connect_socket_binding_matches(XrtBoundClass binding) {
    return connect_storage(binding.plan) && xrt_class_ops_match(binding.ops, binding.plan);
}

XR_FUNC XrtManagedStatus xrt_connect_socket_prepare(XrtBoundClass binding, XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty && xrt_connect_socket_binding_matches(binding),
        "a connection is prepared into an empty output from its bound class");
    XrtManagedPending pending = {0};
    XrtManagedStatus status = xrt_managed_prepare(binding.ops, sizeof(XrtConnectSocket), &pending);
    if (status == XRT_MANAGED_OK) {
        XrtConnectSocket *socket = (XrtConnectSocket *)pending.value;
        socket->execution_id = xrt_net_actor_execution(binding.ops->billing);
        xr_lock_init(&socket->transport_lock);
        socket->descriptor = XR_INVALID_SOCKET;
        socket->status = XR_OS_CONNECT_OK;
        connect_record(socket, XR_NETERR_NONE, 0);
        socket->transport = CONNECT_CLOSED;
        socket->deadlines = (XrtConnectDeadlines){0};
        socket->established_tls = false;
        status = xrt_managed_commit(&pending, empty);
    }
    xrt_managed_abort(&pending);
    return status;
}

static void connect_socket_attach(XrtManagedHeader *header, xr_socket_t *owned, ConnectTransport transport) {
    XrtConnectSocket *socket = (XrtConnectSocket *)header;
    xr_lock_acquire(&socket->transport_lock);
    XR_CHECK(*owned != XR_INVALID_SOCKET && socket->transport == CONNECT_CLOSED &&
        socket->descriptor == XR_INVALID_SOCKET, "a fresh connection receives one live socket");
    socket->status = XR_OS_CONNECT_OK;
    xrt_billing_finalizer_register(header->ops->billing);
    socket->descriptor = *owned;
    socket->socket_id = (int64_t)*owned;
    socket->transport = transport;
    *owned = XR_INVALID_SOCKET;
    xr_lock_release(&socket->transport_lock);
}

XR_FUNC void xrt_connect_socket_attach(XrtManagedHeader *header, xr_socket_t *owned) {
    connect_socket_attach(header, owned, CONNECT_TCP);
}

static XrtManagedStatus connect_udp_open(XrtManagedHeader **output, XrtBoundClass binding,
    int64_t port, const XrtStringBacking *address, bool multicast, int64_t ttl, bool loopback) {
    XrtValueRoot *values = xrt_value_root_active();
    XRT_PROVEN(output && !*output && values && xrt_connect_socket_binding_matches(binding) &&
        xrt_backing_string_matches((const XrtManagedHeader *)address),
        "a UDP bind starts with a string address and an empty socket result");
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(values, &billing);
    if (status != XRT_MANAGED_OK) return status;
    if (billing != binding.ops->billing) return XRT_MANAGED_ARGUMENT;
    if (port < 0 || port > UINT16_MAX || address->length >= INET6_ADDRSTRLEN ||
        (multicast && (!port || ttl < 0 || ttl > UINT8_MAX)) ||
        memchr(address->bytes, 0, address->length)) return XRT_MANAGED_OK;

    XrtManagedHeader *owner = NULL;
    status = xrt_connect_socket_prepare(binding, &owner);
    if (status != XRT_MANAGED_OK) return status;
    xr_socket_t descriptor = XR_INVALID_SOCKET;
    const bool opened = multicast ?
        xr_os_udp_multicast_bind(address->bytes, (uint16_t)port, (uint8_t)ttl, loopback, &descriptor) :
        xr_os_udp_bind((uint16_t)port, address->bytes, &descriptor);
    if (opened) {
        status = net_descriptor_create(billing,descriptor,&((XrtConnectSocket *)owner)->shared_descriptor);
        if (status != XRT_MANAGED_OK) {
            xr_os_connect_close(&descriptor);
            xrt_managed_drop(owner);
            return status;
        }
        connect_socket_attach(owner, &descriptor, CONNECT_DATAGRAM);
        *output = owner;
    } else xrt_managed_drop(owner);
    return status;
}

XR_FUNC XrtManagedStatus xrt_net_udp_bind(XrtManagedHeader **output, XrtBoundClass binding,
    int64_t port, const XrtStringBacking *address) {
    return connect_udp_open(output, binding, port, address, false, 0, false);
}

XR_FUNC XrtManagedStatus xrt_net_udp_multicast_bind(XrtManagedHeader **output, XrtBoundClass binding,
    const XrtStringBacking *group, int64_t port, int64_t ttl, bool loopback) {
    return connect_udp_open(output, binding, port, group, true, ttl, loopback);
}

XR_FUNC bool xrt_connect_socket_borrow(const XrtManagedHeader *header, const XrtValuePlan *plan,
    xr_socket_t *descriptor) {
    if (!descriptor || !connect_storage(plan) || !xrt_class_backing_matches(header, plan)) return false;
    XrtConnectSocket *owner = (XrtConnectSocket *)header;
    xr_lock_acquire(&owner->transport_lock);
    xr_socket_t current = owner->transport == CONNECT_TCP && !owner->reader && !owner->writer ? owner->descriptor : XR_INVALID_SOCKET;
    xr_lock_release(&owner->transport_lock);
    if (current == XR_INVALID_SOCKET) return false;
    *descriptor = current;
    return true;
}

XR_FUNC XrtManagedStatus xrt_connect_socket_fd(const XrtManagedHeader *header,
    const XrtValuePlan *plan, int64_t *descriptor) {
    XRT_PROVEN(descriptor && connect_storage(plan) && xrt_class_backing_matches(header, plan),
        "a connection reports its descriptor through its own plan");
    XrtConnectSocket *owner = (XrtConnectSocket *)header;
    xr_lock_acquire(&owner->transport_lock);
    *descriptor = owner->transport == CONNECT_CLOSED ? -1 : owner->socket_id;
    xr_lock_release(&owner->transport_lock);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_connect_socket_close(XrtManagedHeader *header, const XrtValuePlan *plan) {
    XRT_PROVEN(connect_storage(plan) && xrt_class_backing_matches(header, plan),
        "a connection closes through its own plan");
    connect_socket_close((XrtConnectSocket *)header);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_connect_socket_shutdown(XrtManagedHeader *header, const XrtValuePlan *plan,
    int64_t direction, bool *shut_down) {
    XRT_PROVEN(shut_down && connect_storage(plan) && xrt_class_backing_matches(header, plan),
        "a connection shuts down through its own plan");
    *shut_down = false;
    if (direction < 0 || direction > 2) return XRT_MANAGED_OK;
    XrtConnectSocket *owner = (XrtConnectSocket *)header;
    xr_lock_acquire(&owner->transport_lock);
    xr_socket_t socket = XR_INVALID_SOCKET;
    switch (owner->transport) {
    case CONNECT_TCP: case CONNECT_DATAGRAM: socket = owner->descriptor; break;
    case CONNECT_ENCRYPTED: case CONNECT_UPGRADE: connect_record(owner, XR_NETERR_TLS, 0); break;
    case CONNECT_CLOSED: connect_record(owner, XR_NETERR_CLOSED, 0); break;
    }
    if (socket != XR_INVALID_SOCKET) {
        const int mode = direction == 0 ? XR_SHUT_RD : direction == 1 ? XR_SHUT_WR : XR_SHUT_RDWR;
        *shut_down = shutdown(socket, mode) == 0;
        if (*shut_down) {
            if (owner->transport == CONNECT_TCP) {
                /* A local half-close need not signal OS readiness. A racing
                 * registration observes the same flags under transport_lock. */
                if (direction != 1) {
                    owner->read_shutdown = true;
                    if (owner->reader) xrt_net_ready_cancel(owner->reader->waiting);
                }
                if (direction != 0) {
                    owner->write_shutdown = true;
                    if (owner->writer) xrt_net_ready_cancel(owner->writer->waiting);
                }
            }
            connect_record(owner, XR_NETERR_NONE, 0);
        } else {
            const int error = xr_get_socket_error();
            XrNetErrorKind code = XR_NETERR_IO;
            if (error == XR_EBADF || error == XR_ENOTCONN) code = XR_NETERR_CLOSED;
            else if (error == XR_ECONNRESET || error == XR_EPIPE) code = XR_NETERR_RESET;
            connect_record(owner, code, error);
        }
    }
    xr_lock_release(&owner->transport_lock);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_connect_socket_set_deadline(XrtManagedHeader *header, const XrtValuePlan *plan,
    int64_t deadline, int64_t direction, bool *changed) {
    XRT_PROVEN(changed && connect_storage(plan) && xrt_class_backing_matches(header, plan),
        "a connection takes its deadline through its own plan");
    *changed = false;
    if (deadline < 0 || direction < 0 || direction > 2) return XRT_MANAGED_OK;
    XrtConnectSocket *owner = (XrtConnectSocket *)header;
    xr_lock_acquire(&owner->transport_lock);
    if (owner->transport != CONNECT_CLOSED) {
        if (direction != 1) owner->deadlines.read_ms = (uint64_t)deadline;
        if (direction != 0) owner->deadlines.write_ms = (uint64_t)deadline;
        *changed = true;
    }
    xr_lock_release(&owner->transport_lock);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_connect_socket_deadlines(const XrtManagedHeader *header, const XrtValuePlan *plan,
    XrtConnectDeadlines *snapshot) {
    XRT_PROVEN(snapshot && connect_storage(plan) && xrt_class_backing_matches(header, plan),
        "a connection reports its deadlines through its own plan");
    XrtConnectSocket *owner = (XrtConnectSocket *)header;
    xr_lock_acquire(&owner->transport_lock);
    const bool live = owner->transport != CONNECT_CLOSED;
    if (live) *snapshot = owner->deadlines;
    xr_lock_release(&owner->transport_lock);
    return live ? XRT_MANAGED_OK : XRT_MANAGED_CLOSED;
}

XR_FUNC bool xrt_connect_socket_status(const XrtManagedHeader *header, const XrtValuePlan *plan,
    XrOsConnectStatus *status) {
    if (!status || !connect_storage(plan) || !xrt_class_backing_matches(header, plan)) return false;
    *status = ((const XrtConnectSocket *)header)->status;
    return true;
}

static XrNetErrorKind connect_last_code(XrOsConnectStatus status) {
    switch (status) {
    case XR_OS_CONNECT_OK: return XR_NETERR_NONE;
    case XR_OS_CONNECT_TIMEOUT: return XR_NETERR_TIMEOUT;
    case XR_OS_CONNECT_RESET: return XR_NETERR_RESET;
    case XR_OS_CONNECT_REFUSED: return XR_NETERR_REFUSED;
    case XR_OS_CONNECT_INVALID: return XR_NETERR_INVALID;
    case XR_OS_CONNECT_IO: return XR_NETERR_IO;
    default:
        XRT_PROVEN(false, "a connection reports a terminal connect outcome");
        XR_UNREACHABLE();
    }
}

XR_FUNC XrtManagedStatus xrt_connect_socket_udp_peer(const XrtManagedHeader *header,
    const XrtValuePlan *plan, XrOsUdpPeer *peer) {
    XRT_PROVEN(peer && connect_storage(plan) && xrt_class_backing_matches(header, plan),
        "a connection reports its datagram peer through its own plan");
    XrtConnectSocket *owner = (XrtConnectSocket *)header;
    xr_lock_acquire(&owner->transport_lock);
    *peer = owner->last_peer;
    xr_lock_release(&owner->transport_lock);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_connect_socket_last_code(const XrtManagedHeader *header,
    const XrtValuePlan *plan, int64_t *code) {
    XRT_PROVEN(code && connect_storage(plan) && xrt_class_backing_matches(header, plan),
        "a connection reports its last error through its own plan");
    XrtConnectSocket *owner = (XrtConnectSocket *)header;
    xr_lock_acquire(&owner->transport_lock);
    *code = owner->last_code;
    xr_lock_release(&owner->transport_lock);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_connect_socket_last_errno(const XrtManagedHeader *header,
    const XrtValuePlan *plan, int64_t *error) {
    XRT_PROVEN(error && connect_storage(plan) && xrt_class_backing_matches(header, plan),
        "a connection reports its OS error through its own plan");
    XrtConnectSocket *owner = (XrtConnectSocket *)header;
    xr_lock_acquire(&owner->transport_lock);
    *error = owner->last_errno;
    xr_lock_release(&owner->transport_lock);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_connect_socket_record_invalid(XrtManagedHeader *header, const XrtValuePlan *plan) {
    XRT_PROVEN(connect_storage(plan) && xrt_class_backing_matches(header, plan),
        "a connection records a rejected input through its own plan");
    XrtConnectSocket *owner = (XrtConnectSocket *)header;
    xr_lock_acquire(&owner->transport_lock);
    connect_record(owner, owner->transport == CONNECT_CLOSED ? XR_NETERR_CLOSED : XR_NETERR_INVALID, 0);
    xr_lock_release(&owner->transport_lock);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_connect_socket_is_tls(const XrtManagedHeader *header,
    const XrtValuePlan *plan, bool *tls) {
    XRT_PROVEN(tls && connect_storage(plan) && xrt_class_backing_matches(header, plan),
        "a connection reports its TLS state through its own plan");
    XrtConnectSocket *owner = (XrtConnectSocket *)header;
    xr_lock_acquire(&owner->transport_lock);
    *tls = owner->established_tls;
    xr_lock_release(&owner->transport_lock);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_connect_upgrade_begin(XrtManagedHeader *header,
    const XrtValuePlan *plan, XrtConnectUpgrade *empty) {
    XRT_PROVEN(empty && !empty->connection && !empty->charged &&
        connect_storage(plan) && xrt_class_backing_matches(header, plan),
        "an upgrade starts from an empty record with a connection of its own plan");
    if (!xrt_managed_retain(header)) return XRT_MANAGED_REFCOUNT;
    XrtConnectSocket *owner = (XrtConnectSocket *)header;
    xr_lock_acquire(&owner->transport_lock);
    XrtManagedStatus status = XRT_MANAGED_CLOSED;
    XrtNetDescriptor *shared = NULL;
    if (owner->transport == CONNECT_TCP && !owner->reader && !owner->writer &&
        (!owner->shared_descriptor || atomic_load_explicit(&owner->shared_descriptor->references,memory_order_acquire) == 1)) {
        shared = owner->shared_descriptor;
        owner->shared_descriptor = NULL;
        if (shared) shared->descriptor = XR_INVALID_SOCKET; /* The TLS loan takes the same finalizer charge. */
        *empty = (XrtConnectUpgrade){header, owner->descriptor, true};
        owner->descriptor = XR_INVALID_SOCKET;
        owner->transport = CONNECT_UPGRADE;
        status = XRT_MANAGED_OK;
    }
    xr_lock_release(&owner->transport_lock);
    net_descriptor_drop(shared);
    if (status != XRT_MANAGED_OK) xrt_managed_drop(header);
    return status;
}

XR_FUNC bool xrt_connect_upgrade_move_charge(XrtConnectUpgrade *upgrade, XrtBillingOwner *billing) {
    if (!upgrade || !upgrade->connection || !upgrade->charged || upgrade->descriptor != XR_INVALID_SOCKET ||
            upgrade->connection->ops->billing != billing) return false;
    upgrade->charged = false;
    return true;
}

XR_FUNC bool xrt_connect_upgrade_live(const XrtConnectUpgrade *upgrade) {
    if (!upgrade || !upgrade->connection) return false;
    XrtConnectSocket *owner = (XrtConnectSocket *)upgrade->connection;
    xr_lock_acquire(&owner->transport_lock);
    bool live = owner->transport == CONNECT_UPGRADE;
    xr_lock_release(&owner->transport_lock);
    return live;
}

static void connect_upgrade_retire(XrtConnectUpgrade *upgrade) {
    XrtManagedHeader *connection = upgrade->connection;
    if (upgrade->charged) xrt_billing_finalizer_unregister(connection->ops->billing);
    xr_os_connect_close(&upgrade->descriptor);
    *upgrade = (XrtConnectUpgrade){0};
    xrt_managed_drop(connection);
}

XR_FUNC XrtManagedStatus xrt_connect_upgrade_finish(XrtConnectUpgrade *upgrade, XrtManagedHeader **secure) {
    XRT_PROVEN(upgrade && upgrade->connection && !upgrade->charged && upgrade->descriptor == XR_INVALID_SOCKET &&
        secure && *secure && (*secure)->ops->billing == upgrade->connection->ops->billing,
        "an upgrade finishes with a moved socket and a secure carrier of its own execution");
    XrtConnectSocket *owner = (XrtConnectSocket *)upgrade->connection;
    /* Publish this synchronized leaf before installing it. A concurrent
     * publication walk may already have visited the connection's empty edge. */
    XrtManagedStatus published = xrt_managed_publish(owner->header.ops->billing, *secure);
    if (published != XRT_MANAGED_OK) return published;
    xr_lock_acquire(&owner->transport_lock);
    XrtManagedStatus status = XRT_MANAGED_CLOSED;
    if (owner->transport == CONNECT_UPGRADE) {
        owner->encrypted = *secure;
        *secure = NULL;
        owner->transport = CONNECT_ENCRYPTED;
        owner->established_tls = true;
        connect_record(owner, XR_NETERR_NONE, 0);
        status = XRT_MANAGED_OK;
    }
    xr_lock_release(&owner->transport_lock);
    connect_upgrade_retire(upgrade);
    return status;
}

XR_FUNC void xrt_connect_upgrade_fail(XrtConnectUpgrade *upgrade, XrNetErrorKind code, int error) {
    if (!upgrade || !upgrade->connection) return;
    XrtConnectSocket *owner = (XrtConnectSocket *)upgrade->connection;
    xr_lock_acquire(&owner->transport_lock);
    if (owner->transport == CONNECT_UPGRADE) {
        connect_record(owner, code, error);
        owner->transport = CONNECT_CLOSED;
    }
    xr_lock_release(&owner->transport_lock);
    connect_upgrade_retire(upgrade);
}

XR_FUNC void xrt_connect_upgrade_drop(XrtConnectUpgrade *upgrade) {
    xrt_connect_upgrade_fail(upgrade, XR_NETERR_CLOSED, 0);
}

static XrtManagedStatus connect_secure_acquire(XrtManagedHeader *header, const XrtValuePlan *plan,
    XrtManagedHeader **empty, uint64_t *deadline, bool write) {
    XRT_PROVEN(empty && !*empty && connect_storage(plan) && xrt_class_backing_matches(header, plan),
        "a secure carrier is lent into an empty output through its own plan");
    XrtConnectSocket *owner = (XrtConnectSocket *)header;
    xr_lock_acquire(&owner->transport_lock);
    XrtManagedStatus status = XRT_MANAGED_CLOSED;
    if (owner->transport == CONNECT_ENCRYPTED) {
        if (xrt_managed_retain(owner->encrypted)) {
            *empty = owner->encrypted;
            uint64_t stored = write ? owner->deadlines.write_ms : owner->deadlines.read_ms;
            if (deadline && stored && stored < *deadline) *deadline = stored;
            status = XRT_MANAGED_OK;
        } else status = XRT_MANAGED_REFCOUNT;
    } else if (deadline) {
        /* An operation without a carrier ends at once and reports why. */
        connect_record(owner, owner->transport == CONNECT_CLOSED ? XR_NETERR_CLOSED : XR_NETERR_INVALID, 0);
        status = XRT_MANAGED_OK;
    }
    xr_lock_release(&owner->transport_lock);
    return status;
}

XR_FUNC XrtManagedStatus xrt_connect_secure_acquire(XrtManagedHeader *header, const XrtValuePlan *plan,
    XrtManagedHeader **empty) {
    return connect_secure_acquire(header, plan, empty, NULL, false);
}

XR_FUNC XrtManagedStatus xrt_connect_secure_read_acquire(XrtManagedHeader *header, const XrtValuePlan *plan,
    XrtManagedHeader **empty, uint64_t *deadline) {
    XRT_PROVEN(deadline && *deadline, "a secure read names its deadline");
    return connect_secure_acquire(header, plan, empty, deadline, false);
}

XR_FUNC XrtManagedStatus xrt_connect_secure_write_acquire(XrtManagedHeader *header, const XrtValuePlan *plan,
    XrtManagedHeader **empty, uint64_t *deadline) {
    XRT_PROVEN(deadline && *deadline, "a secure write names its deadline");
    return connect_secure_acquire(header, plan, empty, deadline, true);
}

static bool connect_secure_io_current(const XrtConnectSocket *owner, const XrtManagedHeader *carrier) {
    return owner->transport == CONNECT_ENCRYPTED && owner->encrypted == carrier;
}

XR_FUNC bool xrt_connect_secure_io_lock(XrtManagedHeader *header, const XrtManagedHeader *carrier) {
    XrtConnectSocket *owner = (XrtConnectSocket *)header;
    xr_lock_acquire(&owner->transport_lock);
    if (connect_secure_io_current(owner, carrier)) return true;
    xr_lock_release(&owner->transport_lock);
    return false;
}

XR_FUNC void xrt_connect_secure_io_unlock(XrtManagedHeader *header) {
    xr_lock_release(&((XrtConnectSocket *)header)->transport_lock);
}

static void connect_tls_watch_locked(XrtConnectSocket *owner, XrtNetReadiness *waiting, bool live) {
    if (live) {
        XR_CHECK(waiting && !owner->secure_io_wait, "one claimed TLS operation publishes its wait once");
        owner->secure_io_wait = waiting;
    } else xrt_net_ready_cancel(waiting);
}

XR_FUNC void xrt_connect_secure_io_watch(XrtManagedHeader *header, const XrtManagedHeader *carrier,
    XrtNetReadiness *waiting) {
    XrtConnectSocket *owner = (XrtConnectSocket *)header;
    xr_lock_acquire(&owner->transport_lock);
    connect_tls_watch_locked(owner, waiting, connect_secure_io_current(owner, carrier));
    xr_lock_release(&owner->transport_lock);
}

/* The handshake has the descriptor until publication. An alias can still
 * close the connection before or after the handshake registers its wait. */
XR_FUNC void xrt_connect_upgrade_watch(const XrtConnectUpgrade *upgrade, XrtNetReadiness *waiting) {
    XrtConnectSocket *owner = (XrtConnectSocket *)upgrade->connection;
    xr_lock_acquire(&owner->transport_lock);
    connect_tls_watch_locked(owner, waiting, owner->transport == CONNECT_UPGRADE);
    xr_lock_release(&owner->transport_lock);
}

XR_FUNC void xrt_connect_secure_io_unwatch(XrtManagedHeader *header, XrtNetReadiness *waiting) {
    XrtConnectSocket *owner = (XrtConnectSocket *)header;
    xr_lock_acquire(&owner->transport_lock);
    XR_CHECK(!owner->secure_io_wait || owner->secure_io_wait == waiting,
        "only the claimed TLS operation clears its wait");
    owner->secure_io_wait = NULL;
    xr_lock_release(&owner->transport_lock);
}

/* The I/O task keeps its own reference to the authenticated carrier.
 * Explicit close can clear the connection's reference first. */
XR_FUNC void xrt_connect_secure_io_complete(XrtManagedHeader *header, const XrtManagedHeader *carrier,
    const XrNetErrorKind *code, bool retired) {
    XrtConnectSocket *owner = (XrtConnectSocket *)header;
    XrtManagedHeader *release = NULL;
    xr_lock_acquire(&owner->transport_lock);
    if (connect_secure_io_current(owner, carrier)) {
        if (code) connect_record(owner, *code, 0);
        if (retired) {
            XR_CHECK(!owner->secure_io_wait, "retire TLS only after the operation detaches its readiness");
            if (!code) connect_record(owner, XR_NETERR_CLOSED, 0);
            release = owner->encrypted;
            owner->encrypted = NULL;
            owner->transport = CONNECT_CLOSED;
        }
    }
    xr_lock_release(&owner->transport_lock);
    xrt_managed_drop(release);
}

/* The transport maps ordinary readiness outcomes, including socket errors.
 * Only provider allocation failures propagate through the managed status. */
static XrtManagedStatus connect_ready_status(XrtNetReadyStatus observed) {
    switch (observed) {
    case XRT_NET_READY: case XRT_NET_READY_TIMEOUT: case XRT_NET_READY_CANCELLED: case XRT_NET_READY_IO:
        return XRT_MANAGED_OK;
    case XRT_NET_READY_OOM: return XRT_MANAGED_OOM;
    case XRT_NET_READY_LIMIT: return XRT_MANAGED_LIMIT;
    case XRT_NET_READY_OVERFLOW: return XRT_MANAGED_OVERFLOW;
    default:
        XRT_PROVEN(false, "a socket operation receives a known readiness outcome");
        XR_UNREACHABLE();
    }
}

#include "xnative_tcp_read.inc.c"
#include "xnative_tcp_write.inc.c"
#include "xnative_datagram.inc.c"

static void connect_request_drop(XrtConnectRequest *request) {
    if (atomic_fetch_sub_explicit(&request->references, 1u, memory_order_acq_rel) != 1u) return;
    XrtBillingOwner *billing = request->billing;
    xr_os_connect_close(&request->descriptor);
    xrt_managed_metadata_free(billing, request, sizeof(*request));
    xrt_billing_owner_drop(billing);
}

static void connect_terminal(XrtConnectRequest *request, ConnectState state, bool wake) {
    XrtScheduler *s = request->scheduler;
    XR_CHECK(request->state == CONNECT_PENDING, "a connect registration retires once");
    request->state = state;
    external_wait_end(s, &request->park, wake);
}

static bool connect_signal(XrtConnectService *service) {
#ifdef XR_OS_WINDOWS
    return xr_os_connect_port_wake(service->port);
#else
    return xr_os_connect_interrupt(service->interrupt[1]);
#endif
}

static bool connect_revoke(void *context) {
    XrtConnectRequest *request = context;
    if (request->state != CONNECT_PENDING) return false;
    connect_terminal(request, CONNECT_REVOKED, true);
    XR_CHECK(connect_signal(request->scheduler->core->connect),
        "withdrawing a connect interrupts its provider");
    return true;
}

static bool connect_live(XrtConnectService *service, const XrtConnectRequest *request) {
    XrtScheduler *s = service->scheduler;
    xrt_sched_lock(s);
    bool live = !service->closing && request->state == CONNECT_PENDING;
    xrt_sched_unlock(s);
    return live;
}

/* Publication and withdrawal race on exactly one registration. A losing
 * completion still owns the fd and closes it before releasing the job. */
static void connect_publish(XrtConnectService *service, XrtConnectRequest *request,
    XrtManagedStatus managed, XrOsConnectStatus status, xr_socket_t descriptor) {
    if (managed != XRT_MANAGED_OK || status != XR_OS_CONNECT_OK) xr_os_connect_close(&descriptor);
    XrtScheduler *s = service->scheduler;
    xrt_sched_lock(s);
    if (request->state == CONNECT_PENDING) {
        request->managed = managed;
        request->status = status;
        if (!service->closing && managed == XRT_MANAGED_OK && status == XR_OS_CONNECT_OK) {
            XR_CHECK(descriptor != XR_INVALID_SOCKET, "a successful connect owns a socket");
            request->descriptor = descriptor;
            descriptor = XR_INVALID_SOCKET;
        }
        connect_terminal(request, service->closing ? CONNECT_REVOKED : CONNECT_DONE, !service->closing);
    }
    xrt_sched_unlock(s);
    xr_os_connect_close(&descriptor);
}

static void connect_complete(XrtConnectService *service, XrtConnectRequest *request,
    XrtManagedStatus managed, XrOsConnectStatus status, xr_socket_t descriptor) {
    connect_publish(service, request, managed, status, descriptor);
    connect_request_drop(request);
}

static XrtConnectRequest *connect_take_requests(XrtConnectService *service, bool *closing) {
    XrtScheduler *s = service->scheduler;
    xrt_sched_lock(s);
    XrtConnectRequest *requests = service->first;
    service->first = service->last = NULL;
    *closing = service->closing;
    xrt_sched_unlock(s);
    return requests;
}

#ifdef XR_OS_WINDOWS
#include "xnative_connect_win.inc.c"
#else
/* Only the provider thread changes its poll table and owns the watched fds.
 * Entry zero is the interrupt pipe, and other entries have one job reference. */
typedef struct ConnectPoll {
    struct pollfd *fds;
    XrtConnectRequest **requests;
    size_t count, capacity;
} ConnectPoll;

static void connect_poll_free(XrtBillingOwner *billing, ConnectPoll *table) {
    if (!table->capacity) return;
    xrt_managed_metadata_free(billing, table->fds, (table->capacity + 1u) * sizeof(*table->fds));
    xrt_managed_metadata_free(billing, table->requests, table->capacity * sizeof(*table->requests));
}

static XrtManagedStatus connect_poll_reserve(XrtConnectService *service, ConnectPoll *table) {
    if (table->count < table->capacity) return XRT_MANAGED_OK;
    size_t capacity = table->capacity ? table->capacity * 2u : 8u;
    if (capacity <= table->capacity || capacity >= INT_MAX ||
        capacity >= SIZE_MAX / sizeof(*table->fds) || capacity > SIZE_MAX / sizeof(*table->requests))
        return XRT_MANAGED_LIMIT;
    XrtBillingOwner *billing = service->scheduler->billing;
    const size_t fd_bytes = (capacity + 1u) * sizeof(*table->fds);
    void *fds = NULL, *requests = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(billing, fd_bytes, &fds);
    if (status == XRT_MANAGED_OK)
        status = xrt_managed_metadata_allocate(billing, capacity * sizeof(*table->requests), &requests);
    if (status != XRT_MANAGED_OK) {
        if (fds) xrt_managed_metadata_free(billing, fds, fd_bytes);
        return status;
    }
    if (table->capacity) {
        memcpy(fds, table->fds, (table->count + 1u) * sizeof(*table->fds));
        memcpy(requests, table->requests, table->count * sizeof(*table->requests));
        connect_poll_free(billing, table);
    }
    table->fds = fds;
    table->requests = requests;
    table->capacity = capacity;
    table->fds[0] = (struct pollfd){.fd=service->interrupt[0],.events=POLLIN};
    return XRT_MANAGED_OK;
}

static void connect_start(XrtConnectService *service, ConnectPoll *table, XrtConnectRequest *request) {
    xr_socket_t descriptor = XR_INVALID_SOCKET;
    XrtManagedStatus managed = XRT_MANAGED_OK;
    XrOsConnectStatus status = XR_OS_CONNECT_IO;
    if (connect_live(service, request)) {
        if (xr_time_monotonic_ms() >= request->deadline) status = XR_OS_CONNECT_TIMEOUT;
        else {
            managed = connect_poll_reserve(service, table);
            if (managed == XRT_MANAGED_OK) {
                status = xr_os_connect_open(request->literal, request->port, &descriptor);
                if ((status == XR_OS_CONNECT_OK || status == XR_OS_CONNECT_PENDING) &&
                    xr_time_monotonic_ms() >= request->deadline) status = XR_OS_CONNECT_TIMEOUT;
            }
        }
    }
    if (status != XR_OS_CONNECT_PENDING) {
        connect_complete(service, request, managed, status, descriptor);
        return;
    }
    table->requests[table->count++] = request;
    table->fds[table->count] = (struct pollfd){.fd=descriptor,.events=POLLOUT};
}

static int connect_collect(XrtConnectService *service, ConnectPoll *table, bool failed) {
    int delay = -1;
    for (size_t i = 0; i < table->count;) {
        XrtConnectRequest *request = table->requests[i];
        struct pollfd fd = table->fds[i + 1u];
        XrOsConnectStatus status = XR_OS_CONNECT_IO;
        uint64_t now = xr_time_monotonic_ms();
        if (!failed && connect_live(service, request)) {
            if (now >= request->deadline) status = XR_OS_CONNECT_TIMEOUT;
            else if (fd.revents) status = xr_os_connect_settle(fd.fd);
            else status = XR_OS_CONNECT_PENDING;
        }
        if (status == XR_OS_CONNECT_PENDING) {
            uint64_t remaining = request->deadline - now;
            int next = remaining > INT_MAX ? INT_MAX : (int)remaining;
            if (delay < 0 || next < delay) delay = next;
            table->fds[i + 1u].revents = 0;
            ++i;
            continue;
        }
        --table->count;
        table->requests[i] = table->requests[table->count];
        table->fds[i + 1u] = table->fds[table->count + 1u];
        connect_complete(service, request, XRT_MANAGED_OK, status, fd.fd);
    }
    return delay;
}

static void *connect_worker(void *context) {
    XrtConnectService *service = context;
    XrtScheduler *s = service->scheduler;
    ConnectPoll table = {0};
    bool poll_failed = false;
    for (;;) {
        /* Retire old registrations before accepting more work. In particular
         * a failure from poll cannot be applied to newly admitted sockets. */
        (void)connect_collect(service, &table, poll_failed);
        bool closing = false;
        XrtConnectRequest *requests = connect_take_requests(service, &closing);
        while (requests) {
            XrtConnectRequest *next = requests->next;
            connect_start(service, &table, requests);
            requests = next;
        }
        int timeout = connect_collect(service, &table, false);
        if (closing) break;
        struct pollfd interrupt = {.fd=service->interrupt[0],.events=POLLIN};
        struct pollfd *fds = table.capacity ? table.fds : &interrupt;
        int ready = xr_os_connect_poll(fds, table.count + 1u, timeout);
        poll_failed = ready < 0;
        if (ready > 0 && fds[0].revents)
            XR_CHECK(xr_os_connect_drain(service->interrupt[0]), "the connect interrupt stays live until join");
    }
    connect_poll_free(s->billing, &table);
    return NULL;
}
#endif

static void connect_service_drop(XrtBillingOwner *billing, XrtConnectService *service) {
#ifdef XR_OS_WINDOWS
    xr_os_connect_port_close(service->port);
#else
    xr_os_connect_close(&service->interrupt[0]);
    xr_os_connect_close(&service->interrupt[1]);
#endif
    xrt_managed_metadata_free(billing, service, sizeof(*service));
}

static XrtManagedStatus connect_service_get(XrtScheduler *s, XrtConnectService **output) {
    if (!s->core->connect) {
        void *memory = NULL;
        XrtManagedStatus status = xrt_managed_metadata_allocate(s->billing, sizeof(XrtConnectService), &memory);
        if (status != XRT_MANAGED_OK) return status;
        XrtConnectService *service = memory;
        *service = (XrtConnectService){.scheduler=s};
#ifdef XR_OS_WINDOWS
        if (!xr_os_connect_port_open(&service->port)) status = XRT_MANAGED_OOM;
#else
        service->interrupt[0] = service->interrupt[1] = -1;
        if (!xr_os_connect_interrupt_open(service->interrupt)) status = XRT_MANAGED_OOM;
#endif
        if (status == XRT_MANAGED_OK) {
            sched_leave_solo(s->core);
            if (!xr_thread_create(&service->worker, connect_worker, service)) status = XRT_MANAGED_OOM;
        }
        if (status != XRT_MANAGED_OK) {
            connect_service_drop(s->billing, service);
            return status;
        }
        s->core->connect = service;
    }
    *output = s->core->connect;
    return XRT_MANAGED_OK;
}

static void connect_service_close(XrtSchedCore *core) {
    XrtConnectService *service = core->connect;
    if (!service) return;
    service->closing = true;
    XR_CHECK(connect_signal(service), "connect retirement interrupts its provider");
}

static void connect_service_join(XrtScheduler *s) {
    XrtConnectService *service = s->core->connect;
    if (!service) return;
    XR_CHECK(xr_thread_join(service->worker, NULL) == 0, "retire connect before its execution");
    s->core->connect = NULL;
    connect_service_drop(s->billing, service);
}

static XrtManagedStatus connect_submit(XrtConnectService *service, const XrtStringBacking *literal,
    uint16_t port, uint64_t deadline, XrtConnectWait *wait, XrtManagedHeader *payload) {
    XrtScheduler *s = service->scheduler;
    if (!xrt_billing_owner_retain(s->billing)) return XRT_MANAGED_REFCOUNT;
    void *memory = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(s->billing, sizeof(XrtConnectRequest), &memory);
    if (status != XRT_MANAGED_OK) {
        xrt_billing_owner_drop(s->billing);
        return status;
    }
    XrtConnectRequest *request = memory;
    *request = (XrtConnectRequest){.scheduler=s,.billing=s->billing,.deadline=deadline,
        .descriptor=XR_INVALID_SOCKET,.port=port};
    atomic_init(&request->references, 1u);
    memcpy(request->literal, literal->bytes, literal->length + 1u);
    status = xrt_sched_park_arm(s, connect_revoke, request, &request->park);
    if (status != XRT_MANAGED_OK) {
        connect_request_drop(request);
        return status;
    }
    wait->request = request;
    wait->ready = XRT_TASK_PARKED;
    wait->payload = payload;
    ++s->core->external_waits;
    atomic_store_explicit(&request->references, 2u, memory_order_relaxed);
    if (service->last) service->last->next = request;
    else service->first = request;
    service->last = request;
    XR_CHECK(connect_signal(service), "a registered connect reaches its provider");
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_native_connect_begin(const XrtStringBacking *literal, int64_t port,
    int64_t deadline_ms, XrtBoundClass binding, XrtConnectWait *wait,
    XrtManagedHeader **empty, XrOsConnectStatus *out) {
    XrtScheduler *s = xrt_execution_tasks();
    XrtValueRoot *values = xrt_value_root_active();
    XRT_PROVEN(s && values && !values->implicit && out && wait && !wait->request && !wait->payload && !wait->ready &&
        xrt_backing_string_matches((const XrtManagedHeader *)literal) && empty && !*empty,
        "a connect starts from an empty wait into an empty output");
    XrtManagedHeader *payload = NULL;
    XrtManagedStatus status = xrt_connect_socket_prepare(binding, &payload);
    if (status != XRT_MANAGED_OK) return status;
    XrOsConnectStatus immediate = XR_OS_CONNECT_PENDING;
    if (port < 0 || port > UINT16_MAX || !literal->length || literal->length >= XR_OS_RESOLVE_ADDRESS_TEXT ||
        memchr(literal->bytes, 0, literal->length))
        immediate = XR_OS_CONNECT_INVALID;
    else if (deadline_ms <= 0 || (uint64_t)deadline_ms <= xr_time_monotonic_ms())
        immediate = XR_OS_CONNECT_TIMEOUT;
    if (immediate != XR_OS_CONNECT_PENDING) {
        XrtConnectSocket *socket = (XrtConnectSocket *)payload;
        socket->status = immediate;
        connect_record(socket, connect_last_code(immediate), 0);
        *empty = payload;
        *out = immediate;
        return XRT_MANAGED_OK;
    }
    xrt_sched_lock(s);
    status = XRT_MANAGED_CLOSED;
    XrtConnectService *service = NULL;
    if (!s->disposing && !atomic_load_explicit(&s->core->closing, memory_order_relaxed)) {
        status = s->billing ? XRT_MANAGED_OK : xrt_native_values_prepare(values, &s->billing);
        if (status == XRT_MANAGED_OK) status = connect_service_get(s, &service);
    }
    if (status == XRT_MANAGED_OK) {
        status = connect_submit(service, literal, (uint16_t)port, (uint64_t)deadline_ms, wait, payload);
        if (status == XRT_MANAGED_OK) *out = XR_OS_CONNECT_PENDING;
    }
    xrt_sched_unlock(s);
    if (status != XRT_MANAGED_OK) xrt_managed_drop(payload);
    return status;
}

/* The wait owns its payload until here. Success moves it into the output;
 * a failed request releases it, so it is retired exactly once either way. */
XR_FUNC XrtManagedStatus xrt_native_connect_finish(XrtConnectWait *wait, XrtManagedHeader **empty,
    XrOsConnectStatus *out) {
    XRT_PROVEN(wait && out && empty && !*empty && wait->request && wait->payload &&
        wait->ready == XRT_TASK_PARKED && wait->request->scheduler == xrt_execution_tasks(),
        "a connect finishes a parked wait of its own execution into an empty output");
    XrtConnectRequest *request = wait->request;
    xrt_sched_lock(request->scheduler);
    XRT_PROVEN(request->state == CONNECT_DONE, "a connect finishes only after its provider completed it");
    XrtManagedStatus managed = request->managed;
    XrOsConnectStatus status = request->status;
    if (managed == XRT_MANAGED_OK) {
        if (status == XR_OS_CONNECT_OK) xrt_connect_socket_attach(wait->payload, &request->descriptor);
        else {
            XrtConnectSocket *socket = (XrtConnectSocket *)wait->payload;
            socket->status = status;
            connect_record(socket, connect_last_code(status), 0);
        }
    }
    xrt_sched_unlock(request->scheduler);
    if (managed == XRT_MANAGED_OK) {
        *empty = wait->payload;
        *out = status;
    } else {
        xrt_managed_drop(wait->payload);
    }
    *wait = (XrtConnectWait){0};
    connect_request_drop(request);
    return managed;
}

XRAY_API void xrt_native_connect_drop(XrtConnectWait *wait) {
    if (!wait || !wait->request) return;
    XrtConnectRequest *request = wait->request;
    xrt_sched_lock(request->scheduler);
    if (request->state == CONNECT_PENDING) (void)connect_revoke(request);
    xrt_sched_unlock(request->scheduler);
    xrt_managed_drop(wait->payload);
    *wait = (XrtConnectWait){0};
    connect_request_drop(request);
}
