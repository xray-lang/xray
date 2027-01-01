/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_resolve.inc.c - Name lookups beside the tasks that wait for them
 *
 * KEY CONCEPT:
 *   The lookup of the system blocks its thread until an answer comes, which a
 *   bad name can delay by many seconds, and nothing interrupts it. So each
 *   lookup has a thread of its own, up to RESOLVE_THREADS of them, and further
 *   names wait for their turn. The task is parked meanwhile: its cancellation
 *   or its deadline ends the wait at once, and the thread goes on until the
 *   system answers. A thread without work for a while ends.
 *   During the call a thread uses its own record alone. A process that ends
 *   leaves the record to it and does not wait. An embedder may unload this
 *   code next, so there the end waits for every answer.
 */
enum { RESOLVE_THREADS = 64 };
#define RESOLVE_IDLE_NS UINT64_C(10000000000)

typedef enum XrtResolveState { RESOLVE_PENDING, RESOLVE_DONE, RESOLVE_EXPIRED, RESOLVE_REVOKED } XrtResolveState;

typedef struct XrtResolveRequest {
    struct XrtResolveRequest *next;
    XrtScheduler *scheduler;
    XrtBillingOwner *billing;
    size_t extent;
    /* The waiting task has one, and the queue or the thread that took it. */
    _Atomic(unsigned) references;
    XrtTaskPark park;
    XrtTimerEntry timer;
    uint64_t timer_generation;
    XrtResolveState state;
    XrOsResolveStatus status;
    XrOsResolveRows rows;
    XrtTaskResult wake;
} XrtResolveRequest;

static char *resolve_hostname(XrtResolveRequest *request) {
    /* The hostname and terminator follow the request in the same billed block. */
    return (char *)(request + 1);
}

/* Who has the record of a thread: the service, the thread while the system
 * looks a name up, or the thread for good once the process leaves it behind. */
enum { RESOLVE_SERVING, RESOLVE_CALLING, RESOLVE_LEFT };

/* Not billed: the thread may outlive the execution. */
typedef struct XrtResolveWorker {
    struct XrtResolveWorker *next;
    struct XrtResolveService *service;
    XrtServiceThread thread;
    XrtResolveRequest *request;
    _Atomic(uint8_t) holder;
    XrOsResolveStatus status;
    XrOsResolveRows rows;
    char name[XR_OS_RESOLVE_NAME];
} XrtResolveWorker;

/* The lock nests in the scheduler's. Requests and their states belong to the
 * scheduler lock. */
typedef struct XrtResolveService {
    XrtScheduler *scheduler;
    xr_mutex_t lock;
    xr_cond_t wake;
    XrtResolveRequest *first, *last;
    /* Those that serve, and those that ended and were not joined yet. */
    XrtResolveWorker *workers, *ended;
    /* The queue; the threads that serve, those of them that did not begin yet,
     * and those that are in the system. */
    unsigned queued, live, starting, calling;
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
    (void)xrt_sched_timer_cancel(&request->timer, request->timer_generation);
    external_wait_end(s, &request->park, wake);
}

/* Under the service lock: the next name, after a wait for one. False when the
 * service closes, and after a long wait. While another thread is still to
 * start this one stays, because that may never happen. */
static bool resolve_take(XrtResolveService *service, XrtResolveWorker *self) {
    const uint64_t set = service->scheduler->lookup_idle_ns, idle = set ? set : RESOLVE_IDLE_NS;
    while (!service->closing && !service->first)
        if (!xr_cond_wait_for_ns(&service->wake, &service->lock, idle) && !service->closing && !service->first &&
            !service->starting) return false;
    if (service->closing) return false;
    XrtResolveRequest *request = service->first;
    service->first = request->next;
    if (!service->first) service->last = NULL;
    request->next = NULL;
    --service->queued;
    ++service->calling;
    self->request = request;
    memcpy(self->name, resolve_hostname(request), strlen(resolve_hostname(request)) + 1u);
    atomic_store_explicit(&self->holder, RESOLVE_CALLING, memory_order_relaxed);
    return true;
}

static void resolve_deliver(XrtResolveService *service, XrtResolveWorker *self) {
    XrtScheduler *s = service->scheduler;
    xrt_sched_lock(s);
    xr_mutex_lock(&service->lock);
    XrtResolveRequest *request = self->request;
    self->request = NULL;
    --service->calling;
    xr_mutex_unlock(&service->lock);
    if (request->state == RESOLVE_PENDING) {
        request->status = self->status;
        request->rows = self->rows;
        resolve_terminal(request, RESOLVE_DONE, true);
    }
    xrt_sched_unlock(s);
    resolve_request_drop(request);
}

static void resolve_workers_join(XrtScheduler *s, XrtResolveWorker *worker) {
    while (worker) {
        XrtResolveWorker *next = worker->next;
        xrt_sched_service_join(s, &worker->thread);
        xr_free(worker);
        worker = next;
    }
}

static void *resolve_worker(void *context) {
    XrtResolveWorker *self = context;
    XrtResolveService *service = self->service;
    xr_mutex_lock(&service->lock);
    --service->starting;
    while (resolve_take(service, self)) {
        xr_mutex_unlock(&service->lock);
        self->status = xr_os_resolve_hostname(self->name, &self->rows);
        uint8_t calling = RESOLVE_CALLING;
        if (!atomic_compare_exchange_strong_explicit(&self->holder, &calling, RESOLVE_SERVING,
                memory_order_acq_rel, memory_order_acquire)) {
            /* The execution is gone. */
            xr_free(self);
            return NULL;
        }
        resolve_deliver(service, self);
        xr_mutex_lock(&service->lock);
    }
    XrtResolveWorker *ended = NULL;
    if (!service->closing) {
        /* Each thread that ends joins the one that ended before it. */
        XrtResolveWorker **link = &service->workers;
        while (*link != self) link = &(*link)->next;
        *link = self->next;
        self->next = NULL;
        --service->live;
        ended = service->ended;
        service->ended = self;
    }
    xr_mutex_unlock(&service->lock);
    resolve_workers_join(service->scheduler, ended);
    return NULL;
}

/* Under the scheduler lock. */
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
        core->resolver = service;
    }
    *output = core->resolver;
    return XRT_MANAGED_OK;
}

/* Under the scheduler lock: queues the request, for which one more thread
 * starts when every other one has a name already. Without memory for that
 * thread the name waits for the others, if there are any. */
static bool resolve_enqueue(XrtResolveService *service, XrtResolveRequest *request) {
    XrtResolveWorker *worker = NULL;
    xr_mutex_lock(&service->lock);
    const bool begun = service->live > service->starting;
    if (service->live < RESOLVE_THREADS && service->queued >= service->live - service->calling) {
        worker = xr_malloc(sizeof(*worker));
        if (!worker && !service->live) {
            xr_mutex_unlock(&service->lock);
            return false;
        }
    }
    if (worker) {
        *worker = (XrtResolveWorker){.next=service->workers, .service=service};
        atomic_init(&worker->holder, RESOLVE_SERVING);
        service->workers = worker;
        ++service->live;
        ++service->starting;
    }
    if (service->last) service->last->next = request;
    else service->first = request;
    service->last = request;
    ++service->queued;
    xr_cond_signal(&service->wake);
    xr_mutex_unlock(&service->lock);
    if (worker)
        xrt_sched_service_start(service->scheduler, &worker->thread, resolve_worker, worker, "name lookups", begun);
    return true;
}

/* Under the scheduler lock: the task no longer waits. A queued request is
 * withdrawn; a thread that has it in the system keeps its reference until
 * that answers. */
static void resolve_withdraw(XrtResolveRequest *request, XrtResolveState state) {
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
            --service->queued;
            removed = true;
            break;
        }
        prior = at;
    }
    xr_mutex_unlock(&service->lock);
    resolve_terminal(request, state, true);
    if (removed) resolve_request_drop(request);
}

static bool resolve_revoke(void *context) {
    XrtResolveRequest *request = context;
    if (request->state != RESOLVE_PENDING) return false;
    resolve_withdraw(request, RESOLVE_REVOKED);
    return true;
}

/* Under the scheduler lock. A clock that fails can measure no limit, so the
 * wait ends then too. */
static void resolve_expire(void *context, XrtTimerEvent event) {
    (void)event;
    XrtResolveRequest *request = context;
    if (request->state == RESOLVE_PENDING) resolve_withdraw(request, RESOLVE_EXPIRED);
}

/* Close before guest runners retire. */
static void resolve_service_close(XrtSchedCore *core) {
    XrtResolveService *service = core->resolver;
    if (!service) return;
    xr_mutex_lock(&service->lock);
    service->closing = true;
    XrtResolveRequest *queued = service->first;
    service->first = service->last = NULL;
    service->queued = 0;
    for (XrtResolveWorker *worker = service->workers; worker; worker = worker->next)
        if (worker->request && worker->request->state == RESOLVE_PENDING)
            resolve_terminal(worker->request, RESOLVE_REVOKED, false);
    xr_cond_broadcast(&service->wake);
    xr_mutex_unlock(&service->lock);
    while (queued) {
        XrtResolveRequest *next = queued->next;
        resolve_terminal(queued, RESOLVE_REVOKED, false);
        resolve_request_drop(queued);
        queued = next;
    }
}

/* After the close, which every thread outside the system obeys at once. A
 * process that ends leaves the others to their calls. */
static void resolve_service_join(XrtScheduler *s) {
    XrtResolveService *service = s->core->resolver;
    if (!service) return;
    XrtResolveWorker *joined = service->ended;
    for (XrtResolveWorker *worker = service->workers, *next; worker; worker = next) {
        next = worker->next;
        /* The record may be gone as soon as it is left to its thread. */
        const XrtServiceThread thread = worker->thread;
        xr_mutex_lock(&service->lock);
        XrtResolveRequest *request = worker->request;
        xr_mutex_unlock(&service->lock);
        uint8_t calling = RESOLVE_CALLING;
        if (s->owns_process && atomic_compare_exchange_strong_explicit(&worker->holder, &calling, RESOLVE_LEFT,
                memory_order_acq_rel, memory_order_acquire)) {
            xrt_sched_service_leave(s, &thread);
            resolve_request_drop(request);
            continue;
        }
        worker->next = joined;
        joined = worker;
    }
    resolve_workers_join(s, joined);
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

/* Under the scheduler lock. DEADLINE is on the monotonic clock in
 * milliseconds, or 0 for none. */
static XrtManagedStatus resolve_submit(XrtScheduler *s, const XrtStringBacking *host, uint64_t deadline,
    XrtNativeWait *wait) {
    static const XrtNativeWaitOps operations = {resolve_wait_resume, resolve_wait_drop};
    XrtResolveService *service = NULL;
    XrtManagedStatus status = resolve_service_get(s, &service);
    if (status != XRT_MANAGED_OK) return status;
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
    atomic_init(&request->timer.wheel, NULL);
    memcpy(resolve_hostname(request), host->bytes, host->length + 1u);
    status = xrt_sched_park_arm(s, resolve_revoke, request, &request->park);
    if (status != XRT_MANAGED_OK) {
        resolve_request_drop(request);
        return status;
    }
    /* The park and pending-progress mark precede publication. */
    ++s->core->external_waits;
    atomic_store_explicit(&request->references, 2u, memory_order_relaxed);
    if (!resolve_enqueue(service, request)) {
        resolve_terminal(request, RESOLVE_REVOKED, false);
        resolve_request_drop(request);
        status = XRT_MANAGED_OOM;
    } else if (deadline) {
        const uint64_t now = xr_time_monotonic_ms(), left = deadline > now ? deadline - now : 0;
        status = xrt_sched_timer_arm(s, &request->timer, left > INT64_MAX ? INT64_MAX : (int64_t)left,
            resolve_expire, request, &request->timer_generation);
        if (status != XRT_MANAGED_OK) resolve_withdraw(request, RESOLVE_REVOKED);
    }
    if (status != XRT_MANAGED_OK) {
        resolve_request_drop(request);
        return status;
    }
    *wait = (XrtNativeWait){.request=request,.ready=XRT_TASK_PARKED,.operations=&operations};
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_resolve_begin(XrtNativeWait *wait, const XrtStringBacking *host, uint64_t deadline,
    XrtManagedHeader **empty) {
    XrtScheduler *s = xrt_execution_tasks();
    XrtValueRoot *owner = xrt_value_root_active();
    XRT_PROVEN(s && owner && !owner->implicit && wait && !wait->request && !wait->ready &&
        xrt_backing_string_matches((const XrtManagedHeader *)host) && empty && !*empty,
        "a resolve starts from an empty wait into an empty output");
    XrOsResolveRows rows = {0};
    if (host->length >= XR_OS_RESOLVE_NAME || memchr(host->bytes, 0, host->length) ||
            xr_os_resolve_literal(host->bytes, &rows) == XR_OS_RESOLVE_DONE)
        return resolve_publish(&rows, empty);

    xrt_sched_lock(s);
    XrtManagedStatus status = XRT_MANAGED_CLOSED;
    if (!s->disposing && !atomic_load_explicit(&s->core->closing, memory_order_relaxed)) {
        status = s->billing ? XRT_MANAGED_OK : xrt_native_values_prepare(s->values, &s->billing);
        if (status == XRT_MANAGED_OK) status = resolve_submit(s, host, deadline, wait);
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
    const XrtResolveState state = request->state;
    xrt_sched_unlock(s);
    XRT_PROVEN(state == RESOLVE_DONE || state == RESOLVE_EXPIRED,
        "a resolve finishes only after its provider completed it");
    /* The provider wrote its answer before the state, and never again. */
    const XrOsResolveRows rows = request->rows;
    const XrOsResolveStatus resolved = request->status;
    xrt_native_wait_drop(wait);
    if (state == RESOLVE_EXPIRED) return XRT_MANAGED_OK;
    if (resolved == XR_OS_RESOLVE_MEMORY) return XRT_MANAGED_OOM;
    return resolve_publish(&rows, empty);
}

/* The addresses of a host in the order of the provider, none when it knows
 * no address. Null when the deadline came first. */
XRAY_API XrtManagedHeader *xrt_net_resolve(XrtNativeWait *wait, const XrtStringBacking *host, int64_t deadline,
    uint32_t source) {
    XrtResolveRequest *request = wait->request;
    if (request && xrt_native_wait_cancelled(wait, request->wake, source)) return NULL;
    XrtManagedHeader *addresses = NULL;
    const XrtManagedStatus status = request ? xrt_resolve_finish(wait, &addresses) :
        xrt_resolve_begin(wait, host, deadline < 0 ? 1u : (uint64_t)deadline, &addresses);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, source);
    return addresses;
}
