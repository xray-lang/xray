/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */

typedef enum XrtResolveState { RESOLVE_PENDING, RESOLVE_DONE, RESOLVE_REVOKED } XrtResolveState;

typedef struct XrtResolveRequest {
    struct XrtResolveRequest *next;
    XrtScheduler *scheduler;
    XrtBillingOwner *billing;
    size_t extent;
    _Atomic(unsigned) references;
    XrtTaskPark park;
    XrtResolveState state;
    XrOsResolveStatus status;
    XrOsResolveRows rows;
    XrtTaskResult wake;
} XrtResolveRequest;

static char *resolve_hostname(XrtResolveRequest *request) {
    /* The hostname and terminator follow the request in the same billed block. */
    return (char *)(request + 1);
}

typedef struct XrtResolveService {
    XrtScheduler *scheduler;
    xr_mutex_t lock;
    xr_cond_t wake;
    xr_thread_t thread;
    XrtResolveRequest *first, *last, *running;
    bool closing;
} XrtResolveService;

static void resolve_request_drop(XrtResolveRequest *request) {
    if (atomic_fetch_sub_explicit(&request->references, 1u, memory_order_acq_rel) == 1u) {
        XrtBillingOwner *billing = request->billing;
        xrt_managed_metadata_free(billing, request, request->extent);
        xrt_billing_owner_drop(billing);
    }
}

/* Only a pending request may touch its registered park. Update the progress
 * count and its wake under the same core hold. */
static void resolve_terminal(XrtResolveRequest *request, XrtResolveState state, bool wake) {
    XrtScheduler *s = request->scheduler;
    XR_CHECK(request->state == RESOLVE_PENDING, "a DNS registration retires once");
    request->state = state;
    external_wait_end(s, &request->park, wake);
}

static void *resolve_worker(void *context) {
    XrtResolveService *service = context;
    XrtScheduler *s = service->scheduler;
    for (;;) {
        xr_mutex_lock(&service->lock);
        while (!service->closing && !service->first)
            xr_cond_wait(&service->wake, &service->lock);
        if (service->closing) {
            xr_mutex_unlock(&service->lock);
            return NULL;
        }
        XrtResolveRequest *request = service->first;
        service->first = request->next;
        if (!service->first) service->last = NULL;
        request->next = NULL;
        service->running = request;
        xr_mutex_unlock(&service->lock);

        /* The provider has only job-owned storage and holds neither lock. */
        request->status = xr_os_resolve_hostname(resolve_hostname(request), &request->rows);
        xrt_sched_lock(s);
        xr_mutex_lock(&service->lock);
        service->running = NULL;
        xr_mutex_unlock(&service->lock);
        if (request->state == RESOLVE_PENDING) resolve_terminal(request, RESOLVE_DONE, true);
        xrt_sched_unlock(s);
        resolve_request_drop(request);
    }
}

/* Called under the core lock, before the provider becomes observable to a
 * second thread. No host callback receives a borrowed activation. */
static XrtManagedStatus resolve_service_get(XrtScheduler *s, XrtResolveService **output) {
    XrtSchedCore *core = s->core;
    if (!core->resolver) {
        void *memory = NULL;
        XrtManagedStatus status = xrt_managed_metadata_allocate(s->billing, sizeof(XrtResolveService), &memory);
        if (status != XRT_MANAGED_OK) return status;
        XrtResolveService *service = memory;
        *service = (XrtResolveService){.scheduler=s};
        xr_mutex_init(&service->lock);
        xr_cond_init(&service->wake);
        sched_leave_solo(core);
        if (!xr_thread_create(&service->thread, resolve_worker, service)) {
            xr_cond_destroy(&service->wake);
            xr_mutex_destroy(&service->lock);
            xrt_managed_metadata_free(s->billing, service, sizeof(*service));
            return XRT_MANAGED_OOM;
        }
        core->resolver = service;
    }
    *output = core->resolver;
    return XRT_MANAGED_OK;
}

/* Queued work can be withdrawn. A request already owned by the provider
 * keeps that reference until its system call returns. */
static bool resolve_revoke(void *context) {
    XrtResolveRequest *request = context;
    if (request->state != RESOLVE_PENDING) return false;
    XrtResolveService *service = request->scheduler->core->resolver;
    bool removed = false;
    xr_mutex_lock(&service->lock);
    XrtResolveRequest *prior = NULL;
    for (XrtResolveRequest *at = service->first; at; at = at->next) {
        if (at == request) {
            if (prior) prior->next = request->next;
            else service->first = request->next;
            if (service->last == request) service->last = prior;
            request->next = NULL;
            removed = true;
            break;
        }
        prior = at;
    }
    xr_mutex_unlock(&service->lock);
    resolve_terminal(request, RESOLVE_REVOKED, true);
    if (removed) resolve_request_drop(request);
    return true;
}

/* Close before guest runners retire. The provider must be joined before the
 * core can go solo again. A blocking lookup never runs under this hold. */
static void resolve_service_close(XrtSchedCore *core) {
    XrtResolveService *service = core->resolver;
    if (!service) return;
    xr_mutex_lock(&service->lock);
    service->closing = true;
    XrtResolveRequest *queued = service->first;
    service->first = service->last = NULL;
    if (service->running && service->running->state == RESOLVE_PENDING)
        resolve_terminal(service->running, RESOLVE_REVOKED, false);
    xr_cond_signal(&service->wake);
    xr_mutex_unlock(&service->lock);
    while (queued) {
        XrtResolveRequest *next = queued->next;
        resolve_terminal(queued, RESOLVE_REVOKED, false);
        resolve_request_drop(queued);
        queued = next;
    }
}

static void resolve_service_join(XrtScheduler *s) {
    XrtResolveService *service = s->core->resolver;
    if (!service) return;
    XR_CHECK(xr_thread_join(service->thread, NULL) == 0, "retire DNS before its execution");
    s->core->resolver = NULL;
    xr_cond_destroy(&service->wake);
    xr_mutex_destroy(&service->lock);
    xrt_managed_metadata_free(s->billing, service, sizeof(*service));
}

/* The Strings stay owned here until the complete Array holds its own
 * references, so the caller's output sees nothing on failure. */
static XrtManagedStatus resolve_publish(const XrOsResolveRows *rows, XrtManagedHeader **empty) {
    XrtValueRoot *owner = xrt_value_root_active();
    XRT_PROVEN(owner && !owner->implicit && empty && !*empty,
        "resolved addresses are delivered into an empty output of an owned execution");
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(owner, &types);
    if (status != XRT_MANAGED_OK) return status;
    XrtStringBacking *strings[XR_OS_RESOLVE_MAX] = {0};
    for (size_t i = 0; status == XRT_MANAGED_OK && i < rows->count; ++i) {
        XrtManagedHeader *string = NULL;
        status = xrt_string_backing_create(types, rows->text[i], strlen(rows->text[i]), 0, &string);
        strings[i] = (XrtStringBacking *)string;
    }
    XrtManagedHeader *array = NULL;
    if (status == XRT_MANAGED_OK)
        status = xrt_array_backing_string_create(types, rows->count ? strings : NULL, rows->count, rows->count, &array);
    for (size_t i = 0; i < rows->count; ++i) xrt_managed_drop((XrtManagedHeader *)strings[i]);
    if (status == XRT_MANAGED_OK) *empty = array;
    return status;
}

static XrtTaskHandle resolve_wait_resume(XrtNativeWait *wait, XrtTaskResult wake) {
    ((XrtResolveRequest *)wait->request)->wake = wake;
    return NULL;
}

static void resolve_wait_drop(void *context) {
    XrtResolveRequest *request = context;
    XrtScheduler *s = request->scheduler;
    xrt_sched_lock(s);
    if (request->state == RESOLVE_PENDING) (void)resolve_revoke(request);
    xrt_sched_unlock(s);
    resolve_request_drop(request);
}

static XrtManagedStatus resolve_submit(XrtScheduler *s, const XrtStringBacking *host, XrtNativeWait *wait) {
    static const XrtNativeWaitOps operations = {resolve_wait_resume, resolve_wait_drop};
    XrtResolveService *service = NULL;
    XrtManagedStatus status = resolve_service_get(s, &service);
    if (status != XRT_MANAGED_OK) return status;
    if (host->length > SIZE_MAX - sizeof(XrtResolveRequest) - 1u) return XRT_MANAGED_OVERFLOW;
    size_t extent = sizeof(XrtResolveRequest) + host->length + 1u;
    if (!xrt_billing_owner_retain(s->billing)) return XRT_MANAGED_REFCOUNT;
    void *memory = NULL;
    status = xrt_managed_metadata_allocate(s->billing, extent, &memory);
    if (status != XRT_MANAGED_OK) {
        xrt_billing_owner_drop(s->billing);
        return status;
    }
    XrtResolveRequest *request = memory;
    *request = (XrtResolveRequest){.scheduler=s,.billing=s->billing,.extent=extent};
    atomic_init(&request->references, 1);
    memcpy(resolve_hostname(request), host->bytes, host->length + 1u);
    status = xrt_sched_park_arm(s, resolve_revoke, request, &request->park);
    if (status != XRT_MANAGED_OK) {
        resolve_request_drop(request);
        return status;
    }
    /* The park and pending-progress mark precede publication. */
    *wait = (XrtNativeWait){.request=request,.ready=XRT_TASK_PARKED,.operations=&operations};
    ++s->core->external_waits;
    atomic_store_explicit(&request->references, 2u, memory_order_relaxed);
    xr_mutex_lock(&service->lock);
    if (service->last) service->last->next = request;
    else service->first = request;
    service->last = request;
    xr_cond_signal(&service->wake);
    xr_mutex_unlock(&service->lock);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_resolve_begin(XrtNativeWait *wait, const XrtStringBacking *host,
    XrtManagedHeader **empty) {
    XrtScheduler *s = xrt_execution_tasks();
    XrtValueRoot *owner = xrt_value_root_active();
    XRT_PROVEN(s && owner && !owner->implicit && wait && !wait->request && !wait->ready &&
        xrt_backing_string_matches((const XrtManagedHeader *)host) && empty && !*empty,
        "a resolve starts from an empty wait into an empty output");
    XrOsResolveRows rows = {0};
    if (memchr(host->bytes, 0, host->length) || xr_os_resolve_literal(host->bytes, &rows) == XR_OS_RESOLVE_DONE)
        return resolve_publish(&rows, empty);

    xrt_sched_lock(s);
    XrtManagedStatus status = XRT_MANAGED_CLOSED;
    if (!s->disposing && !atomic_load_explicit(&s->core->closing, memory_order_relaxed)) {
        status = s->billing ? XRT_MANAGED_OK : xrt_native_values_prepare(s->values, &s->billing);
        if (status == XRT_MANAGED_OK) status = resolve_submit(s, host, wait);
    }
    xrt_sched_unlock(s);
    return status;
}

XR_FUNC XrtManagedStatus xrt_resolve_finish(XrtNativeWait *wait, XrtManagedHeader **empty) {
    XrtResolveRequest *request = wait->request;
    XRT_PROVEN(request && request->scheduler == xrt_execution_tasks(),
        "a resolve finishes a wait of its own execution");
    XrtScheduler *s = request->scheduler;
    xrt_sched_lock(s);
    const bool done = request->state == RESOLVE_DONE;
    xrt_sched_unlock(s);
    XRT_PROVEN(done, "a resolve finishes only after its provider completed it");
    (void)done;
    /* The provider wrote its answer before the state, and never again. */
    const XrOsResolveRows rows = request->rows;
    const XrOsResolveStatus resolved = request->status;
    xrt_native_wait_drop(wait);
    if (resolved == XR_OS_RESOLVE_MEMORY) return XRT_MANAGED_OOM;
    return resolve_publish(&rows, empty);
}

/* The addresses of a host in the order of the provider, none when it knows
 * no address. */
XRAY_API XrtManagedHeader *xrt_net_resolve(XrtNativeWait *wait, const XrtStringBacking *host, uint32_t source) {
    XrtResolveRequest *request = wait->request;
    if (request && xrt_native_wait_cancelled(wait, request->wake, source)) return NULL;
    XrtManagedHeader *addresses = NULL;
    const XrtManagedStatus status = request ? xrt_resolve_finish(wait, &addresses) :
        xrt_resolve_begin(wait, host, &addresses);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, source);
    return addresses;
}
