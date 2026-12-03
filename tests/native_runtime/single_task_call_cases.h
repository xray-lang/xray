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
    CallerFrame *frame = saved;
    frame->resumes = resumes;
    frame->released = released;
    frame->ordinal = ordinal;
    return step;
}
static XrtTaskStep wait_leaf(XrtNativeTaskWorker worker) {
    Frame *frame = xrt_native_task_frame_allocate(sizeof(*frame), 1);
    frame->child = xrt_native_task_spawn(worker, NULL, 0, 1);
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
    xrt_arithmetic_panic(420, 1);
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
    (void)xrt_native_task_spill_caller(failed->step, SIZE_MAX, return_through_caller, drop_caller, &saved, 1);
    CHECK(0);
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
    XrtSingleScheduler *s = xrt_execution_tasks();
    CHECK(s->live == 1 && !resumes && !released);
    CHECK(xrt_native_task_drive_step(step, 1).value == 18 + (int64_t)depth);
    CHECK(resumes == depth && released == depth && s->suspensions == 1 && !s->frames && !s->live);
    for (unsigned pass = 0; pass < 2; ++pass) {
        NestedCalls calls = {.throws=pass != 0};
        XrtTaskId task = 0;
        CHECK(xrt_single_spawn(s, nested_start, &calls, 0, NULL, 0, &task) == XRT_MANAGED_OK);
        XrtTaskResult result = {0};
        CHECK(xrt_single_await(s, task, &result) == XRT_MANAGED_OK);
        if (calls.throws) {
            CHECK(result.kind == XRT_TASK_PANIC && result.value == 420 && result.source_id == 1);
            CHECK(result.failure && result.failure->kind == XRT_FAILURE_TYPED_PANIC);
            CHECK(calls.resumes == 2 && calls.released == 2);
        } else {
            CHECK(result.kind == XRT_TASK_VALUE && result.value == 20);
            CHECK(calls.resumes == 3 && calls.released == 3);
        }
        xrt_native_task_release(task, 1);
        CHECK(!s->frames && !s->live);
    }
    resumes = released = 0;
    step = save_call(wait_leaf(cancelled), handle_cancelled, 0, &resumes, &released);
    CHECK(xrt_native_task_drive_step(step, 1).value == 92);
    CHECK(resumes == 1 && released == 1 && !s->frames && !s->live);
    for (unsigned pass = 0; pass < 2; ++pass) {
        resumes = released = 0;
        step = wait_leaf(leaf_value);
        if (pass) step = save_call(step, return_through_caller, 0, &resumes, &released);
        SpillFailure denied = {.step=step};
        XrtExecutionFailure failure = {0};
        CHECK(!xrt_execution_task_guard(exhaust_spill, &denied, &failure));
        CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.source_id == 1);
        xrt_execution_failure_drop(&failure);
        CHECK(!resumes && released == pass && !s->frames);
    }
    /* If control never returns to these activations, dispose every captured
     * owner once, without executing the normal post-call continuation. */
    resumes = released = 0;
    step = wait_leaf(leaf_value);
    for (unsigned i = 0; i < 20; ++i)
        step = save_call(step, return_through_caller, i, &resumes, &released);
    step.drop_frame(step.frame);
    CHECK(!resumes && released == 20 && !s->frames);
}
