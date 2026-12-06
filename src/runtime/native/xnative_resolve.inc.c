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
    char hostname[];
} XrtResolveRequest;

typedef struct XrtResolveService {
    XrtScheduler *scheduler;
    xr_mutex_t lock;
    xr_cond_t wake;
    xr_thread_t thread;
    XrtResolveRequest *first, *last, *running;
    size_t count;
    bool closing;
} XrtResolveService;

enum { XRT_RESOLVE_QUEUE_LIMIT = 64 };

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
    XR_CHECK(xrt_core_lock_held(s->core) && request->state == RESOLVE_PENDING &&
        s->core->resolver_pending, "the DNS waiter is retired exactly once under the core hold");
    XrtTaskPark park = request->park;
    request->park = (XrtTaskPark){0};
    request->state = state;
    --s->core->resolver_pending;
    if (wake) xrt_sched_unpark(s, park);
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
        request->status = xr_os_resolve_hostname(request->hostname, &request->rows);
        xrt_sched_lock(s);
        xr_mutex_lock(&service->lock);
        service->running = NULL;
        --service->count;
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
            --service->count;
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
    XR_CHECK(!s->core->resolver_pending, "DNS registrations retire before their core");
    s->core->resolver = NULL;
    xr_cond_destroy(&service->wake);
    xr_mutex_destroy(&service->lock);
    xrt_managed_metadata_free(s->billing, service, sizeof(*service));
}

/* The temporary frame owns every String and the array until the full result
 * is ready. Publication into the caller's empty slot cannot allocate. */
static XrtManagedStatus resolve_publish(const XrOsResolveRows *rows, XrtManagedFrame *frame, size_t slot) {
    XrtValueRoot *owner = xrt_value_root_active();
    XrtManagedRoot *root = xrt_managed_frame_root(frame);
    if (!owner || !root || root != xrt_native_values_existing_root(owner)) return XRT_MANAGED_ARGUMENT;
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(owner, &types);
    if (status != XRT_MANAGED_OK) return status;
    if (!rows->count) return xrt_array_backing_string_create(frame, slot, types, NULL, 0, 0);

    XrtManagedFrame *temporary = NULL;
    status = xrt_managed_frame_enter(root, rows->count + 1u, &temporary);
    if (status != XRT_MANAGED_OK) return status;
    XrtStringBacking *strings[XR_OS_RESOLVE_MAX];
    for (size_t i = 0; status == XRT_MANAGED_OK && i < rows->count; ++i) {
        XrtManagedHeader *string = NULL;
        status = xrt_string_backing_create(temporary, i, types, rows->text[i], strlen(rows->text[i]), 0);
        if (status == XRT_MANAGED_OK) status = xrt_managed_slot_borrow(temporary, i, &string);
        strings[i] = (XrtStringBacking *)string;
    }
    if (status == XRT_MANAGED_OK)
        status = xrt_array_backing_string_create(temporary, rows->count, types, strings, rows->count, rows->count);
    XrtManagedHeader *array = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_managed_slot_take(temporary, rows->count, &array);
    XrtManagedStatus left = xrt_managed_frame_leave(root, temporary);
    if (status == XRT_MANAGED_OK) status = left;
    if (status == XRT_MANAGED_OK) status = xrt_managed_slot_adopt(frame, slot, &array);
    if (array) xrt_managed_drop(array);
    return status;
}

static XrtManagedStatus resolve_submit(XrtScheduler *s, const XrtStringBacking *host, XrtResolveWait *wait) {
    XrtResolveService *service = NULL;
    XrtManagedStatus status = resolve_service_get(s, &service);
    if (status != XRT_MANAGED_OK) return status;
    if (service->count >= XRT_RESOLVE_QUEUE_LIMIT) return XRT_MANAGED_LIMIT;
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
    memcpy(request->hostname, host->bytes, host->length + 1u);
    status = xrt_sched_park_arm(s, resolve_revoke, request, &request->park);
    if (status != XRT_MANAGED_OK) {
        resolve_request_drop(request);
        return status;
    }
    /* The park and pending-progress mark precede publication. */
    *wait = (XrtResolveWait){.request=request,.ready=XRT_TASK_PARKED};
    ++s->core->resolver_pending;
    atomic_store_explicit(&request->references, 2u, memory_order_relaxed);
    xr_mutex_lock(&service->lock);
    if (service->last) service->last->next = request;
    else service->first = request;
    service->last = request;
    ++service->count;
    xr_cond_signal(&service->wake);
    xr_mutex_unlock(&service->lock);
    return XRT_MANAGED_OK;
}

XRAY_API XrtManagedStatus xrt_native_resolve_begin(const XrtStringBacking *host,
    XrtResolveWait *wait, XrtManagedFrame *frame, size_t slot) {
    XrtScheduler *s = xrt_execution_tasks();
    XrtManagedHeader *dest = NULL;
    XrtValueRoot *owner = xrt_value_root_active();
    if (!s || !owner || owner->implicit || !wait || wait->request || wait->ready ||
        !xrt_backing_string_matches((const XrtManagedHeader *)host) ||
        xrt_managed_frame_root(frame) != xrt_native_values_existing_root(owner) ||
        xrt_managed_slot_borrow(frame, slot, &dest) != XRT_MANAGED_OK || dest) return XRT_MANAGED_ARGUMENT;
    XrOsResolveRows rows = {0};
    if (memchr(host->bytes, 0, host->length) || xr_os_resolve_literal(host->bytes, &rows) == XR_OS_RESOLVE_DONE)
        return resolve_publish(&rows, frame, slot);

    xrt_sched_lock(s);
    XrtManagedStatus status = XRT_MANAGED_CLOSED;
    if (!s->disposing && !atomic_load_explicit(&s->core->closing, memory_order_relaxed)) {
        status = s->billing ? XRT_MANAGED_OK : xrt_native_values_prepare(s->values, &s->billing);
        if (status == XRT_MANAGED_OK) status = resolve_submit(s, host, wait);
    }
    xrt_sched_unlock(s);
    return status;
}

XRAY_API XrtManagedStatus xrt_native_resolve_finish(XrtResolveWait *wait,
    XrtManagedFrame *frame, size_t slot) {
    if (!wait || !wait->request || wait->ready != XRT_TASK_PARKED ||
        wait->request->scheduler != xrt_execution_tasks()) return XRT_MANAGED_ARGUMENT;
    XrtResolveRequest *request = wait->request;
    XrtScheduler *s = request->scheduler;
    xrt_sched_lock(s);
    XrtResolveState state = request->state;
    XrOsResolveRows rows = {0};
    XrOsResolveStatus resolved = XR_OS_RESOLVE_DONE;
    if (state == RESOLVE_DONE) {
        rows = request->rows;
        resolved = request->status;
    }
    xrt_sched_unlock(s);
    xrt_native_resolve_drop(wait);
    if (state != RESOLVE_DONE) return XRT_MANAGED_ARGUMENT;
    if (resolved == XR_OS_RESOLVE_MEMORY) return XRT_MANAGED_OOM;
    return resolve_publish(&rows, frame, slot);
}

XRAY_API void xrt_native_resolve_drop(XrtResolveWait *wait) {
    if (!wait || !wait->request) return;
    XrtResolveRequest *request = wait->request;
    XrtScheduler *s = request->scheduler;
    *wait = (XrtResolveWait){0};
    xrt_sched_lock(s);
    if (request->state == RESOLVE_PENDING) (void)resolve_revoke(request);
    xrt_sched_unlock(s);
    resolve_request_drop(request);
}
