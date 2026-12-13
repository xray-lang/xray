/* Run in an embedded SINGLE execution. A test controls both wakeups so it
 * can inspect the join while a cancelled member is still cleaning up. */
#include "xray_native_values.h"

typedef struct ScopeWorker {
    XrtTaskHandle input, cleanup;
    unsigned starts, resumes, cleanups, drops;
    bool masked, panic;
    XrtTaskResult cancellation;
    uint32_t *first_panic;
} ScopeWorker;

static void scope_frame_drop(void *memory) { ++((ScopeWorker *)memory)->drops; }

static XrtTaskStep scope_cleanup_done(void *memory, XrtTaskResult result) {
    ScopeWorker *worker = memory;
    CHECK(result.kind == XRT_TASK_VALUE && result.value == 19);
    ++worker->cleanups;
    if (worker->panic) {
        (void)xrt_fail_typed(xrt_exec_current(), 420,1);
        return (XrtTaskStep){.failed=true};
    }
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

/* Let two parked members publish different panics from their cancellation
 * continuations. The FIFO queue determines publication order for this test. */
static XrtTaskStep scope_raise_after_cancel(void *memory, XrtTaskResult input) {
    ScopeWorker *worker = memory;
    CHECK(input.kind == XRT_TASK_CANCELLED && input.cancel_scope);
    ++worker->resumes;
    uint32_t code = 420 + worker->resumes;
    if (!*worker->first_panic) *worker->first_panic = code;
    (void)xrt_fail_typed(xrt_exec_current(), code,1);
    return (XrtTaskStep){.failed=true};
}
static XrtTaskStep scope_wait_to_raise(void *memory, uint32_t id, const int64_t *args, uint32_t count) {
    ScopeWorker *worker = memory;
    (void)id;
    (void)args;
    CHECK(!count);
    return (XrtTaskStep){.wait_for=worker->input,.frame=worker,.drop_frame=scope_frame_drop,
        .resume=scope_raise_after_cancel};
}

static void scope_ordered_panics(XrtScheduler *s) {
    XrtTaskScope *scope = xrt_native_scope_open(1);
    XrtTaskHandle shared = 0;
    CHECK(xrt_sched_promise(s,&shared) == XRT_MANAGED_OK);
    uint32_t first_panic = 0;
    ScopeWorker a = {.input=shared,.first_panic=&first_panic};
    ScopeWorker b = {.input=shared,.resumes=1,.first_panic=&first_panic};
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
    /* Both callbacks executed. Whichever published first retains its actual
     * payload; the second must neither replace it nor escape as unobserved. */
    CHECK(a.resumes == 1 && b.resumes == 2 && a.drops == 1 && b.drops == 1);
    CHECK(result.kind == XRT_TASK_PANIC && result.failure && result.value == first_panic);
    CHECK(result.failure->detail.panic.code == first_panic);
    xrt_native_task_release(shared,1);
    xrt_native_scope_drop(scope);
    CHECK(!xrt_sched_live(s) && !s->scopes);
}

static void scope_owned_body_failure(XrtScheduler *s) {
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root,1,&frame) == XRT_MANAGED_OK);
    slot_keep(frame, 0, xrt_native_string_create("scope panic",11,1));
    XrtExecutionFailure body = {.kind=XRT_FAILURE_MESSAGE_PANIC,.detail.message={.code=434,.source_id=1}};
    CHECK(xrt_managed_slot_take(frame,0,&body.detail.message.message) == XRT_MANAGED_OK);
    CHECK(xrt_managed_frame_leave(root,frame) == XRT_MANAGED_OK);
    XrtTaskScope *scope = xrt_native_scope_open(1);
    XrtTaskResult panic = {.kind=XRT_TASK_PANIC,.value=434,.source_id=1,.failure=&body};
    /* A failed copy leaves the scope open and the payload with the caller.
     * Check the lock before any execution landing can unwind it. */
    XrtManagedHeader *payload = body.detail.message.message;
    uint32_t depth = xrt_sched_lock_depth(s);
    int32_t refs = atomic_exchange(&payload->references, INT32_MAX);
    CHECK(!xrt_native_scope_leave(scope, XRT_SCOPE_NORMAL, panic, 1));
    CHECK(atomic_exchange(&payload->references, refs) == INT32_MAX);
    CHECK(xrt_sched_lock_depth(s) == depth && xrt_exec_current()->status == XRT_STATUS_FATAL);
    XrtExecutionFailure refused = {0};
    xrt_exec_take(xrt_exec_current(), &refused);
    CHECK(refused.kind == XRT_FAILURE_VALUE && refused.detail.value.status == XR_XIR_VALUE_REFCOUNT_LIMIT &&
        refused.detail.value.source_id == 1);
    xrt_execution_failure_drop(&refused);
    XrtTaskHandle join = xrt_native_scope_leave(scope, XRT_SCOPE_NORMAL, panic, 1);
    CHECK(join && xrt_exec_current()->status == XRT_STATUS_OK);
    xrt_execution_failure_drop(&body);
    xrt_native_task_retain(join,1);
    xrt_native_scope_drop(scope);
    XrtTaskResult result;
    CHECK(xrt_sched_await(s,join,&result) == XRT_MANAGED_OK && result.kind == XRT_TASK_PANIC);
    CHECK(result.failure && result.failure->kind == XRT_FAILURE_MESSAGE_PANIC && result.source_id == 1);
    const XrtStringBacking *message = (const XrtStringBacking *)result.failure->detail.message.message;
    CHECK(message && message->length == 11 && !memcmp(message->bytes,"scope panic",11));
    CHECK(xr_signed_rc_read(&message->managed.references) == 1);
    xrt_native_task_release(join,1);
    CHECK(!xrt_sched_live(s) && !s->scopes);
}

/* Deny all further allocations after the first accepted child. Both a
 * synchronous failure (no children) and a parked drain retain the same OOM. */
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
    CHECK(!xrt_native_scope_submit(scope,scalar,NULL,&argument,1,1));
    CHECK(!xrt_native_scope_submit(scope,scalar,NULL,&argument,1,1));
    CHECK(xrt_native_scope_body_failed(scope) && xrt_exec_current()->status == XRT_STATUS_OK);
    CHECK(!xrt_native_scope_status(scope, XRT_MANAGED_UNINITIALIZED, 1));
    XrtTaskResult result = {0};
    void *frame = NULL;
    XrtTaskHandle join = xrt_native_scope_poll(scope,&frame,&result,1);
    CHECK(!!join == has_member && !!frame == has_member);
    if (join) {
        CHECK(xrt_sched_await(scheduler,join,&result) == XRT_MANAGED_OK);
        xrt_native_task_frame_free(frame);
    }
    CHECK(result.kind == XRT_TASK_PANIC && result.source_id == 1);
    XrtExecutionFailure caught = {0};
    CHECK(xrt_native_scope_finish_status(scope, result, 1) == XRT_STATUS_FATAL);
    xrt_exec_take(xrt_exec_current(), &caught);
    CHECK(caught.kind == XRT_FAILURE_VALUE && caught.detail.value.source_id == 1 &&
        caught.detail.value.status == XR_XIR_VALUE_OOM);
    xrt_execution_failure_drop(&caught);
    CHECK(runs == started && !xrt_sched_live(scheduler) && !xrt_sched_frames_held(scheduler) && !scheduler->scopes);
    xrt_billing_owner_fail_after(scheduler->billing,SIZE_MAX);
}

static void scope_double_fault(void *context) {
    (void)context;
    XrtExecutionFailure body = {.kind=XRT_FAILURE_TYPED_PANIC, .detail.panic={.code=420, .source_id=1}};
    XrtExecutionFailure cleanup = {.kind=XRT_FAILURE_VALUE, .detail.value={.status=XR_XIR_VALUE_IO, .source_id=2}};
    CHECK(xrt_fail_cleanup_take(&body, &cleanup) == XRT_STATUS_FATAL);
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
    CHECK(!xrt_native_scope_guard(scope,scope_double_fault,NULL));
    CHECK(!xrt_native_scope_body_failed(scope) && xrt_exec_current()->status == XRT_STATUS_FATAL);
    XrtTaskResult result = {.value=19};
    void *frame = NULL;
    CHECK(!xrt_native_scope_poll(scope,&frame,&result,1) && !frame && result.value == 19);
    xrt_native_scope_drop(scope);
    XrtExecutionFailure caught = {0};
    xrt_exec_take(xrt_exec_current(), &caught);
    CHECK(caught.kind == XRT_FAILURE_CLEANUP_DOUBLE && caught.original_kind == XRT_FAILURE_TYPED_PANIC &&
        caught.detail.panic.code == 420 && caught.cleanup.kind == XRT_FAILURE_VALUE &&
        caught.cleanup.detail.value.status == XR_XIR_VALUE_IO && caught.cleanup.detail.value.source_id == 2);
    xrt_execution_failure_drop(&caught);
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK);
    CHECK(runs == started && !xrt_sched_live(s) && !xrt_sched_frames_held(s) && !s->scopes);
}

static void scope_open_probe(void *context) {
    (void)context;
    CHECK(!xrt_native_scope_open_reserved(sizeof(int64_t),1));
    CHECK(xrt_exec_current()->status == XRT_STATUS_FATAL);
}

static void scope_open_oom(XrtScheduler *scheduler) {
    /* The warmed registry needs a promise, a group and a continuation. */
    for (size_t allowed = 0; allowed < 3; ++allowed) {
        xrt_billing_owner_fail_after(scheduler->billing,allowed);
        XrtExecutionFailure failure = {0};
        CHECK(!xrt_execution_task_guard(scope_open_probe,NULL,&failure));
        CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_OOM &&
            failure.detail.value.source_id == 1);
        xrt_execution_failure_drop(&failure);
        CHECK(!xrt_sched_live(scheduler) && !xrt_sched_frames_held(scheduler) && !scheduler->scopes);
    }
    xrt_billing_owner_fail_after(scheduler->billing,SIZE_MAX);
}

static void pipe_body_failure(void *context) {
    (void)context;
    CHECK(xrt_fail_status(xrt_exec_current(), XR_XIR_VALUE_OOM, 1) == XRT_STATUS_FATAL);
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
        CHECK(xrt_native_exec_pipe_cleanup_close(reader[pipe], writer[pipe], 2) == XRT_STATUS_OK);
        CHECK(!xrt_native_exec_pipe_close(reader[pipe], writer[pipe], 2));
    }
    if (fail_close) CHECK(xrt_execution_pipe_cleanup_failure(XR_XIR_VALUE_IO, 2) == XRT_STATUS_FATAL);
    else CHECK(xrt_fail_pipe_call(1) == XRT_STATUS_FATAL);
}

static void scope_pipe_pending_checks(void) {
    const XrtSourceLocation source[] = {{"wait.xr",7,1,1,1,1},{"close.xr",8,2,1,2,1}};
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(source,2,&locations) == XRT_LOCATION_OK);
    for (unsigned mode = 0; mode < 2; ++mode) {
        bool fail_close = mode != 0;
        XrtExecutionFailure caught = {0};
        XrtValueRoot values = {0};
        CHECK(xrt_run_embedded_owned(locations,&caught,scope_pending_pipe_failure,&fail_close,&values) ==
            XRT_EXECUTION_FAILURE);
        CHECK(xrt_value_root_empty(&values));
        CHECK(caught.kind == (fail_close ? XRT_FAILURE_CLEANUP_DOUBLE : XRT_FAILURE_VALUE));
        CHECK(caught.detail.value.status == XR_XIR_VALUE_OOM && caught.detail.value.source_id == 1);
        if (fail_close) {
            CHECK(caught.original_kind == XRT_FAILURE_VALUE && caught.cleanup.kind == XRT_FAILURE_VALUE);
            CHECK(caught.cleanup.detail.value.status == XR_XIR_VALUE_IO && caught.cleanup.detail.value.source_id == 2);
        }
        xrt_execution_failure_drop(&caught);
    }
    xrt_locations_release(locations);
}

static void scope_kernel(void *context) {
    (void)context;
    XrtScheduler *s = xrt_execution_tasks();
    scope_submit_oom(s,false);
    scope_submit_oom(s,true);
    scope_fatal_pending(s);
    scope_open_oom(s);
    scope_owned_body_failure(s);
    scope_ordered_panics(s);
    XrtTaskScope *scope = xrt_native_scope_open(1);
    ScopeWorker worker = {.panic=true};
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
    CHECK(result.kind == XRT_TASK_PANIC && result.value == 420 && result.source_id == 1 && result.failure);
    CHECK(worker.cleanups == 1 && worker.drops == 1 && worker.resumes == 1);
    /* A separately retained completed join keeps its own failure reference. */
    xrt_native_task_retain(join,1);
    xrt_native_scope_drop(scope);
    CHECK(xrt_sched_await(s,join,&result) == XRT_MANAGED_OK && result.failure->detail.panic.code == 420);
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

    /* An already-published child panic overrides a later return or body
     * error, but an actual parent cancellation dominates the group. */
    for (unsigned n = 0; n < 3; ++n) {
        scope = xrt_native_scope_open(1);
        member = xrt_native_scope_submit(scope,fail,NULL,NULL,0,1);
        xrt_native_task_release(member,1);
        CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK);
        XrtScopeExit exit_reason = n == 0 ? XRT_SCOPE_TRANSFER : n == 1 ? XRT_SCOPE_NORMAL : XRT_SCOPE_PARENT_CANCEL;
        XrtTaskResult body = n == 1 ? (XrtTaskResult){.kind=XRT_TASK_ERROR,.value=51} : (XrtTaskResult){.value=22};
        join = xrt_native_scope_leave(scope,exit_reason,body,1);
        CHECK(xrt_sched_await(s,join,&result) == XRT_MANAGED_OK);
        if (n == 2) CHECK(result.kind == XRT_TASK_CANCELLED && result.source_id == 1);
        else CHECK(result.kind == XRT_TASK_PANIC && result.value == 420);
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
