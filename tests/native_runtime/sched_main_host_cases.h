/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * sched_main_host_cases.h - A loop drives actual main-domain continuations
 */

enum { MAIN_HOST_WAITERS = 1000 };

typedef struct MainHostProbe {
    xr_mutex_t lock;
    xr_cond_t change;
    uint64_t owner;
    XrtTaskHandle promise, ordinary;
    XrtSleepWait timer;
    XrtManagedHeader *result, *witness;
    unsigned tasks, posts, quits, started, resumed;
    bool hold_post, release_post, start_uninstall, uninstalled, host_returned;
    bool drained, hold_worker, worker_waiting, release_worker;
} MainHostProbe;

static void host_probe_wait(MainHostProbe *probe, uint64_t start) {
    uint64_t now = xr_time_monotonic_ns();
    CHECK(start && now >= start && now - start < blocking_probe_deadline_ns);
    (void)xr_cond_wait_for_ns(&probe->change,&probe->lock,blocking_probe_deadline_ns-(now-start));
}

static void main_host_probe_post(void *context) {
    MainHostProbe *probe = context;
    uint64_t start = xr_time_monotonic_ns();
    bool worker = xr_thread_current_id() != probe->owner;
    xr_mutex_lock(&probe->lock);
    ++probe->posts;
    xr_cond_broadcast(&probe->change);
    while (worker && probe->hold_post && !probe->release_post) host_probe_wait(probe,start);
    xr_mutex_unlock(&probe->lock);
}

static void main_host_probe_quit(void *context) {
    MainHostProbe *probe = context;
    CHECK(xr_thread_current_id() == probe->owner);
    ++probe->quits;
}

static void main_host_probe_install(MainHostProbe *probe) {
    XrtHostLoop host = {.post=main_host_probe_post,.quit=main_host_probe_quit,.ctx=probe};
    CHECK(xrt_main_install(&host) == XRT_STATUS_OK);
}

static void main_host_probe_init(MainHostProbe *probe) {
    probe->owner = xr_thread_current_id();
    xr_mutex_init(&probe->lock);
    xr_cond_init(&probe->change);
}

static void main_host_probe_destroy(MainHostProbe *probe) {
    xr_cond_destroy(&probe->change);
    xr_mutex_destroy(&probe->lock);
}

static XrtTaskStep main_host_install_resume(void *context, XrtTaskResult ready) {
    XrtScheduler *s = xrt_execution_tasks();
    CHECK(xrt_task_dispatch_for(s) && !xrt_task_current(s));
    main_host_probe_install(context);
    return (XrtTaskStep){.result=ready};
}

static void main_host_install_from_root_step(void *context) {
    (void)context;
    MainHostProbe probe = {0};
    main_host_probe_init(&probe);
    XrtScheduler *s = xrt_execution_tasks();
    CHECK(xrt_sched_promise(s,&probe.promise) == XRT_MANAGED_OK);
    CHECK(xrt_sched_resolve(s,probe.promise,(XrtTaskResult){.value=11}) == XRT_MANAGED_OK);
    XrtTaskStep root = {.wait_for=probe.promise,.resume=main_host_install_resume,
        .frame=&probe,.drop_frame=keep_main_probe};
    CHECK(xrt_native_task_drive_step(root,1).value == 11);
    CHECK(!xrt_task_dispatch && !xrt_main_drain(0));
    CHECK(xrt_main_uninstall() == XRT_STATUS_OK);
    CHECK(!xrt_task_dispatch);
    CHECK(xrt_native_task_await(probe.promise,1).value == 11);
    xrt_native_task_release(probe.promise,1);
    main_host_probe_destroy(&probe);
}

static void main_host_probe_posts(MainHostProbe *probe, unsigned count) {
    uint64_t start = xr_time_monotonic_ns();
    xr_mutex_lock(&probe->lock);
    while (probe->posts < count) host_probe_wait(probe,start);
    CHECK(probe->posts == count);
    xr_mutex_unlock(&probe->lock);
}

static void main_host_foreign_task_release(void *context) {
    (void)context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    TaskForeignRelease release = {0};
    CHECK(xrt_sched_promise(s, &release.task) == XRT_MANAGED_OK);
    CHECK(xrt_sched_handles_lease(s, &release.lease) == XRT_MANAGED_OK);

    MainHostProbe probe = {0};
    main_host_probe_init(&probe);
    main_host_probe_install(&probe);
    CHECK(!xrt_main_drain(0));
    xr_thread_t thread = {0};
    CHECK(xr_thread_create(&thread, task_array_release_foreign, &release));
    main_host_probe_posts(&probe, 1);
    CHECK(xr_thread_join(thread, NULL) == 0);
    CHECK(xrt_sched_live(s) == 1);

    CHECK(!xrt_main_drain(0));
    CHECK(!xrt_sched_live(s) && !probe.quits && probe.posts == 1);
    CHECK(xrt_main_uninstall() == XRT_STATUS_OK);
    main_host_probe_destroy(&probe);
}

static XrtTaskStep main_host_probe_worker(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    MainHostProbe *probe = context;
    CHECK(!count && xr_thread_current_id() != probe->owner && !xrt_native_task_is_main());
    CHECK(!xrt_main_drain(UINT64_MAX));
    uint64_t start = xr_time_monotonic_ns();
    xr_mutex_lock(&probe->lock);
    /* This task runs beside the main domain. The drain that started it ends
     * first, so the tasks it wakes need a post of their own. */
    while (!probe->drained) host_probe_wait(probe,start);
    if (probe->hold_worker) {
        probe->worker_waiting = true;
        xr_cond_broadcast(&probe->change);
        while (!probe->release_worker) host_probe_wait(probe,start);
    }
    xr_mutex_unlock(&probe->lock);
    CHECK(xrt_sched_resolve(xrt_execution_tasks(),probe->promise,(XrtTaskResult){.value=41}) == XRT_MANAGED_OK);
    return (XrtTaskStep){.result.value=1};
}

static XrtTaskStep main_host_probe_resume(void *context, XrtTaskResult result) {
    MainHostProbe *probe = context;
    CHECK(xr_thread_current_id() == probe->owner && xrt_native_task_is_main());
    CHECK(result.kind == XRT_TASK_VALUE && result.value == 41);
    if (++probe->resumed == 1) xr_thread_sleep_ms(3);
    return (XrtTaskStep){.result.value=42};
}

static XrtTaskStep main_host_probe_start(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    MainHostProbe *probe = context;
    CHECK(!count && xr_thread_current_id() == probe->owner && xrt_native_task_is_main());
    if (++probe->started == probe->tasks)
        CHECK(xrt_sched_spawn(xrt_execution_tasks(),main_host_probe_worker,probe,0,NULL,0,&probe->ordinary) ==
            XRT_MANAGED_OK);
    return (XrtTaskStep){.wait_for=probe->promise,.resume=main_host_probe_resume,
        .frame=probe,.drop_frame=keep_main_probe};
}

static void main_host_probe_begin(MainHostProbe *probe, XrtTaskHandle *tasks) {
    XrtScheduler *s = xrt_execution_tasks();
    CHECK(xrt_sched_promise(s,&probe->promise) == XRT_MANAGED_OK);
    for (unsigned i = 0; i < probe->tasks; ++i)
        CHECK(xrt_sched_spawn_main_at(s,main_host_probe_start,probe,0,NULL,0,1,NULL,0,NULL,tasks+i) == XRT_MANAGED_OK);
    main_host_probe_install(probe);
    main_host_probe_posts(probe,1);
    CHECK(!xrt_main_drain(UINT64_MAX) && probe->started == probe->tasks);
    xr_mutex_lock(&probe->lock);
    probe->drained = true;
    xr_cond_broadcast(&probe->change);
    xr_mutex_unlock(&probe->lock);
}

static void main_host_probe_busy(MainHostProbe *probe) {
    uint64_t start = xr_time_monotonic_ns();
    xr_mutex_lock(&probe->lock);
    while (!probe->worker_waiting) host_probe_wait(probe,start);
    xr_mutex_unlock(&probe->lock);
    /* Nothing main is ready while the worker holds the promise back, so the
     * turn returns at once and needs no successor. */
    CHECK(!xrt_main_drain(UINT64_C(2000000)) && !probe->resumed);
    xr_mutex_lock(&probe->lock);
    probe->release_worker = true;
    xr_cond_broadcast(&probe->change);
    xr_mutex_unlock(&probe->lock);
    main_host_probe_posts(probe,2);
}

static void main_host_probe_finish(MainHostProbe *probe, const XrtTaskHandle *tasks) {
    for (unsigned i = 0; i < probe->tasks; ++i) {
        CHECK(xrt_native_task_await(tasks[i],1).value == 42);
        xrt_native_task_release(tasks[i],1);
    }
    CHECK(xrt_native_task_await(probe->ordinary,1).value == 1);
    xrt_native_task_release(probe->ordinary,1);
    xrt_native_task_release(probe->promise,1);
    CHECK(probe->resumed == probe->tasks && !probe->quits);
}

static void main_host_wakes(void *unused) {
    (void)unused;
    MainHostProbe probe = {.tasks=MAIN_HOST_WAITERS,.hold_worker=true};
    main_host_probe_init(&probe);
    main_host_probe_install(&probe);
    CHECK(!xrt_main_drain(0) && !probe.posts);
    CHECK(xrt_main_uninstall() == XRT_STATUS_OK);
    CHECK(!xrt_main_drain(0));

    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root,1,&frame) == XRT_MANAGED_OK);
    slot_keep(frame, 0, xrt_native_string_create("driver",6,1));
    XrtManagedHeader *driver = NULL, *restored = NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&driver) == XRT_MANAGED_OK && driver);

    XrtTaskHandle tasks[MAIN_HOST_WAITERS] = {0};
    main_host_probe_begin(&probe,tasks);
    main_host_probe_busy(&probe);
    CHECK(xrt_main_drain(UINT64_C(2000000)) && probe.resumed == 1);
    main_host_probe_posts(&probe,3);
    CHECK(!xrt_main_drain(UINT64_MAX));
    CHECK(xrt_main_uninstall() == XRT_STATUS_OK);
    CHECK(probe.posts == 3 && !xrt_main_drain(0));
    main_host_probe_finish(&probe,tasks);
    CHECK(xrt_managed_slot_borrow(frame,0,&restored) == XRT_MANAGED_OK && restored == driver);
    CHECK(xrt_managed_frame_leave(root,frame) == XRT_MANAGED_OK);
    main_host_probe_destroy(&probe);
}

static void *main_host_release_post(void *context) {
    MainHostProbe *probe = context;
    uint64_t start = xr_time_monotonic_ns();
    xr_mutex_lock(&probe->lock);
    while (!probe->start_uninstall) host_probe_wait(probe,start);
    xr_mutex_unlock(&probe->lock);
    xr_thread_sleep_ms(25);
    xr_mutex_lock(&probe->lock);
    CHECK(!probe->uninstalled);
    probe->release_post = true;
    xr_cond_broadcast(&probe->change);
    xr_mutex_unlock(&probe->lock);
    return NULL;
}

static void main_host_uninstall_waits(void *unused) {
    (void)unused;
    MainHostProbe probe = {.tasks=1,.hold_post=true};
    main_host_probe_init(&probe);
    XrtTaskHandle task = 0;
    main_host_probe_begin(&probe,&task);
    main_host_probe_posts(&probe,2);
    xr_thread_t observer = {0};
    CHECK(xr_thread_create(&observer,main_host_release_post,&probe));
    xr_mutex_lock(&probe.lock);
    probe.start_uninstall = true;
    xr_cond_broadcast(&probe.change);
    xr_mutex_unlock(&probe.lock);
    CHECK(xrt_main_uninstall() == XRT_STATUS_OK);
    xr_mutex_lock(&probe.lock);
    CHECK(probe.release_post);
    probe.uninstalled = true;
    xr_mutex_unlock(&probe.lock);
    CHECK(xr_thread_join(observer,NULL) == 0);
    main_host_probe_finish(&probe,&task);
    main_host_probe_destroy(&probe);
}

static XrtTaskStep main_host_timer_resume(void *context, XrtTaskResult result) {
    MainHostProbe *probe = context;
    CHECK(xr_thread_current_id() == probe->owner && xrt_native_task_is_main());
    CHECK(result.kind == XRT_TASK_VALUE && probe->resumed++ == 0);
    xrt_native_sleep_finish(&probe->timer,1);
    return (XrtTaskStep){.result.value=43};
}

static XrtTaskStep main_host_timer_start(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    MainHostProbe *probe = context;
    CHECK(!count && xr_thread_current_id() == probe->owner);
    xrt_native_sleep_begin(2,&probe->timer,1);
    return (XrtTaskStep){.wait_for=probe->timer.ready,.resume=main_host_timer_resume,
        .frame=probe,.drop_frame=keep_main_probe};
}

static void main_host_timer(void *unused) {
    (void)unused;
    MainHostProbe probe = {0};
    main_host_probe_init(&probe);
    XrtTaskHandle task = 0;
    CHECK(xrt_sched_spawn_main_at(xrt_execution_tasks(),main_host_timer_start,&probe,0,NULL,0,1,NULL,0,NULL,&task) ==
        XRT_MANAGED_OK);
    main_host_probe_install(&probe);
    CHECK(!xrt_main_drain(UINT64_MAX));
    main_host_probe_posts(&probe,2);
    CHECK(!xrt_main_drain(UINT64_MAX));
    CHECK(xrt_main_uninstall() == XRT_STATUS_OK);
    CHECK(probe.resumed == 1 && xrt_native_task_await(task,1).value == 43);
    xrt_native_task_release(task,1);
    main_host_probe_destroy(&probe);
}

/* Cleanup code can drain the host. The tasks it runs, whether they finish or
 * end cancelled, neither see nor end the cancellation being cleaned up. */
static XrtTaskStep main_host_cleanup_start(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)args;
    MainHostProbe *probe = context;
    XrtExec *exec = xrt_exec_current();
    CHECK(!count && !exec->unwinding && !exec->replaced);
    ++probe->started;
    if (role) CHECK(xrt_fail_cancel(exec, 0) == XRT_STATUS_CANCEL);
    return (XrtTaskStep){.failed=role != 0,.result.value=44};
}

static void main_host_keeps_cleanup(void *unused) {
    (void)unused;
    MainHostProbe probe = {0};
    main_host_probe_init(&probe);
    XrtTaskHandle tasks[2] = {0};
    for (uint32_t role = 0; role < 2; ++role)
        CHECK(xrt_sched_spawn_main_at(xrt_execution_tasks(),main_host_cleanup_start,&probe,role,NULL,0,1,NULL,0,NULL,
            tasks+role) == XRT_MANAGED_OK);
    main_host_probe_install(&probe);
    main_host_probe_posts(&probe,1);
    XrtExec *exec = xrt_exec_current();
    CHECK(xrt_fail_cancel(exec, 1) == XRT_STATUS_CANCEL && xrt_unwind_begin(exec));
    struct XrtUnwind *const outer = exec->unwinding;
    CHECK(!xrt_main_drain(UINT64_MAX) && probe.started == 2);
    CHECK(exec->status == XRT_STATUS_OK && exec->unwinding == outer);
    xrt_unwind_end(exec);
    CHECK(exec->status == XRT_STATUS_CANCEL && !exec->unwinding);
    XrtExecutionFailure cancelled = {0};
    xrt_exec_take(exec, &cancelled);
    CHECK(cancelled.kind == XRT_FAILURE_VALUE && cancelled.detail.value.source_id == 1);
    xrt_execution_failure_drop(&cancelled);
    CHECK(xrt_main_uninstall() == XRT_STATUS_OK);
    CHECK(xrt_native_task_await(tasks[0],1).value == 44);
    for (uint32_t role = 0; role < 2; ++role) xrt_native_task_release(tasks[role],1);
    main_host_probe_destroy(&probe);
}

static void main_host_cancel(void *unused) {
    (void)unused;
    CHECK(xrt_fail_cancel(xrt_exec_current(), 1) == XRT_STATUS_CANCEL);
}

static void main_host_failure(void *context) {
    MainHostProbe *probe = context;
    xrt_standalone_guard_result(&probe->result);
    probe->result = complete_string(NULL,0).string;
    CHECK(xrt_managed_retain(probe->result));
    probe->witness = probe->result;
    if (vm_death_name) {
        XrtTaskHandle task = xrt_native_task_spawn_main_status(fail,NULL,0,1,NULL,0);
        xrt_native_task_release(task,1);
    }
    main_host_probe_install(probe);
    CHECK(!probe->quits && !probe->host_returned && xr_signed_rc_read(&probe->witness->references) == 2);
    if (vm_death_name) {
        (void)xrt_main_drain(UINT64_MAX);
        CHECK(false);
    }
    CHECK(!xrt_main_callback_run("cancel",main_host_cancel,NULL));
    CHECK(!xrt_main_drain(UINT64_MAX) && probe->quits == 1);
    CHECK(!xrt_main_drain(UINT64_MAX) && probe->quits == 1);
    probe->host_returned = true;
    CHECK(xr_signed_rc_read(&probe->witness->references) == 2);
    CHECK(xrt_main_uninstall() == XRT_STATUS_CANCEL);
}

static void main_host_deaths(const XrtLocationOwner *locations) {
    MainHostProbe probe = {0};
    main_host_probe_init(&probe);
    XrtExecutionFailure failure = {0};
    VM_FATAL(xrt_run_embedded(locations, &failure, main_host_failure, &probe), VM_DIV_ZERO);
    if (vm_death_name) {
        main_host_probe_destroy(&probe);
        return;
    }
    CHECK(xrt_run_embedded(locations,&failure,main_host_failure,&probe) == XRT_EXECUTION_FAILURE);
    CHECK(probe.host_returned && probe.quits == 1 && failure.kind == XRT_FAILURE_VALUE);
    CHECK(failure.detail.value.status == XR_XIR_VALUE_CANCELLED && failure.detail.value.source_id == 1);
    CHECK(!probe.result && xr_signed_rc_read(&probe.witness->references) == 1);
    xrt_managed_drop(probe.witness);
    xrt_execution_failure_drop(&failure);
    main_host_probe_destroy(&probe);
}
