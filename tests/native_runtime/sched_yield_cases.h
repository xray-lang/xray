typedef struct YieldProbe {
    XrtTaskHandle worker;
    unsigned actors, resumed, dropped;
    bool cancel, roaming;
} YieldProbe;

static void yield_keep_context(void *context) {
    (void)context;
}

static void yield_drop_frame(void *context) {
    ++((YieldProbe *)context)->dropped;
}

static XrtTaskStep yield_actor(void *context) {
    YieldProbe *probe = context;
    ++probe->actors;
    if (probe->cancel) xrt_native_task_cancel(probe->worker, 1);
    return (XrtTaskStep){0};
}

static XrtTaskStep yield_worker_resume(void *context, XrtTaskResult dependency) {
    YieldProbe *probe = context;
    CHECK(xrt_task_current(xrt_execution_tasks()) == probe->worker);
    CHECK(probe->actors == 1 && !probe->resumed && !probe->dropped);
    ++probe->resumed;
    CHECK(dependency.kind == (probe->cancel ? XRT_TASK_CANCELLED : XRT_TASK_VALUE));
    CHECK(!dependency.failure && !dependency.value);
    return (XrtTaskStep){.result=dependency};
}

static XrtTaskStep yield_worker(void *context) {
    YieldProbe *probe = context;
    CHECK(xrt_task_current(xrt_execution_tasks()) == probe->worker && !probe->actors);
    return (XrtTaskStep){.wait_for=XRT_TASK_YIELD,.resume=yield_worker_resume,
        .frame=probe,.drop_frame=yield_drop_frame,.wait_source=1};
}

static void yield_queued_worker(void *mode) {
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    YieldProbe probe = {.cancel=mode != NULL};
    probe.worker = xrt_native_task_spawn_owned(yield_worker,&probe,yield_keep_context,1,NULL,0);
    XrtTaskHandle actor = xrt_native_task_spawn_owned(yield_actor,&probe,yield_keep_context,1,NULL,0);
    CHECK(xrt_sched_live(s) == 2);
    XrtTaskResult result = {0};
    CHECK(xrt_sched_await(s,probe.worker,&result) == XRT_MANAGED_OK);
    CHECK(result.kind == (probe.cancel ? XRT_TASK_CANCELLED : XRT_TASK_VALUE));
    CHECK(probe.actors == 1 && probe.resumed == 1 && probe.dropped == 1);
    xrt_native_task_release(probe.worker,1);
    xrt_native_task_release(actor,1);
    CHECK(!xrt_sched_live(s) && !xrt_sched_frames_held(s));
}

static XrtTaskStep yield_root_resume(void *context, XrtTaskResult dependency) {
    YieldProbe *probe = context;
    CHECK(dependency.kind == XRT_TASK_VALUE && !dependency.failure && !dependency.value);
    CHECK(!probe->dropped);
    XrtTask *current = xrt_task_current(xrt_execution_tasks());
    if (probe->roaming && !probe->resumed) {
        CHECK(current && current->root_continuation);
        probe->worker = current;
    }
    CHECK(current == probe->worker);
    ++probe->resumed;
    /* Run one queued actor per turn and resume even with nothing runnable. */
    CHECK(probe->actors == (!probe->roaming && probe->resumed == 1 ? 1u : 2u));
    if (probe->resumed == 3) return (XrtTaskStep){.result={.value=37}};
    return (XrtTaskStep){.wait_for=XRT_TASK_YIELD,.resume=yield_root_resume,
        .frame=probe,.drop_frame=yield_drop_frame,.wait_source=1};
}

static void yield_queued_root(void *context) {
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    YieldProbe probe = {.roaming=context != NULL};
    XrtTaskHandle actors[2];
    for (unsigned i = 0; i < 2; ++i)
        actors[i] = xrt_native_task_spawn_owned(yield_actor,&probe,yield_keep_context,1,NULL,0);
    CHECK(!probe.actors && xrt_sched_live(s) == 2);
    if (probe.roaming) xrt_native_task_root_unpin();
    XrtTaskStep step = {.wait_for=XRT_TASK_YIELD,.resume=yield_root_resume,
        .frame=&probe,.drop_frame=yield_drop_frame,.wait_source=1};
    CHECK(xrt_native_task_drive_step(step,1).value == 37);
    CHECK(probe.actors == 2 && probe.resumed == 3 && probe.dropped == 1);
    for (unsigned i = 0; i < 2; ++i) xrt_native_task_release(actors[i],1);
    CHECK(!xrt_sched_live(s) && !xrt_sched_frames_held(s));
}

static XrtTaskStep yield_idle_resume(void *context, XrtTaskResult dependency) {
    CHECK(!context && !dependency.failure && dependency.kind == XRT_TASK_VALUE);
    CHECK(!xrt_sched_live(xrt_execution_tasks()));
    return (XrtTaskStep){.result.value=41};
}

static void yield_idle_root(void *context) {
    (void)context;
    XrtScheduler *s = xrt_execution_tasks();
    CHECK(!s->billing);
    XrtTaskResult result = {0};
    CHECK(xrt_sched_await(s,XRT_TASK_YIELD,&result) == XRT_MANAGED_ARGUMENT);
    XrtTaskStep step = {.wait_for=XRT_TASK_YIELD,.resume=yield_idle_resume,.wait_source=1};
    CHECK(xrt_native_task_drive_step(step,1).value == 41);
    CHECK(!s->billing && !xrt_sched_live(s));
}
