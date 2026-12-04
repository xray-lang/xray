/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_blocking.inc.c - Hosted scheduler lease and dormant substitutes
 */
enum { BLOCKING_DELAY_NS = 20000, BLOCKING_RECHECK_NS = 1000000,
    BLOCKING_SCALAR_BATCH = 4,
    BLOCKING_LIMIT = 2048, BLOCKING_MAX_LIMIT = 8192,
    BLOCKING_STALL_NS = 100000000, BLOCKING_EXHAUSTED_NS = 1000000000,
    BLOCKING_REPORT_NS = 250000000 };

typedef struct XrtBlockingWorker {
    xr_thread_t thread;
    struct XrtBlockingWorker *next;
} XrtBlockingWorker;

struct XrtWorkerDrive {
    XrtSingleScheduler *scheduler;
    XrtSingleTask *until;
    XrtManagedStatus status;
    uint64_t timer_wake, previous_worker, next_worker;
    bool root, claimed, done;
};

typedef struct XrtMainFailure {
    XrtExecutionFailure error;
    bool pending;
} XrtMainFailure;

typedef struct XrtMainHost {
    XrtHostLoop loop;
    XrtBlockingCall driver;
    XrtMainFailure failure;
    unsigned posts;
    bool posted, waiting, draining, quitting, detaching;
} XrtMainHost;

static XR_THREAD_LOCAL bool blocking_host_callback;

/* The mutex publishes the lease and return requests. Guest code runs with
 * the lease but without the mutex. An original or substitute stack inside
 * the OS holds only its detached frame chain and the raw host operands. */
typedef struct XrtBlockingPool {
    xr_mutex_t lock;
    xr_cond_t change, main_worker_ready, main_driver_ready;
    xr_thread_t monitor;
    xr_thread_t reporter;
    XrtExecutionLoan execution;
    XrtBlockingWorker *workers;
    XrtBlockingCall *calls;
    XrtBlockingCall *main_call;
    XrtMainHost *host;
    XrtWorkerDrive *drive;
    XrtExecutionFailure failure;
    XrtBlockingLimits limits;
    uint64_t owner, eligible, saturated_since;
    unsigned worker_count, idle, inflight, blocked, returning, paused, main_worker_waiters;
    unsigned limit;
    bool offered, closing, failed, terminating, reporter_started;
    bool main_turn_requested, main_turn_started, main_turn_failed, main_turn_direct;
} XrtBlockingPool;

/* Raw calls and host transitions can interrupt a normal main dispatch. */
static void blocking_notify_all(XrtBlockingPool *pool) {
    xr_cond_broadcast(&pool->change);
    if (pool->main_worker_waiters) xr_cond_broadcast(&pool->main_worker_ready);
    if (pool->main_turn_direct) xr_cond_signal(&pool->main_driver_ready);
}

static bool blocking_demand(const XrtSingleScheduler *s) {
    return s->fault == XRT_MANAGED_OK && !s->unobserved &&
        (s->first || xrt_single_timer_pending(s) || (s->scalar_pool && s->scalar_pool->outstanding));
}

static bool blocking_can_substitute(const XrtBlockingPool *pool) {
    return !pool->owner && !pool->returning && !pool->paused && !pool->terminating &&
        !pool->main_turn_started && pool->offered && (!pool->host || !pool->host->waiting);
}

static bool blocking_host_ready(const XrtBlockingPool *pool) {
    const XrtSingleScheduler *s = pool->execution.tasks;
    return (pool->host && pool->host->failure.pending) ||
        s->main_first || s->unobserved || pool->failed || s->fault != XRT_MANAGED_OK;
}

/* Ready records are inspected only when the scheduler has returned its lease.
 * Dropping the mutex around post lets an application take its own loop lock. */
static void blocking_host_post(XrtBlockingPool *pool) {
    XrtMainHost *host = pool->host;
    if (!host || host->posted || host->draining || host->quitting || host->detaching ||
        pool->owner || pool->returning) return;
    if (!host->waiting && !blocking_host_ready(pool)) return;
    host->posted = true;
    ++host->posts;
    XrtHostLoop loop = host->loop;
    xr_mutex_unlock(&pool->lock);
    blocking_host_callback = true;
    loop.post(loop.ctx);
    blocking_host_callback = false;
    xr_mutex_lock(&pool->lock);
    --host->posts;
    blocking_notify_all(pool);
}

/* While a thread can execute guest work, each call still inside the OS has
 * been compensated by that lease, including when an original thread is the
 * one returning the capacity. One last holder may block without a substitute. */
static bool blocking_at_capacity(const XrtBlockingPool *pool) {
    return pool->inflight - (pool->main_call != NULL) > pool->limit;
}

static XrtBlockingLimits blocking_limits(XrtBlockingLimits limits) {
    if (!limits.maximum || limits.maximum > BLOCKING_MAX_LIMIT) limits.maximum = BLOCKING_MAX_LIMIT;
    if (!limits.initial) limits.initial = BLOCKING_LIMIT;
    if (limits.initial > limits.maximum) limits.initial = limits.maximum;
    if (!limits.increment) limits.increment = BLOCKING_LIMIT;
    if (!limits.stalled_ns) limits.stalled_ns = BLOCKING_STALL_NS;
    if (!limits.exhausted_ns) limits.exhausted_ns = BLOCKING_EXHAUSTED_NS;
    return limits;
}

static uint64_t blocking_offer_delay(const XrtBlockingPool *pool) {
    uint64_t now = xr_time_monotonic_ns();
    if (!now || now >= pool->eligible) return 0;
    uint64_t remaining = pool->eligible - now;
    const XrtWorkerDrive *drive = pool->drive;
    bool timer_handoff = drive && !drive->claimed && drive->timer_wake;
    return remaining > BLOCKING_RECHECK_NS && !pool->host && !timer_handoff ? 0 : remaining;
}

static void blocking_offer(XrtBlockingPool *pool, uint64_t delay) {
    XrtSingleScheduler *s = pool->execution.tasks;
    bool demand = !pool->failed && !pool->closing &&
        (!pool->host || !pool->host->failure.pending) && blocking_demand(s);
    pool->offered = demand;
    pool->eligible = 0;
    if (demand) {
        uint64_t now = xr_time_monotonic_ns();
        /* A hosted timer can sleep on the pool condition until the wheel
         * advances. A new lease turn can update it before then. */
        if (pool->host && !pool->blocked && !s->first && !(s->scalar_pool && s->scalar_pool->outstanding)) {
            pool->eligible = xrt_single_timer_next_system_wake(s,now);
            if (pool->eligible) return;
        }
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

static bool blocking_publish_scalars(XrtSingleScheduler *s) {
    if (s->requested_workers < 2 || !s->blocking_pool->blocked) return false;
    /* Publish only ready isolated leaves. The bound limits the time a
     * returning host call can wait while this substitute holds the lease. */
    unsigned published = 0;
    while (published < BLOCKING_SCALAR_BATCH && s->first && s->first->isolated_scalar &&
        publish_ready_scalar(s,true,false))
        ++published;
    return published != 0;
}

static void blocking_turn(void *context) {
    XrtSingleScheduler *s = context;
    s->driving = true;
    if (xrt_single_timer_pending(s)) xrt_single_timer_step(s,false);
    if (s->fault == XRT_MANAGED_OK && !s->unobserved) {
        XrtTaskResult result = {0};
        XrtSingleTask *done = scalar_take(s->scalar_pool,false,&result);
        if (done) step_end(s,done,&(XrtTaskStep){.result=result});
        else if (s->first && !blocking_publish_scalars(s))
            run_one(s,claim_ready(&s->first,&s->last));
    }
    blocking_clear_turn_frames(s);
}

static bool blocking_task_caught(void *context, XrtExecutionFailure *failure) {
    bool caught = task_caught(context,failure);
    blocking_clear_turn_frames(context);
    return caught;
}

static void blocking_drive_steps(void *context) {
    XrtWorkerDrive *drive = context;
    drive->status = drive_scalar_tasks(drive->scheduler,drive->until,drive->root,drive);
}

static bool blocking_drive_caught(void *context, XrtExecutionFailure *failure) {
    XrtWorkerDrive *drive = context;
    return blocking_task_caught(drive->scheduler,failure);
}

static void blocking_drive_loop(void *context) {
    XrtWorkerDrive *drive = context;
    XrtExecutionFailure failure = {0};
    xrt_execution_loop(blocking_drive_steps,blocking_drive_caught,drive,&failure);
    blocking_clear_turn_frames(drive->scheduler);
}

/* A raw call or a finished await ends the peer's dispatch turn. Leave its
 * completed channel operations ready on the ordinary queue. */
static void blocking_merge_peer_ready(XrtSingleScheduler *s) {
    if (!s->peer_first) return;
    if (s->last) s->last->next = s->peer_first;
    else s->first = s->peer_first;
    s->last = s->peer_last;
    s->peer_first = s->peer_last = NULL;
}

static void *blocking_worker(void *context) {
    XrtBlockingPool *pool = context;
    XrtSingleScheduler *s = pool->execution.tasks;
    const uint64_t thread = xr_thread_current_id();
    XR_CHECK(thread != 0, "each scheduler lease has an operating system thread");
    xr_mutex_lock(&pool->lock);
    while (!pool->closing) {
        XrtWorkerDrive *drive = pool->drive;
        bool other_worker = drive && !drive->claimed && (drive->previous_worker == thread ||
            (drive->next_worker && drive->next_worker != thread));
        if (other_worker || !blocking_can_substitute(pool) || blocking_at_capacity(pool)) {
            if (pool->main_turn_started && !pool->blocked && !pool->host) {
                ++pool->main_worker_waiters;
                xr_cond_wait(&pool->main_worker_ready,&pool->lock);
                --pool->main_worker_waiters;
            } else xr_cond_wait(&pool->change,&pool->lock);
            continue;
        }
        uint64_t delay = blocking_offer_delay(pool);
        if (delay) {
            (void)xr_cond_wait_for_ns(&pool->change,&pool->lock,delay);
            continue;
        }
        --pool->idle;
        pool->owner = thread;
        pool->main_turn_started = pool->main_turn_requested;
        pool->offered = false;
        if (drive && !drive->claimed) {
            drive->claimed = true;
            drive->previous_worker = 0;
            drive->timer_wake = 0;
            drive->next_worker = 0;
        } else drive = NULL;
        xr_mutex_unlock(&pool->lock);

        XrtTaskDispatch dispatch = {.scheduler=s,.ordinary_worker=drive ? thread : 0};
        XR_CHECK(!xrt_task_dispatch,"a substitute begins with no active dispatch");
        xrt_task_dispatch = &dispatch;
        XrtExecutionFailure failure = {0};
        bool completed = drive ?
            xrt_execution_loan_run(&pool->execution,blocking_drive_loop,blocking_drive_caught,drive,&failure) :
            xrt_execution_loan_run(&pool->execution,blocking_turn,blocking_task_caught,s,&failure);
        XR_CHECK(xrt_task_dispatch == &dispatch && !dispatch.task,
            "a substitute leaves its completed dispatch bound");
        xrt_task_dispatch = NULL;

        xr_mutex_lock(&pool->lock);
        XR_CHECK(pool->owner == thread,"substitute must finish its turn before returning the lease");
        if (!completed && !pool->failed) {
            pool->failure = failure;
            pool->failed = true;
        } else xrt_execution_failure_drop(&failure);
        if (drive && completed && (drive->timer_wake || drive->next_worker)) {
            /* Keep the entry's stack and await pin parked while a peer
             * delivers a channel wake or waits for the timer. */
            drive->claimed = false;
            drive->previous_worker = thread;
            pool->offered = true;
            pool->eligible = drive->timer_wake;
        } else if (drive) {
            blocking_merge_peer_ready(s);
            /* Return to the entry before starting unsolicited work. A raw
             * caller that has already returned can still reclaim its lease. */
            drive->done = true;
            ++pool->paused;
            pool->offered = false;
        } else blocking_offer(pool,s->first ? 0 : BLOCKING_RECHECK_NS);
        pool->owner = 0;
        ++pool->idle;
        if (pool->main_turn_direct && !pool->blocked) xr_cond_signal(&pool->main_driver_ready);
        else blocking_notify_all(pool);
        blocking_host_post(pool);
    }
    xr_mutex_unlock(&pool->lock);
    return NULL;
}

static bool blocking_start_worker(XrtBlockingPool *pool, XrtBillingOwner *billing) {
    void *memory = NULL;
    if (xrt_managed_metadata_allocate(billing,sizeof(XrtBlockingWorker),&memory) != XRT_MANAGED_OK) return false;
    XrtBlockingWorker *worker = memory;
    if (!xr_thread_create(&worker->thread,blocking_worker,pool)) {
        xrt_managed_metadata_free(billing,worker,sizeof(*worker));
        return false;
    }
    /* The new thread cannot consume the offer before this critical section ends. */
    worker->next = pool->workers;
    pool->workers = worker;
    ++pool->worker_count;
    ++pool->idle;
    return true;
}

/* A timer-only idle window has no runnable continuation or returning raw
 * call. An available peer can wait for the same wheel transition without
 * carrying over anyone's C stack. Keep local waiting if no peer is available. */
static uint64_t blocking_timer_handoff(XrtSingleScheduler *s) {
    uint64_t now = xr_time_monotonic_ns();
    uint64_t wake = xrt_single_timer_next_system_wake(s,now);
    if (wake <= now) return 0;
    XrtBlockingPool *pool = s->blocking_pool;
    xr_mutex_lock(&pool->lock);
    XR_CHECK(pool->drive && pool->drive->claimed && pool->owner == xr_thread_current_id() &&
        !pool->blocked && !xrt_task_current(s),"only an idle ordinary drive can pass timer ownership");
    bool ready = pool->idle || blocking_start_worker(pool,s->billing);
    xr_mutex_unlock(&pool->lock);
    return ready ? wake : 0;
}

static bool blocking_has_ready_work(XrtSingleScheduler *s) {
    if (s->first || xrt_single_timer_due(s)) return true;
    XrtScalarPool *scalar = s->scalar_pool;
    if (!scalar || !scalar->outstanding) return false;
    xr_mutex_lock(&scalar->lock);
    bool ready = scalar->done_first || scalar->queued;
    xr_mutex_unlock(&scalar->lock);
    return ready;
}

typedef struct XrtBlockingReportRow {
    const char *operation;
    const XrtSourceLocation *location;
} XrtBlockingReportRow;

static int blocking_call_order(const void *left, const void *right) {
    const XrtBlockingReportRow *a = left, *b = right;
    int name = strcmp(a->operation,b->operation);
    if (name) return name;
    const XrtSourceLocation *x = a->location, *y = b->location;
    if (!x || !y) return (x != NULL) - (y != NULL);
    size_t length = x->path_length < y->path_length ? x->path_length : y->path_length;
    int path = memcmp(x->path,y->path,length);
    if (path) return path;
    if (x->path_length != y->path_length) return x->path_length < y->path_length ? -1 : 1;
    if (x->line != y->line) return x->line < y->line ? -1 : 1;
    return (x->column > y->column) - (x->column < y->column);
}

static void blocking_report_group(const XrtBlockingReportRow *row, size_t count) {
    char number[64];
    int length = snprintf(number,sizeof(number),"  %zu stopped in ",count);
    if (length > 0 && (size_t)length < sizeof(number)) (void)xrt_io_write(2,number,(size_t)length);
    (void)xrt_io_write(2,row->operation,strlen(row->operation));
    const XrtSourceLocation *source = row->location;
    if (source) {
        (void)xrt_io_write(2," at ",4);
        xrt_diagnostic_write_escaped(source->path,source->path_length);
        length = snprintf(number,sizeof(number),":%" PRIu32 ":%" PRIu32,source->line,source->column);
        if (length > 0 && (size_t)length < sizeof(number)) (void)xrt_io_write(2,number,(size_t)length);
    }
    (void)xrt_io_write(2,"\n",1);
}

static void *blocking_reporter(void *context) {
    XrtBlockingPool *pool = context;
    xr_mutex_lock(&pool->lock);
    while (!pool->terminating && !pool->closing) xr_cond_wait(&pool->change,&pool->lock);
    bool terminating = pool->terminating;
    xr_mutex_unlock(&pool->lock);
    if (!terminating) return NULL;

    /* The fatal transition freezes the raw call list. Returning callers keep
     * their tokens and the scheduler remains unowned until the process exits. */
    XrtBlockingReportRow rows[BLOCKING_MAX_LIMIT + 2];
    const XrtSourceMap *map = &pool->execution.map;
    size_t used = 0;
    for (const XrtBlockingCall *call = pool->calls; call; call = call->next) {
        XR_CHECK(used < sizeof(rows)/sizeof(*rows),"capacity accounts for the pinned main and final worker callers");
        rows[used++] = (XrtBlockingReportRow){.operation=call->operation ? call->operation : "host call",
            .location=call->source_id && call->source_id <= map->count ? &map->locations[call->source_id-1] : NULL};
    }
    const XrtSingleScheduler *s = pool->execution.tasks;
    size_t waiting = 0;
    for (size_t i = 0; i < s->capacity; ++i)
        for (const XrtSingleTask *task = s->buckets[i]; task; task = task->hash_next)
            waiting += task->state == TASK_QUEUED || task->state == TASK_WAITING || task->state == TASK_PARKED;
    char message[224];
    int length = snprintf(message,sizeof(message),
        "[Fatal] E%04d: blocking call thread limit exhausted (%zu blocked, %zu tasks waiting, limit %u)\n",
        XR_ERR_CORO_BLOCKING_EXHAUSTED,used,waiting,pool->limit);
    if (length > 0 && (size_t)length < sizeof(message)) (void)xrt_io_write(2,message,(size_t)length);
    qsort(rows,used,sizeof(*rows),blocking_call_order);
    for (size_t first = 0; first < used;) {
        size_t end = first + 1;
        while (end < used && blocking_call_order(rows+first,rows+end) == 0) ++end;
        blocking_report_group(rows+first,end-first);
        first = end;
    }
    xr_proc_self_abort(EXIT_FAILURE);
}

/* A terminal owned process cannot wait for unrelated C calls or for a full
 * inherited stderr pipe. Let the reporter write while the monitor keeps the
 * hard exit deadline. No embedding entry point selects this policy. */
static XR_NORET void blocking_exhausted(XrtBlockingPool *pool, uint64_t started) {
    pool->terminating = true;
    blocking_notify_all(pool);
    while (pool->reporter_started) {
        uint64_t now = xr_time_monotonic_ns();
        if (now < started || now - started >= BLOCKING_REPORT_NS) break;
        (void)xr_cond_wait_for_ns(&pool->change,&pool->lock,BLOCKING_REPORT_NS-(now-started));
    }
    xr_proc_self_abort(EXIT_FAILURE);
}

/* Checked only while no guest owns the scheduler. A clock failure does not
 * turn admission backpressure into a spurious timeout. */
static uint64_t blocking_capacity_wait(XrtBlockingPool *pool) {
    if (!blocking_has_ready_work(pool->execution.tasks)) {
        pool->saturated_since = 0;
        return BLOCKING_RECHECK_NS;
    }
    uint64_t now = xr_time_monotonic_ns();
    if (!now) return BLOCKING_RECHECK_NS;
    if (!pool->saturated_since || now < pool->saturated_since) pool->saturated_since = now;
    uint64_t elapsed = now - pool->saturated_since;
    if (pool->limit == pool->limits.maximum) {
        if (!pool->execution.tasks->exit_on_blocking_exhaustion) return 0;
        if (elapsed >= pool->limits.exhausted_ns) blocking_exhausted(pool,now);
        return pool->limits.exhausted_ns - elapsed;
    }
    if (elapsed < pool->limits.stalled_ns) return pool->limits.stalled_ns - elapsed;
    unsigned room = pool->limits.maximum - pool->limit;
    pool->limit += pool->limits.increment < room ? pool->limits.increment : room;
    pool->saturated_since = 0;
    blocking_notify_all(pool);
    return BLOCKING_RECHECK_NS;
}

/* Spare provisioning belongs to the monitor, never to the thread about to enter a
 * host call. The lease stays unclaimed under the mutex during provisioning,
 * so the execution billing callbacks remain serialized with guest work. */
static void *blocking_monitor(void *context) {
    XrtBlockingPool *pool = context;
    xr_mutex_lock(&pool->lock);
    while (!pool->closing) {
        if (!blocking_can_substitute(pool)) {
            pool->saturated_since = 0;
            xr_cond_wait(&pool->change,&pool->lock);
            continue;
        }
        if (blocking_at_capacity(pool)) {
            uint64_t delay = blocking_capacity_wait(pool);
            if (delay) (void)xr_cond_wait_for_ns(&pool->change,&pool->lock,delay);
            else xr_cond_wait(&pool->change,&pool->lock);
            continue;
        }
        pool->saturated_since = 0;
        /* The resident worker can block while the entry remains parked. */
        bool has_resident_worker = pool->execution.tasks->main_thread || pool->drive;
        unsigned residents = pool->limits.maximum + has_resident_worker;
        if (pool->idle || pool->worker_count >= residents) {
            xr_cond_wait(&pool->change,&pool->lock);
            continue;
        }
        uint64_t delay = blocking_offer_delay(pool);
        XrtSingleScheduler *tasks = pool->execution.tasks;
        if (!delay && !blocking_start_worker(pool,tasks->billing)) {
            bool resume_driver = pool->main_turn_requested &&
                (!pool->blocked || tasks->main_first || xrt_single_timer_due(tasks));
            bool fail_host = pool->host && !pool->blocked;
            if (resume_driver || fail_host) {
                if (resume_driver) pool->main_turn_failed = !pool->blocked;
                else tasks->fault = XRT_MANAGED_OOM;
                pool->offered = false;
                blocking_notify_all(pool);
                blocking_host_post(pool);
                continue;
            }
        }
        if (!pool->idle) (void)xr_cond_wait_for_ns(&pool->change,&pool->lock,
            delay ? delay : BLOCKING_RECHECK_NS);
    }
    xr_mutex_unlock(&pool->lock);
    return NULL;
}

static bool blocking_ensure_monitor(XrtBlockingPool *pool) {
    if (xr_thread_is_valid(pool->monitor)) return true;
    xr_thread_t monitor = {0};
    if (!xr_thread_create(&monitor,blocking_monitor,pool)) return false;
    pool->monitor = monitor;
    if (pool->execution.tasks->exit_on_blocking_exhaustion)
        pool->reporter_started = xr_thread_create(&pool->reporter,blocking_reporter,pool);
    return true;
}

static XrtBlockingPool *blocking_prepare(XrtSingleScheduler *s, bool attaching_host) {
    if ((!attaching_host && !blocking_demand(s)) || prepare(s) != XRT_MANAGED_OK) return NULL;
    void *memory = NULL;
    if (xrt_managed_metadata_allocate(s->billing,sizeof(XrtBlockingPool),&memory) != XRT_MANAGED_OK) return NULL;
    XrtBlockingPool *pool = memory;
    *pool = (XrtBlockingPool){.execution=xrt_execution_loan_capture(),.owner=xr_thread_current_id(),
        .limits=blocking_limits(s->blocking_limits)};
    pool->limit = pool->limits.initial;
    XR_CHECK(pool->execution.tasks == s && pool->owner,"only a bound execution can publish a host call");
    xr_mutex_init(&pool->lock);
    xr_cond_init(&pool->change);
    xr_cond_init(&pool->main_worker_ready);
    xr_cond_init(&pool->main_driver_ready);
    if (!attaching_host && !blocking_ensure_monitor(pool)) {
        xr_cond_destroy(&pool->main_driver_ready);
        xr_cond_destroy(&pool->main_worker_ready);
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
    XrtTaskDispatch *dispatch = xrt_task_dispatch_for(s);
    /* A parked root may return through the host loop after its empty dispatch
     * has ended. Only an executing task or an ordinary worker has local state
     * to hide until this same thread reclaims the lease. */
    call->dispatch = dispatch && (dispatch->task || dispatch->ordinary_worker) ? dispatch : NULL;
    call->root_cancel_mask = s->root_cancel_mask;
    call->driving = s->driving;
    if (call->dispatch) xrt_task_dispatch = NULL;
    s->root_cancel_mask = false;
    blocking_merge_peer_ready(s);
    pool->owner = 0;
    return true;
}

static void blocking_acquire(XrtBlockingCall *call) {
    XrtBlockingPool *pool = call->pool;
    XrtSingleScheduler *s = pool->execution.tasks;
    XR_CHECK(!pool->owner && !xrt_task_current(s),"one operating system thread owns the Xray execution");
    pool->owner = xr_thread_current_id();
    if (call->strand.root) XR_CHECK(xrt_managed_strand_reattach(&call->strand) == XRT_MANAGED_OK,
        "the returning thread restores its own native frame chain");
    if (call->dispatch) {
        XR_CHECK(!xrt_task_dispatch,"a returning host call restores its calling dispatch");
        xrt_task_dispatch = call->dispatch;
        call->dispatch = NULL;
    }
    s->root_cancel_mask = call->root_cancel_mask;
    s->driving = call->driving;
    call->pool = NULL;
}

XR_FUNC void xrt_blocking_enter(void *context) {
    XrtBlockingCall *call = context;
    XrtSingleScheduler *s = xrt_execution_tasks();
    if (!s || s->disposing) return;
    XR_CHECK(call && !call->pool,"the host observer supplies a fresh call token");
    XrtBlockingPool *pool = s->blocking_pool ? s->blocking_pool : blocking_prepare(s,false);
    if (!pool) return;
    xr_mutex_lock(&pool->lock);
    if (!xr_thread_is_valid(pool->monitor) && blocking_demand(s) && !blocking_ensure_monitor(pool)) {
        xr_mutex_unlock(&pool->lock);
        return;
    }
    bool pinned = s->main_thread && pool->owner == s->main_thread;
    if (blocking_release(pool,call)) {
        if (pinned) {
            XR_CHECK(!pool->main_call,"only the attached main thread can publish a pinned call");
            pool->main_call = call;
        }
        ++pool->blocked;
        ++pool->inflight;
        call->next = pool->calls;
        call->link = &pool->calls;
        if (call->next) call->next->link = &call->next;
        pool->calls = call;
        /* Multiple ready records can keep an existing substitute busy while
         * the entry is outside the execution. Let the monitor start the first
         * substitute too, without provisioning extra threads on this route. */
        bool entry_backlog = call->policy == XRT_BLOCKING_HOST &&
            s->requested_workers > 1 && !s->main_thread && (!call->dispatch || !call->dispatch->task) &&
            (pool->idle || !pool->worker_count) && s->first && s->first->next;
        blocking_offer(pool,entry_backlog || call->policy == XRT_BLOCKING_EXTERN_EAGER ? 0 : BLOCKING_DELAY_NS);
        blocking_notify_all(pool);
        blocking_host_post(pool);
    }
    xr_mutex_unlock(&pool->lock);
}

XR_FUNC void xrt_blocking_leave(void *context) {
    XrtBlockingCall *call = context;
    XrtBlockingPool *pool = call->pool;
    if (!pool) return;
    xr_mutex_lock(&pool->lock);
    while (pool->terminating) xr_cond_wait(&pool->change,&pool->lock);
    XR_CHECK(call->link && *call->link == call && pool->inflight,"only a published raw call may return");
    *call->link = call->next;
    if (call->next) call->next->link = call->link;
    call->next = NULL;
    call->link = NULL;
    if (pool->main_call == call) pool->main_call = NULL;
    --pool->inflight;
    /* The kernel returned even if the thread still has to wait for the lease. */
    pool->saturated_since = 0;
    ++pool->returning;
    blocking_notify_all(pool);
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
        blocking_notify_all(pool);
        if (!returning_only) (void)xr_cond_wait_for_ns(&pool->change,&pool->lock,BLOCKING_RECHECK_NS);
        while (pool->owner || pool->returning) xr_cond_wait(&pool->change,&pool->lock);
        --pool->paused;
        blocking_acquire(&call);
    }
    xr_mutex_unlock(&pool->lock);
    if (!pool->closing) xrt_blocking_rethrow();
    return published;
}

/* The parked entry keeps the await target pinned across the loan. Run the
 * entire drive under an ordinary worker binding, including timer and channel
 * resumes. Raw host calls can still lend this lease to a substitute. */
static XrtManagedStatus blocking_drive_worker(XrtSingleScheduler *s, XrtSingleTask *until, bool root) {
    XrtBlockingPool *pool = s->blocking_pool ? s->blocking_pool : blocking_prepare(s,false);
    if (!pool) return XRT_MANAGED_OOM;
    xrt_blocking_rethrow();
    XrtWorkerDrive drive = {.scheduler=s,.until=until,.root=root};
    XrtBlockingCall entry = {0};
    xr_mutex_lock(&pool->lock);
    XR_CHECK(!pool->drive && !pool->blocked && !s->main_thread,
        "only the unpinned entry can publish an ordinary drive");
    if (!pool->idle && !blocking_start_worker(pool,s->billing)) {
        xr_mutex_unlock(&pool->lock);
        return XRT_MANAGED_OOM;
    }
    if (!blocking_release(pool,&entry)) {
        xr_mutex_unlock(&pool->lock);
        return XRT_MANAGED_ARGUMENT;
    }
    pool->drive = &drive;
    blocking_offer(pool,0);
    blocking_notify_all(pool);
    while (!drive.done || pool->owner || pool->returning) xr_cond_wait(&pool->change,&pool->lock);
    --pool->paused;
    pool->drive = NULL;
    pool->offered = false;
    blocking_acquire(&entry);
    xr_mutex_unlock(&pool->lock);
    xrt_blocking_rethrow();
    return drive.status;
}

/* The attached driver retains its caller frames while an ordinary worker
 * takes a dispatch turn. A blocked worker can give the lease back before its
 * host call returns. Only the driver claims the main-domain ready queue. */
static XrtManagedStatus blocking_background_turn(XrtSingleScheduler *s) {
    XrtBlockingPool *pool = s->blocking_pool ? s->blocking_pool : blocking_prepare(s,false);
    if (!pool) return XRT_MANAGED_OOM;
    XrtBlockingCall driver = {0};
    xr_mutex_lock(&pool->lock);
    if (!blocking_ensure_monitor(pool)) {
        xr_mutex_unlock(&pool->lock);
        return XRT_MANAGED_OOM;
    }
    XR_CHECK(!pool->main_turn_requested && !xrt_task_current(s),"the root requests one dispatch turn at a time");
    if (!blocking_release(pool,&driver)) {
        xr_mutex_unlock(&pool->lock);
        return XRT_MANAGED_ARGUMENT;
    }
    pool->main_turn_requested = true;
    blocking_offer(pool,0);
    pool->main_turn_direct = pool->main_worker_waiters && !pool->blocked && !pool->host;
    xr_cond_t *done = pool->main_turn_direct ? &pool->main_driver_ready : &pool->change;
    if (pool->main_turn_direct) xr_cond_signal(&pool->main_worker_ready);
    else blocking_notify_all(pool);
    while (pool->owner || pool->returning || (pool->offered && !pool->main_turn_started)) {
        /* Backpressure on ordinary workers cannot keep the attached thread
         * from running main work, including a timer that can unblock them. */
        if (!pool->owner && !pool->returning && blocking_at_capacity(pool)) {
            if (s->main_first || xrt_single_timer_due(s)) break;
            if (xrt_single_timer_pending(s)) {
                (void)xr_cond_wait_for_ns(done,&pool->lock,BLOCKING_RECHECK_NS);
                continue;
            }
        }
        xr_cond_wait(done,&pool->lock);
    }
    bool failed = pool->main_turn_failed;
    pool->main_turn_requested = pool->main_turn_started = pool->main_turn_failed = false;
    pool->main_turn_direct = false;
    pool->offered = false;
    blocking_acquire(&driver);
    xr_mutex_unlock(&pool->lock);
    xrt_blocking_rethrow();
    return failed ? XRT_MANAGED_OOM : XRT_MANAGED_OK;
}

static void blocking_dispose(XrtSingleScheduler *s) {
    XrtBlockingPool *pool = s->blocking_pool;
    if (!pool) return;
    XR_CHECK(!pool->host, "the foreign host loop uninstalls before execution retirement");
    xr_mutex_lock(&pool->lock);
    pool->closing = true;
    blocking_notify_all(pool);
    xr_mutex_unlock(&pool->lock);
    if (xr_thread_is_valid(pool->monitor))
        XR_CHECK(xr_thread_join(pool->monitor,NULL) == 0,"retire the blocking monitor before its execution");
    if (pool->reporter_started)
        XR_CHECK(xr_thread_join(pool->reporter,NULL) == 0,"retire the unused blocking reporter before its execution");
    while (blocking_pending(s)) XR_CHECK(blocking_pause(s,false),"retirement waits for every host call to return");
    while (pool->workers) {
        XrtBlockingWorker *worker = pool->workers;
        XR_CHECK(xr_thread_join(worker->thread,NULL) == 0,"retire every sleeping substitute before its execution");
        pool->workers = worker->next;
        xrt_managed_metadata_free(s->billing,worker,sizeof(*worker));
    }
    xrt_execution_failure_drop(&pool->failure);
    xr_cond_destroy(&pool->main_driver_ready);
    xr_cond_destroy(&pool->main_worker_ready);
    xr_cond_destroy(&pool->change);
    xr_mutex_destroy(&pool->lock);
    xrt_managed_metadata_free(s->billing,pool,sizeof(*pool));
    s->blocking_pool = NULL;
}
