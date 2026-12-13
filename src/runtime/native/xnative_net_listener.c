/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_net_listener.h"
#include "base/xsigned_rc.h"
#include "xnative_connect.h"
#include "xnative_execution.h"
#include "xnative_managed.h"
#include "xnative_task_record.h"
#include "xnative_values.h"
#include "os/os_net_connect.h"
#include "os/os_net_listener.h"
#include "os/os_thread.h"
#include "os/os_time.h"
#include "shared/xnative_declaration.h"
#include "shared/xnet_error.h"
#include <limits.h>

typedef struct XrtListener {
    XrtManagedHeader header;
    int64_t execution_id;
    xr_mutex_t lock;
    XrtListenerAccept *accepts;
    XrOsAcceptSource source;
    XrOsAcceptResult last_result;
    uint64_t deadline_ms;
    uint16_t port;
    bool closed;
} XrtListener;

static void listener_close_source(XrtListener *owner, XrOsAcceptSource source) {
    if (source.descriptor != XR_INVALID_SOCKET) {
        xr_os_accept_source_close(source);
        xrt_billing_finalizer_unregister(owner->header.ops->billing);
    }
}

/* A closing listener stops new work immediately. Its outstanding operations
 * still pin the descriptor through their OS completions. */
static XrOsAcceptSource listener_take_closed(XrtListener *owner) {
    const XrOsAcceptSource empty = {.descriptor=XR_INVALID_SOCKET};
    if (!owner->closed || owner->accepts) return empty;
    XrOsAcceptSource source = owner->source;
    owner->source = empty;
    return source;
}

static void accept_interrupt(XrtListenerAccept *request, XrOsAcceptStatus reason) {
    if (!request->link || request->interrupted) return;
    request->interrupted = reason;
    XR_CHECK(xr_os_accept_cancel(&request->operation),
        "a live accept can be interrupted");
}

static void listener_close(XrtListener *owner, bool dropping) {
    xr_mutex_lock(&owner->lock);
    XR_CHECK(!dropping || !owner->accepts, "a live accept retains its listener");
    if (!owner->closed) {
        owner->closed = true;
        for (XrtListenerAccept *request = owner->accepts; request; request = request->next)
            accept_interrupt(request, XR_ACCEPT_CLOSED);
    }
    XrOsAcceptSource source = listener_take_closed(owner);
    xr_mutex_unlock(&owner->lock);
    listener_close_source(owner, source);
}

static void listener_drop(XrtManagedHeader *header, void *context) {
    (void)context;
    XrtListener *owner = (XrtListener *)header;
    listener_close(owner, true);
    xr_mutex_destroy(&owner->lock);
}

XR_FUNC XrtManagedStatus xrt_listener_bind(XrtBillingOwner *billing, XrtManagedLease identity,
    XrtManagedOps **empty) {
    XrtRuntimeTypePlan *plan = NULL;
    XrtRuntimeTypeSpec spec = {.fixed_size=sizeof(XrtListener),.alignment=_Alignof(XrtListener),
        .capacity_offset=SIZE_MAX,.drop_payload=listener_drop,.code=identity};
    /* The listener lock protects its descriptor and outstanding requests.
     * Each linked request owns its peer independently of the listener. */
    XrtManagedStatus status = xrt_runtime_type_plan_new_synchronized(billing, &spec, &plan);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(billing, plan, empty);
    xrt_runtime_type_plan_drop(plan);
    return status;
}

static bool listener_storage(const XrtValuePlan *plan) {
    XrtValuePlanSpec spec;
    return xrt_value_plan_view(plan, &spec) == XRT_MANAGED_OK && spec.kind == XRT_VALUE_CLASS &&
        spec.class_storage == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE;
}

XR_FUNC bool xrt_listener_matches(const XrtManagedHeader *owner, const XrtValuePlan *plan) {
    return listener_storage(plan) && xrt_class_backing_matches(owner, plan);
}

XR_FUNC XrtManagedStatus xrt_listener_close(XrtManagedHeader *owner, const XrtValuePlan *plan) {
    XRT_PROVEN(xrt_listener_matches(owner, plan), "a listener closes through its own plan");
    listener_close((XrtListener *)owner, false);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_listener_fd(const XrtManagedHeader *header, const XrtValuePlan *plan, int64_t *descriptor) {
    XRT_PROVEN(descriptor && xrt_listener_matches(header, plan), "a listener reports its descriptor through its own plan");
    XrtListener *owner = (XrtListener *)header;
    xr_mutex_lock(&owner->lock);
    *descriptor = owner->closed ? -1 : (int64_t)owner->source.descriptor;
    xr_mutex_unlock(&owner->lock);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_listener_port(const XrtManagedHeader *owner, const XrtValuePlan *plan, int64_t *port) {
    XRT_PROVEN(port && xrt_listener_matches(owner, plan), "a listener reports its port through its own plan");
    *port = ((const XrtListener *)owner)->port;
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_listener_last_result(const XrtManagedHeader *header, const XrtValuePlan *plan,
    XrOsAcceptResult *output) {
    XRT_PROVEN(output && xrt_listener_matches(header, plan), "a listener reports its last result through its own plan");
    XrtListener *owner = (XrtListener *)header;
    xr_mutex_lock(&owner->lock);
    *output = owner->last_result;
    xr_mutex_unlock(&owner->lock);
    return XRT_MANAGED_OK;
}

static XrNetErrorKind accept_result_code(XrOsAcceptResult result) {
    switch (result.status) {
    case XR_ACCEPT_UNUSED: case XR_ACCEPT_OK: return XR_NETERR_NONE;
    case XR_ACCEPT_TIMEOUT: return XR_NETERR_TIMEOUT;
    case XR_ACCEPT_CLOSED: return XR_NETERR_CLOSED;
    case XR_ACCEPT_CANCELLED: return XR_NETERR_CANCELLED;
    case XR_ACCEPT_IO:
        if (result.error == XR_ETIMEDOUT) return XR_NETERR_TIMEOUT;
        if (result.error == XR_ECONNRESET || result.error == XR_EPIPE) return XR_NETERR_RESET;
        if (result.error == XR_ECONNREFUSED) return XR_NETERR_REFUSED;
        if (result.error == XR_EBADF || result.error == XR_ENOTCONN) return XR_NETERR_CLOSED;
        return XR_NETERR_IO;
    default:
        XRT_PROVEN(false, "only an unused or completed accept is visible to the listener");
        XR_UNREACHABLE();
    }
}

XR_FUNC XrtManagedStatus xrt_listener_last_code(const XrtManagedHeader *header, const XrtValuePlan *plan,
    int64_t *output) {
    XRT_PROVEN(output, "a listener reports its error code to a result");
    XrOsAcceptResult result;
    XrtManagedStatus status = xrt_listener_last_result(header, plan, &result);
    if (status == XRT_MANAGED_OK) *output = accept_result_code(result);
    return status;
}

XR_FUNC XrtManagedStatus xrt_listener_last_errno(const XrtManagedHeader *header, const XrtValuePlan *plan,
    int64_t *output) {
    XRT_PROVEN(output, "a listener reports its OS error to a result");
    XrOsAcceptResult result;
    XrtManagedStatus status = xrt_listener_last_result(header, plan, &result);
    if (status == XRT_MANAGED_OK) *output = result.error;
    return status;
}

XR_FUNC XrtManagedStatus xrt_listener_deadline(XrtManagedHeader *header, const XrtValuePlan *plan, uint64_t *output) {
    XRT_PROVEN(output && xrt_listener_matches(header, plan), "a listener reports its deadline through its own plan");
    XrtListener *owner = (XrtListener *)header;
    xr_mutex_lock(&owner->lock);
    *output = owner->deadline_ms;
    xr_mutex_unlock(&owner->lock);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_listener_set_deadline(XrtManagedHeader *header, const XrtValuePlan *plan,
    int64_t deadline, bool *output) {
    XRT_PROVEN(output && xrt_listener_matches(header, plan), "a listener takes its deadline through its own plan");
    XrtListener *owner = (XrtListener *)header;
    xr_mutex_lock(&owner->lock);
    bool set = !owner->closed && deadline >= 0;
    if (set) owner->deadline_ms = (uint64_t)deadline;
    xr_mutex_unlock(&owner->lock);
    *output = set;
    return XRT_MANAGED_OK;
}

/* Observe cancellation without overriding a lexical cleanup mask. The
 * caller retires any unpublished owner before publishing the captured cause. */
static bool listener_cancelled(uint32_t source, XrtTaskResult *task) {
    const XrtHostExecutionControl *host = xrt_execution_host_control();
    return (xrt_sched_cancel_due(xrt_execution_tasks()) && xrt_native_task_take_cancel(source, task)) ||
        (host && !host->current(host->context));
}

static XrtManagedStatus listener_prepare(XrtBoundClass binding, XrtManagedHeader **owner) {
    XrtManagedPending pending = {0};
    XrtManagedStatus status = xrt_managed_prepare(binding.ops, sizeof(XrtListener), &pending);
    if (status == XRT_MANAGED_OK) {
        XrtListener *listener = (XrtListener *)pending.value;
        listener->execution_id = xrt_net_actor_execution(binding.ops->billing);
        xr_mutex_init(&listener->lock);
        listener->source = (XrOsAcceptSource){.descriptor=XR_INVALID_SOCKET};
        status = xrt_managed_commit(&pending, owner);
        if (status != XRT_MANAGED_OK) xr_mutex_destroy(&listener->lock);
    }
    xrt_managed_abort(&pending);
    return status;
}

static bool listener_open_socket(XrtManagedHeader *owner, XrtListenerOptions options) {
    xr_socket_t socket = XR_INVALID_SOCKET;
    XrtListener *listener = (XrtListener *)owner;
    const int backlog = options.backlog > INT_MAX ? INT_MAX : (int)options.backlog;
    if (!xr_os_listener_open((uint16_t)options.port, backlog, options.force_ipv4, &socket, &listener->port))
        return false;
    xrt_billing_finalizer_register(owner->ops->billing);
    listener->source.descriptor = socket;
    return true;
}

XR_FUNC XrtManagedStatus xrt_listener_open(XrtBoundClass binding, XrtListenerOptions options, uint32_t source,
    XrtManagedHeader **empty) {
    XrtValueRoot *values = xrt_value_root_active();
    XRT_PROVEN(empty && !*empty && values && xrt_native_values_existing_root(values) &&
        listener_storage(binding.plan) && xrt_class_ops_match(binding.ops, binding.plan),
        "a listener opens into an empty output of a live root from its bound class");
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(values, &billing);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(billing == binding.ops->billing, "a listener class belongs to its own execution");
    XrtManagedHeader *owner = NULL;
    XrtTaskResult cancellation = {0};
    bool cancelled = listener_cancelled(source, &cancellation);
    bool opened = false;
    if (!cancelled && options.port >= 0 && options.port <= UINT16_MAX && options.backlog > 0) {
        status = listener_prepare(binding, &owner);
        if (status == XRT_MANAGED_OK && !(cancelled = listener_cancelled(source, &cancellation))) {
            opened = listener_open_socket(owner, options);
            cancelled = listener_cancelled(source, &cancellation);
        }
    }
    if (status == XRT_MANAGED_OK && !cancelled && opened) {
        *empty = owner;
        owner = NULL;
    }
    xrt_managed_drop(owner);
    if (cancelled) {
        if (cancellation.kind == XRT_TASK_CANCELLED)
            (void)xrt_native_task_result_status(cancellation, source);
        else
            (void)xrt_fail_status(xrt_exec_current(), XR_XIR_VALUE_CANCELLED, source);
    }
    return status;
}

static bool accept_expired(const XrtListenerAccept *request) {
    return request->deadline_ms && xr_time_monotonic_ms() >= request->deadline_ms;
}

static XrOsAcceptStatus accept_admission(const XrtListener *owner, const XrtListenerAccept *request) {
    if (owner->closed) return XR_ACCEPT_CLOSED;
    return accept_expired(request) ? XR_ACCEPT_TIMEOUT : XR_ACCEPT_UNUSED;
}

/* Publish terminal decisions under the listener lock, including completions
 * that the caller will not collect after cancellation. */
static void accept_record_locked(XrtListenerAccept *request, XrOsAcceptResult result) {
    request->result = result;
    if (result.status > XR_ACCEPT_PENDING) request->listener->last_result = result;
}

static void accept_link(XrtListener *owner, XrtListenerAccept *request) {
    request->next = owner->accepts;
    request->link = &owner->accepts;
    if (owner->accepts) owner->accepts->link = &request->next;
    owner->accepts = request;
}

static void accept_unlink(XrtListenerAccept *request) {
    XR_CHECK(request->link && *request->link == request, "an admitted accept retires once");
    *request->link = request->next;
    if (request->next) request->next->link = request->link;
    request->next = NULL;
    request->link = NULL;
}

XR_FUNC bool xrt_listener_accept_billing(const XrtManagedHeader *header, const XrtValuePlan *plan,
    const XrtBillingOwner *actor) {
    return xrt_listener_matches(header, plan) &&
        xrt_net_resource_billing(header, ((const XrtListener *)header)->execution_id, actor);
}
XR_FUNC XrtManagedStatus xrt_listener_accept_start(XrtManagedHeader *header, const XrtValuePlan *listener_plan,
    XrtBoundClass connection, uint64_t deadline_ms, XrtListenerAccept *request) {
    XrtValueRoot *values = xrt_value_root_active();
    XrtManagedRoot *root = values ? xrt_native_values_existing_root(values) : NULL;
    XRT_PROVEN(root && request && !request->listener && request->result.status == XR_ACCEPT_UNUSED &&
        xrt_listener_matches(header, listener_plan) && xrt_connect_socket_binding_matches(connection),
        "an accept starts from an unused request with a listener and a connection class");
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(values, &billing);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_listener_accept_billing(header, listener_plan, billing) || billing != connection.ops->billing) return XRT_MANAGED_ARGUMENT;
    if (!xrt_managed_retain(header)) return XRT_MANAGED_REFCOUNT;

    XrtListener *owner = (XrtListener *)header;
    request->listener = owner;
    request->root = root;
    request->deadline_ms = deadline_ms;
    xr_mutex_lock(&owner->lock);
    accept_record_locked(request, (XrOsAcceptResult){.status=accept_admission(owner, request)});
    xr_mutex_unlock(&owner->lock);
    if (request->result.status != XR_ACCEPT_UNUSED) return XRT_MANAGED_OK;

    status = xrt_connect_socket_prepare(connection, &request->connection);
    if (status != XRT_MANAGED_OK) {
        xrt_listener_accept_drop(request);
        return status;
    }
    xr_mutex_lock(&owner->lock);
    XrOsAcceptResult result = {.status=accept_admission(owner, request)};
    if (result.status == XR_ACCEPT_UNUSED) result = xr_os_accept_start(&owner->source, &request->operation);
    accept_record_locked(request, result);
    if (result.status == XR_ACCEPT_PENDING) {
        /* The provider may retire this pin while the caller drops its own. */
        XR_CHECK(xrt_managed_publish(billing, header) == XRT_MANAGED_OK,
            "a pending accept publishes its synchronized listener");
        accept_link(owner, request);
    }
    xr_mutex_unlock(&owner->lock);
    return XRT_MANAGED_OK;
}

XR_FUNC void xrt_listener_accept_cancel(XrtListenerAccept *request) {
    if (!request || !request->listener) return;
    XrtListener *owner = request->listener;
    xr_mutex_lock(&owner->lock);
    accept_interrupt(request, XR_ACCEPT_CANCELLED);
    xr_mutex_unlock(&owner->lock);
}

static void accept_finish_step(XrtListenerAccept *request, XrOsAcceptResult result, xr_socket_t peer) {
    XrtListener *owner = request->listener;
    xr_mutex_lock(&owner->lock);
    if (request->interrupted) result = (XrOsAcceptResult){request->interrupted, 0};
    else if (result.status == XR_ACCEPT_OK && accept_expired(request)) result = (XrOsAcceptResult){XR_ACCEPT_TIMEOUT, 0};
    if (result.status == XR_ACCEPT_OK) xrt_connect_socket_attach(request->connection, &peer);
    accept_record_locked(request, result);
    accept_unlink(request);
    /* A Windows request event must close while the source keeps its Winsock
     * reference. Unlinking under this lock has excluded further interrupts. */
    xr_os_accept_dispose(&request->operation);
    XrOsAcceptSource source = listener_take_closed(owner);
    xr_mutex_unlock(&owner->lock);

    xr_os_connect_close(&peer);
    listener_close_source(owner, source);
}

XR_FUNC void xrt_listener_accept_await(XrtListenerAccept *request) {
    if (!request || request->result.status != XR_ACCEPT_PENDING) return;
    XrtListener *owner = request->listener;
    /* The source can't change while this request is linked. */
    xr_socket_t peer = XR_INVALID_SOCKET;
    XrOsAcceptResult result = xr_os_accept_await(&owner->source, &owner->lock, &request->operation,
        request->deadline_ms, &peer);
    accept_finish_step(request, result, peer);
}

XR_FUNC void xrt_listener_accept_step(XrtListenerAccept *request, XrOsAcceptResult readiness) {
    XR_CHECK(request->result.status == XR_ACCEPT_PENDING, "only an active accept can make progress");
    XrtListener *owner = request->listener;
    xr_socket_t peer = XR_INVALID_SOCKET;
    XrOsAcceptResult result = readiness;
    if (result.status == XR_ACCEPT_PENDING)
        result = xr_os_accept_try(&owner->source, &owner->lock, &request->operation, request->deadline_ms, &peer);
    if (result.status != XR_ACCEPT_PENDING) accept_finish_step(request, result, peer);
}

XR_FUNC XrOsAcceptKey xrt_listener_accept_key(const XrtListenerAccept *request) {
    XR_CHECK(request->result.status == XR_ACCEPT_PENDING, "a poll key only names a pinned source");
    return xr_os_accept_key(&request->listener->source, &request->operation);
}

XR_FUNC XrtManagedStatus xrt_listener_accept_take(XrtListenerAccept *request, XrOsAcceptResult *output,
    XrtManagedHeader **empty) {
    XrtValueRoot *active = xrt_value_root_active();
    XRT_PROVEN(request && active && request->listener && output && empty && !*empty &&
        request->result.status > XR_ACCEPT_PENDING && xrt_native_values_existing_root(active) == request->root,
        "an accept result is taken once into an empty output of its own root");
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(active, &billing);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_net_resource_billing(&request->listener->header, request->listener->execution_id, billing) ||
        (request->connection && request->connection->ops->billing != billing)) return XRT_MANAGED_ARGUMENT;
    *output = request->result;
    if (output->status == XR_ACCEPT_OK) {
        *empty = request->connection;
        request->connection = NULL;
    }
    xrt_listener_accept_drop(request);
    return XRT_MANAGED_OK;
}

XR_FUNC void xrt_listener_accept_drop(XrtListenerAccept *request) {
    if (!request || !request->listener) return;
    if (request->result.status == XR_ACCEPT_PENDING) {
        xrt_listener_accept_cancel(request);
        xrt_listener_accept_await(request);
    }
    xrt_managed_drop(request->connection);
    xrt_managed_drop(&request->listener->header);
    *request = (XrtListenerAccept){0};
}
