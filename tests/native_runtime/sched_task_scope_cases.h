/* Run in an embedded SINGLE execution. A test controls both wakeups so it
 * can inspect the join while a cancelled member is still cleaning up. */
#include "xray_native_values.h"
#include "shared/xr_value_format_core.h"

typedef struct ScopeWorker {
    XrtTaskHandle input, cleanup;
    unsigned starts, resumes, cleanups, drops;
    bool masked, panic;
    XrtTaskResult cancellation;
} ScopeWorker;

static void scope_frame_drop(void *memory) { ++((ScopeWorker *)memory)->drops; }

static XrtTaskStep scope_cleanup_done(void *memory, XrtTaskResult result) {
    ScopeWorker *worker = memory;
    CHECK(result.kind == XRT_TASK_VALUE && result.value == 19);
    ++worker->cleanups;
    if (worker->panic) xrt_fatal_typed(xrt_exec_current(), 420,1);
    return (XrtTaskStep){.result={.kind=XRT_TASK_CANCELLED,.source_id=1}};
}

static XrtTaskStep scope_resume_member(void *memory, XrtTaskResult result) {
    ScopeWorker *worker = memory;
    ++worker->resumes;
    if (worker->masked) {
        CHECK(result.kind == XRT_TASK_VALUE && result.value == 23);
        CHECK(xrt_native_task_take_cancel(3,&result));
        CHECK(result.kind == XRT_TASK_CANCELLED && result.source_id == 3);
        CHECK(!xrt_native_task_take_cancel(3,&result));
    } else {
        CHECK(result.kind == XRT_TASK_CANCELLED);
    }
    worker->cancellation = result;
    return (XrtTaskStep){.wait_for=worker->cleanup,.frame=worker,.drop_frame=scope_frame_drop,
        .resume=scope_cleanup_done,.cancel_masked=true};
}

static XrtTaskStep scope_start_member(void *memory, uint32_t worker_id, const int64_t *args, uint32_t count) {
    ScopeWorker *worker = memory;
    (void)worker_id;
    (void)args;
    CHECK(!count);
    ++worker->starts;
    return (XrtTaskStep){.wait_for=worker->input,.frame=worker,.drop_frame=scope_frame_drop,
        .resume=scope_resume_member,.cancel_masked=worker->masked};
}

static XrtTaskHandle scope_worker_spawn(XrtScheduler *s, XrtTaskScope *scope, ScopeWorker *worker) {
    XrtTaskHandle task = 0;
    CHECK(xrt_sched_spawn_at(s,scope_start_member,worker,0,NULL,0,0,NULL,0,scope,&task) == XRT_MANAGED_OK);
    return task;
}

/* A panic on either cancellation continuation must terminate before
 * a second member can finish or the parent can observe the join. */
static XrtTaskStep scope_raise_after_cancel(void *memory, XrtTaskResult input) {
    ScopeWorker *worker = memory;
    CHECK(input.kind == XRT_TASK_CANCELLED && input.cancel_scope);
    if (worker->panic) xrt_fatal_typed(xrt_exec_current(), 421,1);
    return (XrtTaskStep){.result=input};
}
static XrtTaskStep scope_wait_to_raise(void *memory, uint32_t id, const int64_t *args, uint32_t count) {
    ScopeWorker *worker = memory;
    (void)id;
    (void)args;
    CHECK(!count);
    return (XrtTaskStep){.wait_for=worker->input,.frame=worker,.drop_frame=scope_frame_drop,
        .resume=scope_raise_after_cancel};
}

static void scope_parked_panic(XrtScheduler *s, unsigned which) {
    XrtTaskScope *scope = xrt_native_scope_open(1);
    XrtTaskHandle shared = 0;
    CHECK(xrt_sched_promise(s,&shared) == XRT_MANAGED_OK);
    ScopeWorker a = {.input=shared,.panic=which == 0};
    ScopeWorker b = {.input=shared,.panic=which == 1};
    ScopeWorker *members[] = {&a,&b};
    for (unsigned i=0;i<2;++i) {
        XrtTaskHandle id = 0;
        CHECK(xrt_sched_spawn_at(s,scope_wait_to_raise,members[i],0,NULL,0,0,NULL,0,scope,&id) == XRT_MANAGED_OK);
        xrt_native_task_release(id,1);
    }
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK);
    XrtTaskHandle join = xrt_native_scope_leave(scope,XRT_SCOPE_TRANSFER,(XrtTaskResult){.value=55},1);
    XrtTaskResult result = {0};
    CHECK(xrt_sched_await(s,join,&result) == XRT_MANAGED_OK);
    CHECK(false);
}

/* A cancelled body owns its displaced business error. Leaving the scope
 * must preserve that error until the retained join itself is released. */
static void scope_owned_body_failure(XrtScheduler *s, bool saturate) {
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root,1,&frame) == XRT_MANAGED_OK);
    slot_keep(frame, 0, xrt_native_string_create("scope error",11,1));
    XrtManagedHeader *payload = NULL;
    CHECK(xrt_managed_slot_take(frame,0,&payload) == XRT_MANAGED_OK);
    CHECK(xrt_managed_frame_leave(root,frame) == XRT_MANAGED_OK);
    XrtTaskScope *scope = xrt_native_scope_open(1);
    const XrtValueImageType types[] = {
        {.kind=XRT_VALUE_STRING,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1},
        {.kind=XRT_VALUE_SUM,.size=sizeof(void *),.alignment=_Alignof(void *),.dynamic_owners=1,
            .field_count=1,.variant_count=1}
    };
    const XrtValueImageSlot slot = {.type=1};
    const XrtValueImageVariant variant = {.field_count=1};
    const size_t offset = 0;
    const XrtValueImage image = {.types=types,.type_count=2,.slots=&slot,.slot_count=1,
        .variants=&variant,.variant_count=1,.owned_offsets=&offset,.owned_count=1};
    /* m.E.V(a: String), serialized in little-endian image form. */
    static const uint8_t metadata[] = {
        XR_ERROR_METADATA_VERSION,0,0,0, XR_ERROR_METADATA_IMAGE_IDS,0,0,0, XR_ERROR_METADATA_ENUM,0,0,0,
        100,0,0,0, sizeof(void *),0,0,0, 2,0,0,0, 0,0,0,0, 1,0,0,0, 0,0,0,0,
        1,0,0,0,'m', 1,0,0,0,'E', 1,0,0,0,'V', 1,0,0,0, 1,0,0,0, 0,0,0,0, 1,0,0,0,'a', 1,0,0,0
    };
    XrtExec *exec = xrt_exec_current();
    if (saturate) atomic_store_explicit(&payload->references, INT32_MAX, memory_order_relaxed);
    CHECK(xrt_fail_cancel(exec, 1) == XRT_STATUS_CANCEL);
    CHECK(xrt_fail_replace_error(exec,&image,metadata,sizeof(metadata),&payload,sizeof(payload)) == XRT_STATUS_CANCEL);
    CHECK(!saturate && xr_signed_rc_read(&payload->references) == 2);
    XrtExecutionFailure body = {0};
    xrt_exec_take(exec,&body);
    CHECK(body.replaced);
    xrt_managed_drop(payload);
    uint32_t depth = xrt_sched_lock_depth(s);
    XrtTaskHandle join = xrt_native_scope_leave(scope, XRT_SCOPE_NORMAL, xrt_task_failure_result(&body), 1);
    CHECK(join && xrt_exec_current()->status == XRT_STATUS_OK && xrt_sched_lock_depth(s) == depth);
    xrt_execution_failure_drop(&body);
    xrt_native_task_retain(join,1);
    xrt_native_scope_drop(scope);
    XrtTaskResult result;
    CHECK(xrt_sched_await(s,join,&result) == XRT_MANAGED_OK && result.kind == XRT_TASK_CANCELLED);
    CHECK(result.failure && result.failure->replaced && result.source_id == 1);
    const XrtStringBacking *message = (const XrtStringBacking *)payload;
    CHECK(message->length == 11 && !memcmp(message->bytes,"scope error",11));
    CHECK(xr_signed_rc_read(&message->managed.references) == 1);
    xrt_native_task_release(join,1);
    CHECK(!xrt_sched_live(s) && !s->scopes);
}

/* Submission fails immediately even with a previously accepted child. */
static void scope_submit_oom(XrtScheduler *scheduler, bool has_member) {
    CHECK(!xrt_sched_live(scheduler) && !xrt_sched_frames_held(scheduler) && !scheduler->scopes);
    XrtTaskScope *scope = xrt_native_scope_open_reserved(sizeof(int64_t),1);
    const int64_t argument = 12;
    unsigned started = runs;
    if (has_member) {
        XrtTaskHandle child = xrt_native_scope_submit(scope,scalar,NULL,&argument,1,1);
        CHECK(child);
        xrt_native_task_release(child,1);
    }
    xrt_billing_owner_fail_after(scheduler->billing,0);
    CHECK(runs == started && !xrt_native_scope_body_failed(scope));
    (void)xrt_native_scope_submit(scope,scalar,NULL,&argument,1,1);
    CHECK(false);
}

static void scope_double_fault(void *context) {
    (void)context;
    XrtExecutionFailure body = {.kind=XRT_FAILURE_VALUE,.detail.value={.status=XR_XIR_VALUE_CANCELLED,.source_id=1}};
    XrtExecutionFailure cleanup = {.kind=XRT_FAILURE_VALUE, .detail.value={.status=XR_XIR_VALUE_IO, .source_id=2}};
    xrt_fatal_cleanup_take(&body, &cleanup);
}

/* A double fault belongs to the execution. It must not start another
 * join or transfer the first continuation away from an abandoned scope. */
static void scope_fatal_pending(XrtScheduler *s) {
    CHECK(!xrt_sched_live(s) && !xrt_sched_frames_held(s) && !s->scopes);
    XrtTaskScope *scope = xrt_native_scope_open_reserved(sizeof(int64_t),1);
    const int64_t argument = 12;
    unsigned started = runs;
    XrtTaskHandle child = xrt_native_scope_submit(scope,scalar,NULL,&argument,1,1);
    CHECK(child);
    xrt_native_task_release(child,1);
    CHECK(runs == started && !xrt_native_scope_body_failed(scope));
    (void)xrt_native_scope_guard(scope,scope_double_fault,NULL);
    CHECK(false);
}

static void scope_open_probe(void *context) {
    (void)context;
    (void)xrt_native_scope_open_reserved(sizeof(int64_t),1);
    CHECK(false);
}

static void scope_open_oom(XrtScheduler *scheduler, size_t fatal_at) {
    /* The warmed registry needs a promise, a group and a continuation. */
    XrtTaskScope *warm = xrt_native_scope_open_reserved(sizeof(int64_t),1);
    xrt_native_scope_drop(warm);
    for (size_t allowed = 0; allowed < 3; ++allowed) {
        xrt_billing_owner_fail_after(scheduler->billing,allowed);
        if (allowed == fatal_at) {
            XrtExecutionFailure failure = {0};
            (void)xrt_execution_task_guard(scope_open_probe,NULL,&failure);
            CHECK(false);
        }
        XrtTaskScope *empty = NULL;
        CHECK(xrt_native_scope_open_checked(sizeof(int64_t), &empty) == XRT_MANAGED_OOM && !empty);
        CHECK(!xrt_sched_live(scheduler) && !xrt_sched_frames_held(scheduler) && !scheduler->scopes);
    }
    xrt_billing_owner_fail_after(scheduler->billing,SIZE_MAX);
}

static void pipe_body_failure(void *context) {
    (void)context;
    CHECK(xrt_fail_cancel(xrt_exec_current(), 1) == XRT_STATUS_CANCEL);
}

static void scope_pending_pipe_failure(void *context) {
    const bool fail_close = *(const bool *)context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    XrtTaskScope *scope = xrt_native_scope_open_reserved(sizeof(int64_t), 1);
    int64_t reader[2] = {-1, -1}, writer[2] = {-1, -1};
    CHECK(xrt_native_pipe_open(&reader[0], &writer[0], 1));
    CHECK(xrt_native_pipe_open(&reader[1], &writer[1], 1));
    ScopeWorker worker = {0};
    CHECK(xrt_sched_promise(scheduler, &worker.input) == XRT_MANAGED_OK);
    CHECK(xrt_sched_promise(scheduler, &worker.cleanup) == XRT_MANAGED_OK);
    xrt_native_task_release(scope_worker_spawn(scheduler, scope, &worker), 1);
    CHECK(xrt_sched_drain(scheduler) == XRT_MANAGED_OK && worker.starts == 1);

    CHECK(!xrt_native_pipe_call_checked(pipe_body_failure, NULL, 1));
    CHECK(xrt_native_scope_accept_pipe_failure(scope));
    void *frame = NULL;
    XrtTaskResult result = {0};
    XrtTaskHandle join = xrt_native_scope_poll(scope, &frame, &result, 2);
    CHECK(frame && join);
    CHECK(xrt_sched_drain(scheduler) == XRT_MANAGED_OK && worker.resumes == 1 && !worker.drops);
    CHECK(xrt_sched_resolve(scheduler, worker.cleanup, (XrtTaskResult){.value=19}) == XRT_MANAGED_OK);
    CHECK(xrt_sched_await(scheduler, join, &result) == XRT_MANAGED_OK);
    CHECK(worker.cleanups == 1 && worker.drops == 1);
    CHECK(result.failure && result.failure->kind == XRT_FAILURE_VALUE && result.failure->detail.value.source_id == 1);
    xrt_native_task_frame_free(frame);
    xrt_native_task_release(worker.input, 1);
    xrt_native_task_release(worker.cleanup, 1);
    CHECK(!xrt_sched_cancel_masked(scheduler));
    xrt_sched_set_cancel_mask(scheduler, true);
    xrt_native_scope_capture_drained(scope, 2);
    CHECK(!xrt_sched_cancel_masked(scheduler));
    CHECK(!scheduler->scopes && !xrt_sched_live(scheduler));
    for (unsigned pipe = 0; pipe < 2; ++pipe) {
        xrt_native_exec_pipe_cleanup_close(reader[pipe], writer[pipe], 2);
        CHECK(xrt_exec_current()->status == XRT_STATUS_OK);
        CHECK(!xrt_native_exec_pipe_close(reader[pipe], writer[pipe], 2));
    }
    if (fail_close) {
        xrt_fatal_status(xrt_exec_current(), XR_XIR_VALUE_IO, 2);
    }
    CHECK(xrt_fail_pipe_call(1) == XRT_STATUS_CANCEL);
}

static void scope_pipe_pending_checks(void) {
    const XrtSourceLocation source[] = {{"wait.xr",7,1,1,1,1},{"close.xr",8,2,1,2,1}};
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(source,2,&locations) == XRT_LOCATION_OK);
    {
        bool fail_close = false;
        XrtExecutionFailure caught = {0};
        XrtValueRoot values = {0};
        CHECK(xrt_run_embedded_owned(locations,&caught,scope_pending_pipe_failure,&fail_close,&values) ==
            XRT_EXECUTION_FAILURE);
        CHECK(xrt_value_root_empty(&values));
        CHECK(caught.kind == XRT_FAILURE_VALUE);
        CHECK(caught.detail.value.status == XR_XIR_VALUE_CANCELLED && caught.detail.value.source_id == 1);
        xrt_execution_failure_drop(&caught);
    }
    xrt_locations_release(locations);
}

static void scope_kernel(void *context) {
    XrtScheduler *s = xrt_execution_tasks();
    scope_open_oom(s,SIZE_MAX);
    scope_owned_body_failure(s,false);
    XrtTaskScope *scope = xrt_native_scope_open(1);
    ScopeWorker worker = {.panic=context != NULL};
    CHECK(xrt_sched_promise(s,&worker.input) == XRT_MANAGED_OK);
    CHECK(xrt_sched_promise(s,&worker.cleanup) == XRT_MANAGED_OK);
    XrtTaskHandle member = scope_worker_spawn(s,scope,&worker);
    xrt_native_task_release(member,1);
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK && worker.starts == 1 && !worker.resumes);

    /* An earlier business error cancels active siblings immediately. Even a
     * new member acquired before the body leaves inherits the same request. */
    XrtTaskHandle business = xrt_native_scope_submit(scope,error,NULL,NULL,0,1);
    XrtTaskResult result = {0};
    CHECK(xrt_sched_await(s,business,&result) == XRT_MANAGED_OK && result.kind == XRT_TASK_ERROR);
    xrt_native_task_release(business,1);
    ScopeWorker late = {0};
    member = scope_worker_spawn(s,scope,&late);
    xrt_native_task_release(member,1);
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK && worker.cancellation.cancel_scope);
    XrtTaskHandle join = xrt_native_scope_leave(scope,XRT_SCOPE_MEMBER_CANCEL,worker.cancellation,1);
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK && !late.starts && worker.resumes == 1 && !worker.drops);
    bool ready = true;
    CHECK(xrt_sched_poll(s,join,&ready,&result) == XRT_MANAGED_OK && !ready);
    CHECK(xrt_sched_resolve(s,worker.input,(XrtTaskResult){.value=11}) == XRT_MANAGED_OK);
    CHECK(xrt_sched_resolve(s,worker.cleanup,(XrtTaskResult){.value=19}) == XRT_MANAGED_OK);
    CHECK(xrt_sched_await(s,join,&result) == XRT_MANAGED_OK);
    CHECK(result.kind == XRT_TASK_ERROR && result.value == 456 && result.source_id == 1);
    CHECK(worker.cleanups == 1 && worker.drops == 1 && worker.resumes == 1);
    /* A separately retained completed join keeps its own failure reference. */
    xrt_native_task_retain(join,1);
    xrt_native_scope_drop(scope);
    CHECK(xrt_sched_await(s,join,&result) == XRT_MANAGED_OK && result.kind == XRT_TASK_ERROR && result.value == 456);
    xrt_native_task_release(join,1);
    xrt_native_task_release(worker.input,1);
    xrt_native_task_release(worker.cleanup,1);
    CHECK(!xrt_sched_live(s) && !s->scopes);

    /* A pure cancellation of a member does not fail the group. The mask
     * preserves its original waiter and leaves the request for a checkpoint. */
    scope = xrt_native_scope_open(1);
    worker = (ScopeWorker){.masked=true};
    CHECK(xrt_sched_promise(s,&worker.input) == XRT_MANAGED_OK);
    CHECK(xrt_sched_promise(s,&worker.cleanup) == XRT_MANAGED_OK);
    member = scope_worker_spawn(s,scope,&worker);
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK);
    CHECK(xrt_sched_cancel(s,member,0) == XRT_MANAGED_OK);
    CHECK(xrt_sched_cancel(s,member,1) == XRT_MANAGED_OK);
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK && !worker.resumes);
    CHECK(xrt_sched_resolve(s,worker.input,(XrtTaskResult){.value=23}) == XRT_MANAGED_OK);
    CHECK(xrt_sched_resolve(s,worker.cleanup,(XrtTaskResult){.value=19}) == XRT_MANAGED_OK);
    join = xrt_native_scope_leave(scope,XRT_SCOPE_NORMAL,(XrtTaskResult){0},1);
    CHECK(xrt_sched_await(s,join,&result) == XRT_MANAGED_OK && result.kind == XRT_TASK_VALUE);
    CHECK(worker.cleanups == 1 && worker.drops == 1);
    xrt_native_task_release(member,1);
    xrt_native_task_release(worker.input,1);
    xrt_native_task_release(worker.cleanup,1);
    xrt_native_scope_drop(scope);
    CHECK(!xrt_sched_live(s) && !s->scopes);

    /* The first business error wins over a later return or body error.
     * Parent cancellation still takes precedence. */
    for (unsigned n = 0; n < 3; ++n) {
        scope = xrt_native_scope_open(1);
        member = xrt_native_scope_submit(scope,error,NULL,NULL,0,1);
        xrt_native_task_release(member,1);
        CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK);
        XrtScopeExit exit_reason = n == 0 ? XRT_SCOPE_TRANSFER : n == 1 ? XRT_SCOPE_NORMAL : XRT_SCOPE_PARENT_CANCEL;
        XrtTaskResult body = n == 1 ? (XrtTaskResult){.kind=XRT_TASK_ERROR,.value=51} : (XrtTaskResult){.value=22};
        join = xrt_native_scope_leave(scope,exit_reason,body,1);
        CHECK(xrt_sched_await(s,join,&result) == XRT_MANAGED_OK);
        if (n == 2) CHECK(result.kind == XRT_TASK_CANCELLED && result.source_id == 1);
        else CHECK(result.kind == XRT_TASK_ERROR && result.value == 456);
        xrt_native_scope_drop(scope);
        CHECK(!xrt_sched_live(s) && !s->scopes);
    }

    /* Dropping an unfinished scope from a frame still releases captured
     * owners. A GO outside that lexical scope runs independently. */
    scope = xrt_native_scope_open(1);
    OwnedArgument adopted = {0}, independent = {0};
    member = 0;
    CHECK(xrt_sched_spawn_owned(s,start_argument,&adopted,drop_argument,0,1,NULL,0,scope,&member) == XRT_MANAGED_OK);
    xrt_native_task_release(member,1);
    XrtTaskHandle outside = xrt_native_task_spawn_owned_status(start_argument,&independent,drop_argument,1,NULL,0);
    xrt_native_scope_drop(scope);
    CHECK(!adopted.started && !adopted.released);
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK);
    CHECK(!adopted.started && adopted.released == 1 && independent.started == 1 && independent.released == 1);
    xrt_native_task_release(outside,1);
    CHECK(!xrt_sched_live(s) && !s->scopes);
}

static void scope_death_trial(void *context) {
    XrtScheduler *s = xrt_execution_tasks();
    unsigned trial = *(unsigned *)context;
    if (trial < 2) scope_submit_oom(s, trial != 0);
    else if (trial < 5) scope_open_oom(s,trial - 2u);
    else if (trial < 7) scope_parked_panic(s,trial - 5u);
    else if (trial == 7) scope_owned_body_failure(s,true);
    else if (trial == 8) scope_fatal_pending(s);
    else if (trial == 9) {
        XrtTaskScope *scope = xrt_native_scope_open(1);
        (void)xrt_native_scope_status(scope, XRT_MANAGED_UNINITIALIZED, 1);
    } else {
        XrtTaskScope *scope = xrt_native_scope_open(1);
        XrtTaskHandle member = xrt_native_scope_submit(scope,fail,NULL,NULL,0,1);
        xrt_native_task_release(member,1);
        (void)xrt_sched_drain(s);
    }
    CHECK(false);
}

static void scope_deaths(const XrtLocationOwner *locations) {
    XrtExecutionFailure failure = {0};
    for (unsigned trial=0; trial<11; ++trial) {
        if (trial == 8) continue;
        const char *expected = trial < 5 ? VM_VALUE_FAILURE(3,"task.xr:4:2") :
            trial < 7 ? "[Fatal Cleanup] E0421: modulo by zero\n[Prior Cancellation]\n" :
            trial == 7 ? VM_VALUE_FAILURE(5,"unknown source") : trial == 9 ? VM_UNINITIALIZED : VM_DIV_ZERO;
        if (vm_death_enter_report(__func__, __LINE__, trial+1, "-", expected, strlen(expected),
            trial == 5 || trial == 6 ? 70 : 1, "")) {
            (void)xrt_run_embedded(locations,&failure,scope_death_trial,&trial);
            exit(2);
        }
    }
    const char *cancelled = "[Fatal Cleanup] E0420: division by zero\n[Prior Cancellation]\n";
    if (vm_death_enter_report(__func__, __LINE__, 1, "-", cancelled, strlen(cancelled), 70, "")) {
        (void)xrt_run_embedded(locations,&failure,scope_kernel,&failure);
        exit(2);
    }
    const XrtSourceLocation source[] = {{"wait.xr",7,1,1,1,1},{"close.xr",8,2,1,2,1}};
    XrtLocationOwner *where = NULL;
    CHECK(xrt_locations_create(source,2,&where) == XRT_LOCATION_OK);
    const char *double_fault = "xray: double fault in cleanup\nOriginal failure:\n"
        "[Uncaught Cancellation] at wait.xr:1:1-1:1\nCleanup failure:\n" VM_VALUE_FAILURE(10,"close.xr:2:1-2:1");
    if (vm_death_enter_report(__func__, __LINE__, 1, "-", double_fault, strlen(double_fault), 70, "")) {
        unsigned trial = 8;
        (void)xrt_run_embedded(where,&failure,scope_death_trial,&trial);
        exit(2);
    }
    if (vm_death_enter_report(__func__, __LINE__, 1, "-", double_fault, strlen(double_fault), 70, "")) {
        bool close_failed = true;
        XrtValueRoot values = {0};
        (void)xrt_run_embedded_owned(where,&failure,scope_pending_pipe_failure,&close_failed,&values);
        exit(2);
    }
    xrt_locations_release(where);
}
