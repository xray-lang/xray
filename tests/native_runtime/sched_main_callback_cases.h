/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * sched_main_callback_cases.h - Reentrant calls into the main execution
 */

typedef struct FakeEvent {
    int32_t value;
} FakeEvent;

typedef struct FakeWidget {
    int32_t (*on_change)(void *context, const FakeEvent *event);
    void *context;
} FakeWidget;

typedef struct MainCallbackProbe {
    MainHostProbe loop;
    FakeWidget widget;
    XrtManagedRoot *root;
    XrtManagedFrame *driver;
    XrtManagedHeader *driver_value;
    unsigned invoked, c_returns;
    bool outer_returned, nested_returned, reentrant_returned, host_entered, worker_left, hosted;
} MainCallbackProbe;

typedef struct MainCallbackThunk {
    MainCallbackProbe *probe;
    const FakeEvent *event;
    int32_t result;
} MainCallbackThunk;

static int32_t fake_widget_emit(MainCallbackProbe *probe, int32_t value) {
    FakeEvent event = {.value=value};
    int32_t result = probe->widget.on_change(probe->widget.context,&event);
    CHECK(event.value == value);
    ++probe->c_returns;
    return result;
}

static void fake_widget_emit_nested(void *context) {
    MainCallbackProbe *probe = context;
    CHECK(fake_widget_emit(probe,-1) == -99);
    probe->nested_returned = true;
}

static void main_widget_handler(void *context) {
    MainCallbackThunk *call = context;
    MainCallbackProbe *probe = call->probe;
    CHECK(xrt_native_task_is_main() && xr_thread_current_id() == probe->loop.owner);
    XrtManagedHeader *live = NULL;
    CHECK(xrt_managed_frame_boundary(probe->root) == probe->driver);
    CHECK(xrt_managed_slot_borrow(probe->driver,0,&live) == XRT_MANAGED_OK && live == probe->driver_value);
    if (probe->hosted) CHECK(probe->worker_left);
    ++probe->invoked;
    XrtScheduler *scheduler = xrt_execution_tasks();
    XrtExec *exec = xrt_exec_current();
    XrtTaskDispatch *dispatch = xrt_task_dispatch_for(scheduler);
    CHECK(dispatch && dispatch->driving);
    XrtTaskStep ready = {.result={.kind=XRT_TASK_VALUE, .value=call->event->value}};
    CHECK(xrt_native_task_drive_step(ready,1).value == call->event->value);
    CHECK(xrt_exec_current() == exec && xrt_task_dispatch_for(scheduler) == dispatch && dispatch->driving);
    CHECK(xrt_managed_frame_boundary(probe->root) == probe->driver);
    if (call->event->value == -1) {
        XrtManagedFrame *owned = NULL;
        CHECK(xrt_managed_frame_enter(probe->root,2,&owned) == XRT_MANAGED_OK);
        slot_keep(owned, 0, xrt_native_string_create("temporary",9,1));
        slot_keep(owned, 1, xrt_native_string_create("callback panic",14,1));
        XrtManagedHeader *message = NULL;
        CHECK(xrt_managed_slot_take(owned,1,&message) == XRT_MANAGED_OK);
        CHECK(message && xr_signed_rc_read(&message->references) == 1);
        CHECK(probe->invoked == 3 && probe->c_returns == 1 && !probe->nested_returned && !probe->outer_returned);
        if (vm_death_name) xrt_fatal_message_take(xrt_exec_current(), &message,445,1);
        xrt_managed_drop(message);
        XrtTaskStep cancelled = {.result={.kind=XRT_TASK_CANCELLED, .source_id=1}};
        (void)xrt_native_task_drive_step(cancelled,0);
        CHECK(exec == xrt_exec_current() && exec->status == XRT_STATUS_CANCEL);
        CHECK(xrt_task_dispatch_for(scheduler) == dispatch && dispatch->driving);
        CHECK(xrt_managed_frame_boundary(probe->root) == owned);
        return;
    }
    if (call->event->value == 7) {
        XrtStatus status = xrt_main_reentrant_call(fake_widget_emit_nested,probe);
        if (probe->hosted) {
            CHECK(status == XRT_STATUS_CANCEL);
            return;
        }
        CHECK(status == XRT_STATUS_OK);
        probe->reentrant_returned = true;
        CHECK(probe->nested_returned);
        CHECK(xrt_fail_cancel(xrt_exec_current(), 0) == XRT_STATUS_CANCEL);
        return;
    }
    call->result = call->event->value + 1;
}

static int32_t main_widget_trampoline(void *context, const FakeEvent *event) {
    MainCallbackThunk call = {.probe=context,.event=event};
    return xrt_main_callback_run("onChange",main_widget_handler,&call) ? call.result : -99;
}

static void main_callback_probe_begin(MainCallbackProbe *probe) {
    main_host_probe_init(&probe->loop);
    probe->widget = (FakeWidget){.on_change=main_widget_trampoline,.context=probe};
    probe->root = xrt_native_managed_root(1);
    CHECK(xrt_managed_frame_enter(probe->root,1,&probe->driver) == XRT_MANAGED_OK);
    slot_keep(probe->driver, 0, xrt_native_string_create("driver",6,1));
    CHECK(xrt_managed_slot_borrow(probe->driver,0,&probe->driver_value) == XRT_MANAGED_OK && probe->driver_value);
}

static void main_callback_probe_finish(MainCallbackProbe *probe, XrtExecutionFailure *failure) {
    CHECK(probe->outer_returned && failure->kind == XRT_FAILURE_VALUE);
    CHECK(failure->detail.value.status == XR_XIR_VALUE_CANCELLED && failure->detail.value.source_id == 1);
    xrt_execution_failure_drop(failure);
    CHECK(xrt_managed_frame_boundary(probe->root) == probe->driver);
    XrtManagedHeader *restored = NULL;
    CHECK(xrt_managed_slot_borrow(probe->driver,0,&restored) == XRT_MANAGED_OK && restored == probe->driver_value);
    CHECK(xrt_managed_frame_leave(probe->root,probe->driver) == XRT_MANAGED_OK);
    main_host_probe_destroy(&probe->loop);
}

static void fake_widget_run_nested(void *context) {
    MainCallbackProbe *probe = context;
    CHECK(fake_widget_emit(probe,5) == 6);
    CHECK(fake_widget_emit(probe,7) == -99);
    CHECK(fake_widget_emit(probe,9) == -99);
    probe->outer_returned = true;
}

static void fake_widget_run_reentrant(void *context) {
    CHECK(xrt_main_reentrant_call(fake_widget_run_nested,context) == XRT_STATUS_CANCEL);
}

static void main_callback_reentrant(void *unused) {
    (void)unused;
    MainCallbackProbe probe = {0};
    main_callback_probe_begin(&probe);
    XrtExecutionFailure failure = {0};
    CHECK(!xrt_execution_task_guard(fake_widget_run_reentrant,&probe,&failure));
    CHECK(probe.invoked == 3 && probe.c_returns == 4 && probe.nested_returned && probe.reentrant_returned);
    main_callback_probe_finish(&probe,&failure);
}

static XrtTaskStep main_callback_worker(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    MainCallbackProbe *probe = context;
    CHECK(!count && !xrt_native_task_is_main());
    uint64_t start = xr_time_monotonic_ns();
    xr_mutex_lock(&probe->loop.lock);
    probe->loop.worker_waiting = true;
    xr_cond_broadcast(&probe->loop.change);
    while (!probe->loop.release_worker) host_probe_wait(&probe->loop,start);
    probe->worker_left = true;
    xr_mutex_unlock(&probe->loop.lock);
    return (XrtTaskStep){.result.value=42};
}

static void *main_callback_release_worker(void *context) {
    MainCallbackProbe *probe = context;
    uint64_t start = xr_time_monotonic_ns();
    xr_mutex_lock(&probe->loop.lock);
    while (!probe->host_entered) host_probe_wait(&probe->loop,start);
    xr_mutex_unlock(&probe->loop.lock);
    xr_thread_sleep_ms(20);
    xr_mutex_lock(&probe->loop.lock);
    probe->loop.release_worker = true;
    xr_cond_broadcast(&probe->loop.change);
    xr_mutex_unlock(&probe->loop.lock);
    return NULL;
}

static void fake_widget_loop(MainCallbackProbe *probe) {
    uint64_t start = xr_time_monotonic_ns();
    xr_mutex_lock(&probe->loop.lock);
    while (!probe->loop.worker_waiting) host_probe_wait(&probe->loop,start);
    probe->host_entered = true;
    xr_cond_broadcast(&probe->loop.change);
    xr_mutex_unlock(&probe->loop.lock);
    CHECK(fake_widget_emit(probe,5) == 6);
    CHECK(fake_widget_emit(probe,7) == -99);
    CHECK(probe->nested_returned && !probe->reentrant_returned);
    CHECK(!probe->loop.quits);
    main_host_probe_posts(&probe->loop,1);
    CHECK(!xrt_main_drain(UINT64_C(2000000)) && probe->loop.quits == 1);
    CHECK(fake_widget_emit(probe,9) == -99);
    probe->outer_returned = true;
}

static void main_callback_uninstall(void *unused) {
    (void)unused;
    CHECK(xrt_main_uninstall() == XRT_STATUS_CANCEL);
}

static void main_callback_hosted(void *unused) {
    (void)unused;
    MainCallbackProbe probe = {.hosted=true};
    main_callback_probe_begin(&probe);
    XrtTaskHandle worker = 0;
    CHECK(xrt_sched_spawn(xrt_execution_tasks(),main_callback_worker,&probe,0,NULL,0,&worker) == XRT_MANAGED_OK);
    xr_thread_t observer = {0};
    CHECK(xr_thread_create(&observer,main_callback_release_worker,&probe));
    main_host_probe_install(&probe.loop);
    fake_widget_loop(&probe);
    CHECK(xr_thread_join(observer,NULL) == 0);
    XrtExecutionFailure failure = {0};
    CHECK(!xrt_execution_task_guard(main_callback_uninstall,NULL,&failure));
    CHECK(probe.invoked == 3 && probe.c_returns == 4 && probe.loop.quits == 1);
    main_callback_probe_finish(&probe,&failure);
    CHECK(xrt_native_task_await(worker,1).value == 42);
    xrt_native_task_release(worker,1);
}

static XrtTaskStep main_callback_guest(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)context; (void)role; (void)args;
    CHECK(!count && xrt_native_task_is_main());
    main_callback_reentrant(NULL);
    return (XrtTaskStep){.result.value=42};
}

static void main_callback_hosted_guest(void *unused) {
    (void)unused;
    MainHostProbe loop = {0};
    main_host_probe_init(&loop);
    XrtTaskHandle task = 0;
    CHECK(xrt_sched_spawn_main_at(xrt_execution_tasks(),main_callback_guest,NULL,0,NULL,0,1,NULL,0,NULL,&task) ==
        XRT_MANAGED_OK);
    main_host_probe_install(&loop);
    main_host_probe_posts(&loop,1);
    CHECK(!xrt_main_drain(UINT64_MAX) && !loop.quits);
    CHECK(xrt_main_uninstall() == XRT_STATUS_OK);
    CHECK(xrt_native_task_await(task,1).value == 42);
    xrt_native_task_release(task,1);
    main_host_probe_destroy(&loop);
}

static void main_callback_deaths(const XrtLocationOwner *locations) {
    XrtExecutionFailure failure = {0};
    const char *expected = "[Uncaught Panic] E0445: callback panic\n    at task.xr:4:2\n";
    VM_FATAL(xrt_run_embedded(locations, &failure, main_callback_reentrant, NULL), expected);
    VM_FATAL(xrt_run_embedded(locations, &failure, main_callback_hosted_guest, NULL), expected);
    VM_FATAL(xrt_run_embedded(locations, &failure, main_callback_hosted, NULL), expected);
}
static void *main_callback_wrong_thread(void *context) {
    (void)fake_widget_emit(context,5);
    CHECK(false);
    return NULL;
}

static void main_callback_cross_thread(void *unused) {
    (void)unused;
    MainCallbackProbe probe = {0};
    main_callback_probe_begin(&probe);
    main_host_probe_install(&probe.loop);
    xr_thread_t caller = {0};
    CHECK(xr_thread_create(&caller,main_callback_wrong_thread,&probe));
    CHECK(xr_thread_join(caller,NULL) == 0);
    CHECK(false);
}
