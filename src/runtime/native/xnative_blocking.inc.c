/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_blocking.inc.c - Hosted scheduler lease and dormant substitutes
 */
enum { BLOCKING_DELAY_NS = 20000, BLOCKING_RECHECK_NS = 1000000, BLOCKING_SPARE_LIMIT = 2048 };

typedef struct XrtBlockingWorker {
    xr_thread_t thread;
    struct XrtBlockingWorker *next;
} XrtBlockingWorker;

/* The mutex publishes the lease and return requests. Guest code runs with
 * the lease but without the mutex. An original or substitute stack inside
 * the OS holds only its detached frame chain and the raw host operands. */
typedef struct XrtBlockingPool {
    xr_mutex_t lock;
    xr_cond_t change;
    xr_thread_t monitor;
    XrtExecutionLoan execution;
    XrtBlockingWorker *workers;
    XrtExecutionFailure failure;
    uint64_t owner, eligible;
    unsigned worker_count, idle, blocked, returning, paused;
    bool offered, closing, failed;
} XrtBlockingPool;

static bool blocking_demand(const XrtSingleScheduler *s) {
    return s->fault == XRT_MANAGED_OK && !s->unobserved &&
        (s->first || xrt_single_timer_pending(s) || (s->scalar_pool && s->scalar_pool->outstanding));
}

static bool blocking_can_substitute(const XrtBlockingPool *pool) {
    return !pool->owner && !pool->returning && !pool->paused && pool->offered;
}

static uint64_t blocking_offer_delay(const XrtBlockingPool *pool) {
    uint64_t now = xr_time_monotonic_ns();
    if (!now || now >= pool->eligible || pool->eligible-now > BLOCKING_RECHECK_NS) return 0;
    return pool->eligible-now;
}

static void blocking_offer(XrtBlockingPool *pool, uint64_t delay) {
    bool demand = !pool->failed && !pool->closing && blocking_demand(pool->execution.tasks);
    pool->offered = demand;
    pool->eligible = 0;
    if (demand) {
        uint64_t now = xr_time_monotonic_ns();
        pool->eligible = now <= UINT64_MAX - delay ? now + delay : now;
    }
}

static void blocking_clear_turn_frames(const XrtSingleScheduler *s) {
    XrtManagedRoot *root = xrt_native_values_existing_root(s->values);
    if (!root) return;
    XrtManagedStrand strand = {0};
    XR_CHECK(xrt_managed_strand_detach(root,&strand) == XRT_MANAGED_OK &&
        xrt_managed_strand_discard(&strand) == XRT_MANAGED_OK,
        "a substitute retires only the finished dispatch turn's frame chain");
}

static void blocking_turn(void *context) {
    XrtSingleScheduler *s = context;
    s->driving = true;
    if (xrt_single_timer_pending(s)) xrt_single_timer_step(s,false);
    if (s->fault == XRT_MANAGED_OK && !s->unobserved) {
        XrtTaskResult result = {0};
        XrtSingleTask *done = scalar_take(s->scalar_pool,false,false,&result);
        if (done) step_end(s,done,&(XrtTaskStep){.result=result});
        else if (s->first) run_one(s);
    }
    blocking_clear_turn_frames(s);
}

static bool blocking_task_caught(void *context, XrtExecutionFailure *failure) {
    bool caught = task_caught(context,failure);
    blocking_clear_turn_frames(context);
    return caught;
}

static void *blocking_worker(void *context) {
    XrtBlockingPool *pool = context;
    XrtSingleScheduler *s = pool->execution.tasks;
    const uint64_t thread = xr_thread_current_id();
    XR_CHECK(thread != 0, "each scheduler lease has an operating system thread");
    xr_mutex_lock(&pool->lock);
    while (!pool->closing) {
        if (!blocking_can_substitute(pool)) {
            xr_cond_wait(&pool->change,&pool->lock);
            continue;
        }
        uint64_t delay = blocking_offer_delay(pool);
        if (delay) {
            (void)xr_cond_wait_for_ns(&pool->change,&pool->lock,delay);
            continue;
        }
        --pool->idle;
        pool->owner = thread;
        pool->offered = false;
        xr_mutex_unlock(&pool->lock);

        XrtExecutionFailure failure = {0};
        bool completed = xrt_execution_loan_run(&pool->execution,blocking_turn,
            blocking_task_caught,s,&failure);

        xr_mutex_lock(&pool->lock);
        XR_CHECK(pool->owner == thread && !s->current,"substitute must finish its turn before returning the lease");
        if (!completed && !pool->failed) {
            pool->failure = failure;
            pool->failed = true;
        } else xrt_execution_failure_drop(&failure);
        blocking_offer(pool,s->first ? 0 : BLOCKING_RECHECK_NS);
        pool->owner = 0;
        ++pool->idle;
        xr_cond_broadcast(&pool->change);
    }
    xr_mutex_unlock(&pool->lock);
    return NULL;
}

static void blocking_start_spare(XrtBlockingPool *pool, XrtBillingOwner *billing) {
    void *memory = NULL;
    if (xrt_managed_metadata_allocate(billing,sizeof(XrtBlockingWorker),&memory) != XRT_MANAGED_OK) return;
    XrtBlockingWorker *worker = memory;
    if (!xr_thread_create(&worker->thread,blocking_worker,pool)) {
        xrt_managed_metadata_free(billing,worker,sizeof(*worker));
        return;
    }
    /* The new thread cannot consume the offer before this critical section ends. */
    worker->next = pool->workers;
    pool->workers = worker;
    ++pool->worker_count;
    ++pool->idle;
}

/* Provisioning belongs to the monitor, never to the thread about to enter a
 * host call. The lease stays unclaimed under the mutex during provisioning,
 * so the execution billing callbacks remain serialized with guest work. */
static void *blocking_monitor(void *context) {
    XrtBlockingPool *pool = context;
    xr_mutex_lock(&pool->lock);
    while (!pool->closing) {
        if (!blocking_can_substitute(pool) || pool->idle || pool->worker_count == BLOCKING_SPARE_LIMIT) {
            xr_cond_wait(&pool->change,&pool->lock);
            continue;
        }
        uint64_t delay = blocking_offer_delay(pool);
        if (!delay) blocking_start_spare(pool,pool->execution.tasks->billing);
        if (!pool->idle) (void)xr_cond_wait_for_ns(&pool->change,&pool->lock,
            delay ? delay : BLOCKING_RECHECK_NS);
    }
    xr_mutex_unlock(&pool->lock);
    return NULL;
}

static XrtBlockingPool *blocking_prepare(XrtSingleScheduler *s) {
    if (!blocking_demand(s) || prepare(s) != XRT_MANAGED_OK) return NULL;
    void *memory = NULL;
    if (xrt_managed_metadata_allocate(s->billing,sizeof(XrtBlockingPool),&memory) != XRT_MANAGED_OK) return NULL;
    XrtBlockingPool *pool = memory;
    *pool = (XrtBlockingPool){.execution=xrt_execution_loan_capture(),.owner=xr_thread_current_id()};
    XR_CHECK(pool->execution.tasks == s && pool->owner,"only a bound execution can publish a host call");
    xr_mutex_init(&pool->lock);
    xr_cond_init(&pool->change);
    if (!xr_thread_create(&pool->monitor,blocking_monitor,pool)) {
        xr_cond_destroy(&pool->change);
        xr_mutex_destroy(&pool->lock);
        xrt_managed_metadata_free(s->billing,pool,sizeof(*pool));
        return NULL;
    }
    s->blocking_pool = pool;
    return pool;
}

static bool blocking_release(XrtBlockingPool *pool, XrtBlockingCall *call) {
    XrtSingleScheduler *s = pool->execution.tasks;
    XrtManagedRoot *root = xrt_native_values_existing_root(s->values);
    if (root && xrt_managed_strand_detach(root,&call->strand) != XRT_MANAGED_OK) return false;
    XR_CHECK(pool->owner == xr_thread_current_id(),"only the current scheduler owner may return the lease");
    call->pool = pool;
    call->task = s->current;
    call->mask = s->native_cancel_mask;
    call->driving = s->driving;
    s->current = NULL;
    s->native_cancel_mask = false;
    pool->owner = 0;
    return true;
}

static void blocking_acquire(XrtBlockingCall *call) {
    XrtBlockingPool *pool = call->pool;
    XrtSingleScheduler *s = pool->execution.tasks;
    XR_CHECK(!pool->owner && !s->current,"one operating system thread owns the Xray execution");
    pool->owner = xr_thread_current_id();
    if (call->strand.root) XR_CHECK(xrt_managed_strand_reattach(&call->strand) == XRT_MANAGED_OK,
        "the returning thread restores its own native frame chain");
    s->current = call->task;
    s->native_cancel_mask = call->mask;
    s->driving = call->driving;
    call->pool = NULL;
}

XR_FUNC void xrt_blocking_enter(void *context) {
    XrtBlockingCall *call = context;
    XrtSingleScheduler *s = xrt_execution_tasks();
    if (!s || s->disposing) return;
    XR_CHECK(call && !call->pool,"the host observer supplies a fresh call token");
    XrtBlockingPool *pool = s->blocking_pool ? s->blocking_pool : blocking_prepare(s);
    if (!pool) return;
    xr_mutex_lock(&pool->lock);
    if (blocking_release(pool,call)) {
        ++pool->blocked;
        blocking_offer(pool,BLOCKING_DELAY_NS);
        xr_cond_broadcast(&pool->change);
    }
    xr_mutex_unlock(&pool->lock);
}

XR_FUNC void xrt_blocking_leave(void *context) {
    XrtBlockingCall *call = context;
    XrtBlockingPool *pool = call->pool;
    if (!pool) return;
    xr_mutex_lock(&pool->lock);
    ++pool->returning;
    while (pool->owner) xr_cond_wait(&pool->change,&pool->lock);
    --pool->returning;
    --pool->blocked;
    blocking_acquire(call);
    xr_mutex_unlock(&pool->lock);
}

XR_FUNC void xrt_blocking_rethrow(void) {
    XrtSingleScheduler *s = xrt_execution_tasks();
    XrtBlockingPool *pool = s ? s->blocking_pool : NULL;
    if (!pool || !pool->failed) return;
    pool->failed = false;
    xrt_execution_rethrow_take(&pool->failure);
}

/* With no ready work the driver yields to any syscall that has returned.
 * A bounded wait lets the driver service timers and scalar completions. */
static bool blocking_pending(const XrtSingleScheduler *s) {
    return s->blocking_pool && s->blocking_pool->blocked != 0;
}

static bool blocking_pause(XrtSingleScheduler *s, bool returning_only) {
    XrtBlockingPool *pool = s->blocking_pool;
    XrtBlockingCall call = {0};
    xr_mutex_lock(&pool->lock);
    bool published = pool->blocked && (!returning_only || pool->returning) && blocking_release(pool,&call);
    if (published) {
        ++pool->paused;
        pool->offered = false;
        xr_cond_broadcast(&pool->change);
        if (!returning_only) (void)xr_cond_wait_for_ns(&pool->change,&pool->lock,BLOCKING_RECHECK_NS);
        while (pool->owner || pool->returning) xr_cond_wait(&pool->change,&pool->lock);
        --pool->paused;
        blocking_acquire(&call);
    }
    xr_mutex_unlock(&pool->lock);
    if (!pool->closing) xrt_blocking_rethrow();
    return published;
}

static void blocking_dispose(XrtSingleScheduler *s) {
    XrtBlockingPool *pool = s->blocking_pool;
    if (!pool) return;
    xr_mutex_lock(&pool->lock);
    pool->closing = true;
    xr_cond_broadcast(&pool->change);
    xr_mutex_unlock(&pool->lock);
    XR_CHECK(xr_thread_join(pool->monitor,NULL) == 0,"retire the blocking monitor before its execution");
    while (blocking_pending(s)) XR_CHECK(blocking_pause(s,false),"retirement waits for every host call to return");
    while (pool->workers) {
        XrtBlockingWorker *worker = pool->workers;
        XR_CHECK(xr_thread_join(worker->thread,NULL) == 0,"retire every sleeping substitute before its execution");
        pool->workers = worker->next;
        xrt_managed_metadata_free(s->billing,worker,sizeof(*worker));
    }
    xrt_execution_failure_drop(&pool->failure);
    xr_cond_destroy(&pool->change);
    xr_mutex_destroy(&pool->lock);
    xrt_managed_metadata_free(s->billing,pool,sizeof(*pool));
    s->blocking_pool = NULL;
}
