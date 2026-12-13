/* Nested ordinary calls save scalar exit values only when the callee parks. */
typedef struct CallerFrame {
    XrtTaskCaller header;
    unsigned *resumes, *released;
    int64_t ordinal;
} CallerFrame;
static void drop_caller(void *memory) {
    CallerFrame *frame = memory;
    ++*frame->released;
    xrt_native_task_frame_free(memory);
}
static XrtTaskStep return_through_caller(void *memory, XrtTaskResult result) {
    CallerFrame *frame = memory;
    CHECK((*frame->resumes)++ == (unsigned)frame->ordinal);
    if (result.kind == XRT_TASK_VALUE) ++result.value;
    return (XrtTaskStep){.result=result};
}
static XrtTaskStep save_call(XrtTaskStep step, XrtTaskResume resume,
    int64_t ordinal, unsigned *resumes, unsigned *released) {
    void *saved = NULL;
    step = xrt_native_task_spill_caller(step, sizeof(CallerFrame), resume, drop_caller, &saved, 1);
    CHECK(saved && !step.failed && step.wait_for);
    CallerFrame *frame = saved;
    frame->resumes = resumes;
    frame->released = released;
    frame->ordinal = ordinal;
    return step;
}
static XrtTaskStep wait_leaf(XrtNativeTaskWorker worker) {
    void *storage = NULL;
    CHECK(xrt_native_task_frame_allocate_checked(sizeof(Frame), &storage) == XRT_MANAGED_OK);
    Frame *frame = storage;
    frame->child = xrt_native_task_spawn_status(worker, NULL, 0, 1,NULL,0);
    return (XrtTaskStep){.wait_for=frame->child, .frame=frame, .drop_frame=release_frame, .resume=resumed};
}
static XrtTaskResult leaf_value(const int64_t *args, uint32_t count) {
    CHECK(!count);
    (void)args;
    return (XrtTaskResult){.value=17};
}
static XrtTaskStep enter_inner_call(void *memory, XrtTaskResult input) {
    CallerFrame *frame = memory;
    CHECK(input.kind == XRT_TASK_VALUE && input.value == 18 && (*frame->resumes)++ == 0);
    return save_call(wait_leaf(leaf_value), return_through_caller, 1, frame->resumes, frame->released);
}
static XrtTaskStep throw_on_resume(void *memory, XrtTaskResult input) {
    CallerFrame *frame = memory;
    CHECK(input.kind == XRT_TASK_VALUE && (*frame->resumes)++ == 0);
    (void)xrt_fail_typed(xrt_exec_current(), 420, 1);
    return (XrtTaskStep){.failed=true};
}
typedef struct NestedCalls {
    unsigned resumes, released;
    bool throws;
} NestedCalls;
static XrtTaskStep nested_start(void *context, uint32_t worker, const int64_t *args, uint32_t count) {
    (void)worker;
    (void)args;
    CHECK(!count);
    NestedCalls *calls = context;
    XrtTaskStep next = save_call(wait_leaf(leaf_value), calls->throws ? throw_on_resume : enter_inner_call,
        0, &calls->resumes, &calls->released);
    return save_call(next, return_through_caller, calls->throws ? 1 : 2, &calls->resumes, &calls->released);
}
typedef struct SpillFailure {
    XrtTaskStep step;
} SpillFailure;
static void exhaust_spill(void *context) {
    SpillFailure *failed = context;
    void *saved = NULL;
    XrtTaskStep step = xrt_native_task_spill_caller(failed->step, SIZE_MAX, return_through_caller,
        drop_caller, &saved, 1);
    CHECK(step.failed && !step.wait_for && !step.frame && !saved);
    CHECK(xrt_exec_current()->status != XRT_STATUS_OK);
}
static XrtTaskStep handle_cancelled(void *memory, XrtTaskResult input) {
    CallerFrame *frame = memory;
    CHECK(input.kind == XRT_TASK_CANCELLED && input.source_id == 1);
    ++*frame->resumes;
    return (XrtTaskStep){.result={.value=92}};
}
static void direct_calls(void *context) {
    (void)context;
    unsigned resumes = 0, released = 0;
    const unsigned depth = 12000;
    XrtTaskStep step = wait_leaf(leaf_value);
    for (unsigned i = 0; i < depth; ++i)
        step = save_call(step, return_through_caller, i, &resumes, &released);
    XrtScheduler *s = xrt_execution_tasks();
    CHECK(xrt_sched_live(s) == 1 && !resumes && !released);
    CHECK(xrt_native_task_drive_step(step, 1).value == 18 + (int64_t)depth);
    CHECK(resumes == depth && released == depth && xrt_sched_suspensions(s) == 1 && !xrt_sched_frames_held(s) && !xrt_sched_live(s));
    for (unsigned pass = 0; pass < 2; ++pass) {
        NestedCalls calls = {.throws=pass != 0};
        XrtTaskHandle task = 0;
        CHECK(xrt_sched_spawn(s, nested_start, &calls, 0, NULL, 0, &task) == XRT_MANAGED_OK);
        XrtTaskResult result = {0};
        CHECK(xrt_sched_await(s, task, &result) == XRT_MANAGED_OK);
        if (calls.throws) {
            CHECK(result.kind == XRT_TASK_PANIC && result.value == 420 && result.source_id == 1);
            CHECK(result.failure && result.failure->kind == XRT_FAILURE_TYPED_PANIC);
            CHECK(calls.resumes == 2 && calls.released == 2);
        } else {
            CHECK(result.kind == XRT_TASK_VALUE && result.value == 20);
            CHECK(calls.resumes == 3 && calls.released == 3);
        }
        xrt_native_task_release(task, 1);
        CHECK(!xrt_sched_frames_held(s) && !xrt_sched_live(s));
    }
    resumes = released = 0;
    step = save_call(wait_leaf(cancelled), handle_cancelled, 0, &resumes, &released);
    CHECK(xrt_native_task_drive_step(step, 1).value == 92);
    CHECK(resumes == 1 && released == 1 && !xrt_sched_frames_held(s) && !xrt_sched_live(s));
    for (unsigned pass = 0; pass < 2; ++pass) {
        resumes = released = 0;
        step = wait_leaf(leaf_value);
        if (pass) step = save_call(step, return_through_caller, 0, &resumes, &released);
        SpillFailure denied = {.step=step};
        XrtExecutionFailure failure = {0};
        CHECK(!xrt_execution_task_guard(exhaust_spill, &denied, &failure));
        CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.source_id == 1);
        xrt_execution_failure_drop(&failure);
        CHECK(!resumes && released == pass && !xrt_sched_frames_held(s));
    }
    /* If control never returns to these activations, dispose every captured
     * owner once, without executing the normal post-call continuation. */
    resumes = released = 0;
    step = wait_leaf(leaf_value);
    for (unsigned i = 0; i < 20; ++i)
        step = save_call(step, return_through_caller, i, &resumes, &released);
    step.drop_frame(step.frame);
    CHECK(!resumes && released == 20 && !xrt_sched_frames_held(s));
}

typedef struct ReservedCallProbe {
    enum { CALL_READY, CALL_PANIC, CALL_PARK, CALL_NESTED, CALL_CANCEL } mode;
    size_t frame_size;
    unsigned starts, resumes, released;
    void *saved;
    XrtTaskStep step;
} ReservedCallProbe;

static XrtTaskStep reserved_call_start(void *context) {
    ReservedCallProbe *probe = context;
    XrtScheduler *s = xrt_execution_tasks();
    CHECK(xrt_sched_frames_held(s) && !probe->saved);
    ++probe->starts;
    if (probe->mode == CALL_READY) return (XrtTaskStep){.result={.value=11}};
    if (probe->mode == CALL_PANIC) {
        (void)xrt_fail_typed(xrt_exec_current(), 421, 1);
        return (XrtTaskStep){.failed=true};
    }
    XrtTaskStep next = wait_leaf(probe->mode == CALL_CANCEL ? cancelled : leaf_value);
    if (probe->mode == CALL_NESTED)
        next = save_call(next, return_through_caller, 0, &probe->resumes, &probe->released);
    /* A late allocation, including allocation from a processor cache, is
     * refused. The first step has already handed off its actual wait. */
    xrt_billing_owner_fail_after(s->billing, 0);
    return next;
}

static void reserved_call(void *context) {
    ReservedCallProbe *probe = context;
    XrtTaskResume resume = probe->mode == CALL_CANCEL ? handle_cancelled : return_through_caller;
    probe->step = xrt_native_task_start_caller(reserved_call_start, probe, probe->frame_size,
        resume, drop_caller, &probe->saved, 1);
    if (!probe->saved) return;
    CallerFrame *frame = probe->saved;
    frame->resumes = &probe->resumes;
    frame->released = &probe->released;
    frame->ordinal = probe->mode == CALL_NESTED ? 1 : 0;
}

static void reserve_before_first_call(void *context) {
    (void)context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    XrtExecutionFailure failure = {0};
    ReservedCallProbe probe = {.frame_size=SIZE_MAX};
    CHECK(!xrt_execution_task_guard(reserved_call, &probe, &failure));
    CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_OVERFLOW &&
        failure.detail.value.source_id == 1);
    CHECK(probe.step.failed && !probe.step.wait_for && !probe.step.frame);
    CHECK(!probe.starts && !probe.saved && !xrt_sched_frames_held(s));
    xrt_execution_failure_drop(&failure);

    probe.frame_size = 65536;
    xrt_billing_owner_fail_after(s->billing, 1);
    CHECK(!xrt_execution_task_guard(reserved_call, &probe, &failure));
    xrt_billing_owner_fail_after(s->billing, SIZE_MAX);
    CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_OOM &&
        failure.detail.value.source_id == 1);
    CHECK(probe.step.failed && !probe.step.wait_for && !probe.step.frame);
    CHECK(!probe.starts && !probe.saved && !xrt_sched_frames_held(s));
    xrt_execution_failure_drop(&failure);

    probe.mode = CALL_PANIC;
    CHECK(!xrt_execution_task_guard(reserved_call, &probe, &failure));
    CHECK(failure.kind == XRT_FAILURE_TYPED_PANIC && failure.detail.panic.code == 421 &&
        failure.detail.panic.source_id == 1);
    CHECK(probe.starts == 1 && !probe.saved && !xrt_sched_frames_held(s));
    xrt_execution_failure_drop(&failure);

    probe.mode = CALL_READY;
    CHECK(xrt_execution_task_guard(reserved_call, &probe, &failure));
    CHECK(probe.starts == 2 && !probe.saved && !probe.step.wait_for && probe.step.result.value == 11 &&
        !xrt_sched_frames_held(s));

    const int64_t values[] = {19, 20, 92};
    for (unsigned i = 0; i < sizeof(values) / sizeof(*values); ++i) {
        static const unsigned modes[] = {CALL_PARK, CALL_NESTED, CALL_CANCEL};
        probe = (ReservedCallProbe){.mode=modes[i], .frame_size=65536};
        CHECK(xrt_execution_task_guard(reserved_call, &probe, &failure));
        xrt_billing_owner_fail_after(s->billing, SIZE_MAX);
        CHECK(probe.starts == 1 && probe.saved && probe.step.wait_for && !probe.resumes && !probe.released);
        CHECK(xrt_native_task_drive_step(probe.step, 1).value == values[i]);
        unsigned callers = i == 1 ? 2u : 1u;
        CHECK(probe.resumes == callers && probe.released == callers && !xrt_sched_frames_held(s) &&
            !xrt_sched_live(s));
    }
}

typedef struct StagedCall {
    unsigned resumes, releases, leaf_releases;
    bool refuse, panic;
    XrtTaskStep ready;
} StagedCall;

typedef struct StagedTimer {
    XrtSleepWait wait;
    unsigned *releases;
} StagedTimer;

static void staged_timer_drop(void *context) {
    StagedTimer *timer = context;
    xrt_native_sleep_drop(&timer->wait);
    ++*timer->releases;
    xrt_native_task_frame_free(timer);
}

static XrtTaskStep staged_timer_finish(void *context, XrtTaskResult dependency) {
    StagedTimer *timer = context;
    CHECK(dependency.kind == XRT_TASK_VALUE);
    xrt_native_sleep_finish(&timer->wait, 1);
    return (XrtTaskStep){.result.value=81};
}

static XrtTaskStep staged_timer_start(void *context) {
    StagedCall *probe = context;
    void *storage = NULL;
    CHECK(xrt_native_task_frame_allocate_checked(sizeof(StagedTimer), &storage) == XRT_MANAGED_OK);
    StagedTimer *timer = storage;
    timer->releases = &probe->leaf_releases;
    xrt_native_sleep_begin(probe->panic || probe->refuse ? 3600000 : 1, &timer->wait, 1);
    CHECK(timer->wait.ready);
    return (XrtTaskStep){.wait_for=timer->wait.ready, .resume=staged_timer_finish,
        .frame=timer, .drop_frame=staged_timer_drop};
}

static void stage_pending_call(void *context) {
    StagedCall *probe = context;
    void *saved = NULL;
    XrtTaskStep step = xrt_native_task_start_caller(staged_timer_start, probe, sizeof(CallerFrame),
        return_through_caller, drop_caller, &saved, 1);
    CHECK(saved && step.wait_for);
    CallerFrame *frame = saved;
    frame->resumes = &probe->resumes;
    frame->released = &probe->releases;
    if (probe->panic) {
        step.drop_frame(step.frame);
        (void)xrt_fail_typed(xrt_exec_current(), 422, 1);
        return;
    }
    if (probe->refuse) {
        XrtScheduler *scheduler = xrt_execution_tasks();
        xrt_billing_owner_fail_after(scheduler->billing, 0);
        void *storage = NULL;
        XrtManagedStatus status = xrt_native_task_frame_allocate_checked(sizeof(CallerFrame), &storage);
        CHECK(status == XRT_MANAGED_OOM && !storage);
        step.drop_frame(step.frame);
        CHECK(xrt_fail_managed(xrt_exec_current(), status, 1) == XRT_STATUS_FATAL);
        return;
    }
    probe->ready = step;
}

static void rollback_unpublished_call(void *unused) {
    (void)unused;
    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = 1;
    for (unsigned i = 0; i < 2; ++i) {
        XrtExecutionFailure failure = {0};
        StagedCall probe = {.panic=i == 0, .refuse=i == 1};
        CHECK(!xrt_execution_task_guard(stage_pending_call, &probe, &failure));
        xrt_billing_owner_fail_after(scheduler->billing, SIZE_MAX);
        if (probe.panic)
            CHECK(failure.kind == XRT_FAILURE_TYPED_PANIC && failure.detail.panic.code == 422 &&
                failure.detail.panic.source_id == 1);
        else
            CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_OOM &&
                failure.detail.value.source_id == 1);
        xrt_execution_failure_drop(&failure);
        CHECK(!probe.ready.wait_for && !probe.resumes && probe.releases == 1 && probe.leaf_releases == 1);
        CHECK(!xrt_sched_frames_held(scheduler) && !xrt_sched_live(scheduler));
    }
    StagedCall probe = {0};
    stage_pending_call(&probe);
    CHECK(probe.ready.wait_for && !probe.releases && !probe.leaf_releases);
    CHECK(xrt_native_task_drive_step(probe.ready, 1).value == 82);
    CHECK(probe.resumes == 1 && probe.releases == 1 && probe.leaf_releases == 1);
    CHECK(!xrt_sched_frames_held(scheduler) && !xrt_sched_live(scheduler));
}

/* A private registration and a cancellation that claims it after its event
 * completed it but before that event's wakeup arrived. The revocation reports
 * that it ended nothing, so the task waits for the event's wakeup and resumes
 * with its outcome, and the request stays pending; a revocation that does end
 * the registration resumes the task to its cancellation. */
typedef struct ParkProbe {
    XrtTaskHandle task, controller;
    XrtTaskPark park;
    bool completed;
    unsigned revokes;
    XrtTaskResult seen;
} ParkProbe;
static bool park_probe_revoke(void *context) {
    ParkProbe *probe = context;
    ++probe->revokes;
    if (probe->completed) return false;
    xrt_sched_unpark(xrt_execution_tasks(), probe->park);
    return true;
}
static XrtTaskStep park_probe_resume(void *frame, XrtTaskResult input) {
    ParkProbe *probe = frame;
    probe->seen = input;
    return (XrtTaskStep){.result={.value=input.kind == XRT_TASK_CANCELLED ? -1 : 7}};
}
static void park_probe_drop(void *frame) {
    (void)frame;
}
static XrtTaskStep park_probe_control(void *context, uint32_t worker, const int64_t *args, uint32_t count) {
    (void)worker; (void)args; (void)count;
    ParkProbe *probe = context;
    XrtScheduler *s = xrt_execution_tasks();
    XrtTask *parked = probe->task;
    /* With one worker the parker has ended its step; with more, it soon will. */
    while (xrt_park_phase(atomic_load_explicit(&parked->park, memory_order_acquire)) != XRT_PARK_PARKED) {}
    CHECK(xrt_sched_cancel(s, probe->task, 1) == XRT_MANAGED_OK && probe->revokes == 1);
    if (probe->completed) {
        CHECK(xrt_park_phase(atomic_load_explicit(&parked->park, memory_order_acquire)) == XRT_PARK_PARKED);
        CHECK(atomic_load_explicit(&parked->state, memory_order_relaxed) == TASK_PARKED && !parked->cancel_resume);
        xrt_sched_unpark(s, probe->park);
    }
    /* A repeated wakeup of the same registration changes nothing. */
    xrt_sched_unpark(s, probe->park);
    return (XrtTaskStep){.result={.value=0}};
}
static XrtTaskStep park_probe_start(void *context, uint32_t worker, const int64_t *args, uint32_t count) {
    (void)worker; (void)args; (void)count;
    ParkProbe *probe = context;
    XrtScheduler *s = xrt_execution_tasks();
    CHECK(xrt_sched_spawn(s, park_probe_control, probe, 0, NULL, 0, &probe->controller) == XRT_MANAGED_OK);
    CHECK(xrt_sched_park(s, park_probe_revoke, probe, &probe->park) == XRT_MANAGED_OK);
    return (XrtTaskStep){.wait_for=XRT_TASK_PARKED, .resume=park_probe_resume, .frame=probe,
        .drop_frame=park_probe_drop};
}
static void park_cancel_after_completion(void *context) {
    (void)context;
    XrtScheduler *s = xrt_execution_tasks();
    for (unsigned pass = 0; pass < 2; ++pass) {
        ParkProbe probe = {.completed=pass == 0};
        CHECK(xrt_sched_spawn(s, park_probe_start, &probe, 0, NULL, 0, &probe.task) == XRT_MANAGED_OK);
        XrtTaskResult result = {0};
        CHECK(xrt_sched_await(s, probe.task, &result) == XRT_MANAGED_OK);
        CHECK(result.kind == XRT_TASK_VALUE && probe.revokes == 1);
        if (probe.completed) CHECK(probe.seen.kind == XRT_TASK_VALUE && result.value == 7);
        else CHECK(probe.seen.kind == XRT_TASK_CANCELLED && result.value == -1);
        CHECK(xrt_sched_await(s, probe.controller, &result) == XRT_MANAGED_OK && result.kind == XRT_TASK_VALUE);
        xrt_native_task_release(probe.controller, 1);
        xrt_native_task_release(probe.task, 1);
    }
    CHECK(!xrt_sched_live(s) && !xrt_sched_frames_held(s));
}

/* A task parked on a dependency races its cancellation against the
 * dependency's completion. A cancellation that comes first takes the task
 * out of the waiter list and tells the promise its waiter left; one that
 * comes after the completion leaves the result to the task. A cancellation
 * requested before the wait revokes it as soon as the step ends. */
typedef enum { DEPENDENCY_COMPLETED, DEPENDENCY_CANCELLED, DEPENDENCY_CANCELLED_FIRST } DependencyRace;
typedef struct DependencyProbe {
    DependencyRace race;
    XrtTaskHandle promise, task, controller;
    XrtTask *waiting;
    unsigned revokes;
    XrtTaskResult seen;
} DependencyProbe;
static void dependency_probe_revoke(void *context) {
    ++((DependencyProbe *)context)->revokes;
}
static XrtTaskStep dependency_probe_resume(void *frame, XrtTaskResult input) {
    DependencyProbe *probe = frame;
    probe->seen = input;
    return (XrtTaskStep){.result={.value=input.kind == XRT_TASK_CANCELLED ? -1 : input.value}};
}
/* A record's join list lives in its cold block, which its first joiner makes. */
static bool dependency_probe_waiters(XrtTask *t, const XrtTask *first, const XrtTask *last) {
    XrtTaskCold *cold = atomic_load_explicit(&t->cold, memory_order_acquire);
    return cold ? cold->waiting_first == first && cold->waiting_last == last : !first && !last;
}
static XrtTaskStep dependency_probe_control(void *context, uint32_t worker, const int64_t *args, uint32_t count) {
    (void)worker; (void)args; (void)count;
    DependencyProbe *probe = context;
    XrtScheduler *s = xrt_execution_tasks();
    XrtTask *waiting = probe->waiting, *promise = probe->promise;
    while (xrt_park_phase(atomic_load_explicit(&waiting->park, memory_order_acquire)) != XRT_PARK_PARKED) {}
    CHECK(dependency_probe_waiters(promise, waiting, waiting));
    CHECK(atomic_load_explicit(&waiting->state, memory_order_relaxed) == TASK_PARKED);
    if (probe->race == DEPENDENCY_COMPLETED) {
        CHECK(xrt_sched_resolve(s, probe->promise, (XrtTaskResult){.value=30}) == XRT_MANAGED_OK);
        CHECK(dependency_probe_waiters(promise, NULL, NULL));
    }
    CHECK(xrt_sched_cancel(s, waiting, 1) == XRT_MANAGED_OK);
    CHECK(dependency_probe_waiters(promise, NULL, NULL));
    CHECK(probe->revokes == (probe->race == DEPENDENCY_CANCELLED ? 1u : 0u));
    return (XrtTaskStep){.result={.value=0}};
}
static XrtTaskStep dependency_probe_start(void *context, uint32_t worker, const int64_t *args, uint32_t count) {
    (void)worker; (void)args; (void)count;
    DependencyProbe *probe = context;
    XrtScheduler *s = xrt_execution_tasks();
    probe->waiting = (XrtTask *)xrt_task_current(s);
    if (probe->race == DEPENDENCY_CANCELLED_FIRST)
        CHECK(xrt_sched_cancel(s, probe->waiting, 1) == XRT_MANAGED_OK);
    else
        CHECK(xrt_sched_spawn(s, dependency_probe_control, probe, 0, NULL, 0, &probe->controller) == XRT_MANAGED_OK);
    return (XrtTaskStep){.wait_for=probe->promise, .resume=dependency_probe_resume, .frame=probe,
        .drop_frame=park_probe_drop};
}
static void dependency_cancel_races(void *context) {
    (void)context;
    XrtScheduler *s = xrt_execution_tasks();
    for (unsigned race = DEPENDENCY_COMPLETED; race <= DEPENDENCY_CANCELLED_FIRST; ++race) {
        DependencyProbe probe = {.race=(DependencyRace)race};
        CHECK(xrt_sched_promise(s, &probe.promise) == XRT_MANAGED_OK);
        xrt_sched_on_wait_cancel(s, probe.promise, dependency_probe_revoke, &probe);
        CHECK(xrt_sched_spawn(s, dependency_probe_start, &probe, 0, NULL, 0, &probe.task) == XRT_MANAGED_OK);
        XrtTaskResult result = {0};
        CHECK(xrt_sched_await(s, probe.task, &result) == XRT_MANAGED_OK && result.kind == XRT_TASK_VALUE);
        if (probe.race == DEPENDENCY_COMPLETED)
            CHECK(probe.seen.kind == XRT_TASK_VALUE && result.value == 30 && !probe.revokes);
        else CHECK(probe.seen.kind == XRT_TASK_CANCELLED && result.value == -1 && probe.revokes == 1);
        if (probe.controller) {
            CHECK(xrt_sched_await(s, probe.controller, &result) == XRT_MANAGED_OK && result.kind == XRT_TASK_VALUE);
            xrt_native_task_release(probe.controller, 1);
        }
        xrt_native_task_release(probe.task, 1);
        xrt_native_task_release(probe.promise, 1);
    }
    CHECK(!xrt_sched_live(s) && !xrt_sched_frames_held(s));
}
