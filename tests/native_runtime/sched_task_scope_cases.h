/* Run in an embedded SINGLE execution. A test controls both wakeups so it
 * can inspect the join while a cancelled member is still cleaning up. */
#include "xray_native_values.h"
#include "shared/xr_value_format_core.h"

typedef struct ScopeWorker {
    XrtTaskHandle input, cleanup;
    unsigned starts, resumes, cleanups, drops;
    bool masked, panic, fails;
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
    CHECK(input.kind == XRT_TASK_CANCELLED);
    if (worker->panic) xrt_fatal_typed(xrt_exec_current(), 421,1);
    if (worker->fails) input = (XrtTaskResult){.kind=XRT_TASK_ERROR,.value=457,.source_id=1};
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
    XrtTaskScope *scope = xrt_native_scope_open_reserved(0,1);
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
    XrtTaskScope *scope = xrt_native_scope_open_reserved(0,1);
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
    const XrtErrorClassPlans plans = {&image, NULL, xrt_native_error_sum_plan};
    CHECK(xrt_fail_worker_error(exec,&image,metadata,sizeof(metadata),&payload,sizeof(payload),&plans) == XRT_STATUS_ERROR);
    CHECK(!saturate && xr_signed_rc_read(&payload->references) == 2);
    XrtExecutionFailure body = {0};
    xrt_exec_take(exec,&body);
    CHECK(body.kind == XRT_FAILURE_UNCAUGHT_ERROR);
    xrt_managed_drop(payload);
    uint32_t depth = xrt_sched_lock_depth(s);
    XrtTaskHandle join = xrt_native_scope_leave(scope, XRT_SCOPE_NORMAL, xrt_task_failure_result(&body), 1);
    CHECK(join && xrt_exec_current()->status == XRT_STATUS_OK && xrt_sched_lock_depth(s) == depth);
    xrt_execution_failure_drop(&body);
    CHECK(xrt_sched_retain(s,join) == XRT_MANAGED_OK);
    xrt_native_scope_drop(scope);
    XrtTaskResult result;
    CHECK(xrt_sched_await(s,join,&result) == XRT_MANAGED_OK && result.kind == XRT_TASK_ERROR);
    CHECK(result.failure && result.failure->kind == XRT_FAILURE_UNCAUGHT_ERROR);
    const XrtStringBacking *message = (const XrtStringBacking *)payload;
    CHECK(message->length == 11 && !memcmp(message->bytes,"scope error",11));
    CHECK(xr_signed_rc_read(&message->managed.references) == -1);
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
        XrtTaskHandle child = xrt_native_scope_submit(scope,scalar,NULL,&argument,1,1,NULL,0);
        CHECK(child);
        xrt_native_task_release(child,1);
    }
    xrt_billing_owner_fail_after(scheduler->billing,0);
    CHECK(runs == started);
    (void)xrt_native_scope_submit(scope,scalar,NULL,&argument,1,1,NULL,0);
    CHECK(false);
}

/* A double fault belongs to the execution. It must not start another
 * join or transfer the first continuation away from an abandoned scope. */
static void scope_fatal_pending(XrtScheduler *s) {
    CHECK(!xrt_sched_live(s) && !xrt_sched_frames_held(s) && !s->scopes);
    XrtTaskScope *scope = xrt_native_scope_open_reserved(sizeof(int64_t),1);
    const int64_t argument = 12;
    unsigned started = runs;
    XrtTaskHandle child = xrt_native_scope_submit(scope,scalar,NULL,&argument,1,1,NULL,0);
    CHECK(child);
    xrt_native_task_release(child,1);
    CHECK(runs == started);
    XrtExecutionFailure body = {.kind=XRT_FAILURE_VALUE,.detail.value={.status=XR_XIR_VALUE_CANCELLED,.source_id=1}};
    XrtExecutionFailure cleanup = {.kind=XRT_FAILURE_VALUE, .detail.value={.status=XR_XIR_VALUE_IO, .source_id=2}};
    xrt_fatal_cleanup_take(&body, &cleanup);
}

/* The warmed registry needs a promise, a group and a continuation. */
static void scope_open_oom(XrtScheduler *scheduler, size_t allowed) {
    xrt_native_scope_drop(xrt_native_scope_open_reserved(sizeof(int64_t),1));
    xrt_billing_owner_fail_after(scheduler->billing,allowed);
    (void)xrt_native_scope_open_reserved(sizeof(int64_t),1);
}

/* Waits for a join as compiled code does, without leaving the root's step.
 * FRAME is what an earlier poll of the scope took. */
static XrtTaskResult scope_join_from(XrtScheduler *s, XrtTaskScope *scope, XrtScopeExit reason, void *frame) {
    XrtTaskResult result = {0};
    XrtTaskHandle join = xrt_native_scope_poll(scope,reason,&frame,&result,1);
    CHECK(!join || frame);
    if (join) CHECK(xrt_sched_await(s,join,&result) == XRT_MANAGED_OK);
    xrt_native_task_frame_free(frame);
    return result;
}
static XrtTaskResult scope_join(XrtScheduler *s, XrtTaskScope *scope, XrtScopeExit reason) {
    return scope_join_from(s,scope,reason,NULL);
}
static XrtTaskHandle scope_parked_member(XrtScheduler *s, XrtTaskScope *scope, ScopeWorker *worker) {
    XrtTaskHandle member = 0;
    CHECK(xrt_sched_promise(s,&worker->input) == XRT_MANAGED_OK);
    CHECK(xrt_sched_spawn_at(s,scope_wait_to_raise,worker,0,NULL,0,0,NULL,0,scope,&member) == XRT_MANAGED_OK);
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK);
    return member;
}
static bool scope_cancelled(XrtScheduler *s, XrtTaskHandle member, XrtTaskResult *result) {
    return xrt_sched_await(s,member,result) == XRT_MANAGED_OK && result->kind == XRT_TASK_CANCELLED;
}

/* Reaches the end of the body and polls the join as compiled code does. */
static void *scope_wait_begins(XrtScheduler *s, XrtTaskScope *scope, bool ready) {
    void *frame = NULL;
    XrtTaskResult result = {0};
    XrtTaskHandle join = xrt_native_scope_poll(scope,XRT_SCOPE_NORMAL,&frame,&result,1);
    CHECK(!join == ready && !frame == ready && !xrt_sched_cancel_masked(s));
    return frame;
}

static void scope_exits(void *unused) {
    (void)unused;
    XrtScheduler *s = xrt_execution_tasks();
    XrtExec *exec = xrt_exec_current();
    XrtTaskResult result = {0};

    /* An early exit cancels what still runs, waits for it and then goes on.
     * Ending the scope restores the mask of the code around it. */
    XrtTaskScope *scope = xrt_native_scope_open_reserved(sizeof(int64_t),1);
    ScopeWorker worker = {0};
    XrtTaskHandle member = scope_parked_member(s,scope,&worker);
    result = scope_join(s,scope,XRT_SCOPE_TRANSFER);
    CHECK(result.kind == XRT_TASK_VALUE && worker.drops == 1);
    CHECK(!xrt_native_task_mask_cleanup());
    CHECK(xrt_native_scope_finish_status(scope,result,1) == XRT_STATUS_OK && !xrt_native_task_cancel_masked());
    CHECK(scope_cancelled(s,member,&result));
    xrt_native_task_release(member,1);
    xrt_native_task_release(worker.input,1);
    CHECK(!xrt_sched_live(s) && !s->scopes);

    /* A failed member makes the scope cancel the sibling its body awaits.
     * That cancellation passes an inner scope and ends at its own. */
    scope = xrt_native_scope_open_reserved(sizeof(int64_t),1);
    worker = (ScopeWorker){0};
    member = scope_parked_member(s,scope,&worker);
    XrtTaskScope *inner = xrt_native_scope_open_reserved(sizeof(int64_t),1);
    ScopeWorker nested = {0};
    XrtTaskHandle nested_member = scope_parked_member(s,inner,&nested);
    xrt_native_task_release(xrt_native_scope_submit(scope,error,NULL,NULL,0,1,NULL,0),1);
    CHECK(scope_cancelled(s,member,&result));
    CHECK(xrt_native_task_result_status(result,1) == XRT_STATUS_CANCEL && xrt_unwind_begin(exec));
    CHECK(!nested.drops && scope_join(s,inner,XRT_SCOPE_PARENT_CANCEL).kind == XRT_TASK_CANCELLED && nested.drops == 1);
    CHECK(xrt_native_scope_unwinds(inner) && exec->unwinding && exec->status == XRT_STATUS_OK);
    CHECK(scope_cancelled(s,nested_member,&result));
    result = scope_join(s,scope,XRT_SCOPE_PARENT_CANCEL);
    CHECK(result.kind == XRT_TASK_ERROR && result.value == 456);
    CHECK(!xrt_native_scope_unwinds(scope) && !exec->unwinding);
    CHECK(xrt_native_scope_finish_status(scope,result,1) == XRT_STATUS_OK);
    xrt_native_task_release(member,1);
    xrt_native_task_release(nested_member,1);
    xrt_native_task_release(worker.input,1);
    xrt_native_task_release(nested.input,1);
    CHECK(!xrt_sched_live(s) && !s->scopes);

    /* A cancellation that comes before any error goes on outwards. An error
     * that a member ends with on being stopped does not replace it. The wait
     * at the end of the body may have begun, and may even be over. */
    for (unsigned n = 0; n < 3; ++n) {
        scope = xrt_native_scope_open_reserved(sizeof(int64_t),1);
        worker = (ScopeWorker){.fails=true};
        member = n < 2 ? scope_parked_member(s,scope,&worker) : 0;
        void *frame = n ? scope_wait_begins(s,scope,n == 2) : NULL;
        CHECK(xrt_fail_cancel(exec,1) == XRT_STATUS_CANCEL && xrt_unwind_begin(exec));
        CHECK(scope_join_from(s,scope,XRT_SCOPE_PARENT_CANCEL,frame).kind == (n == 2 ? XRT_TASK_VALUE : XRT_TASK_CANCELLED));
        CHECK(xrt_native_scope_unwinds(scope) && exec->status == XRT_STATUS_OK);
        xrt_unwind_end(exec);
        XrtExecutionFailure pending = {0};
        CHECK(exec->status == XRT_STATUS_CANCEL && !exec->unwinding);
        xrt_exec_take(exec,&pending);
        CHECK(pending.kind == XRT_FAILURE_VALUE && pending.detail.value.source_id == 1);
        xrt_execution_failure_drop(&pending);
        if (member) {
            CHECK(xrt_sched_await(s,member,&result) == XRT_MANAGED_OK && result.kind == XRT_TASK_ERROR);
            CHECK(worker.drops == 1);
            xrt_native_task_release(member,1);
            xrt_native_task_release(worker.input,1);
        }
        CHECK(!xrt_sched_live(s) && !s->scopes);
    }

    /* An error that came first is the reason the scope ends, even when the
     * cancellation then arrives in the body or in the wait at its end. */
    for (unsigned n = 0; n < 3; ++n) {
        scope = xrt_native_scope_open_reserved(sizeof(int64_t),1);
        worker = (ScopeWorker){0};
        member = scope_parked_member(s,scope,&worker);
        xrt_native_task_release(xrt_native_scope_submit(scope,error,NULL,NULL,0,1,NULL,0),1);
        void *frame = n == 2 ? scope_wait_begins(s,scope,false) : NULL;
        CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK);
        if (n == 1) (void)scope_wait_begins(s,scope,true);
        CHECK(xrt_fail_cancel(exec,1) == XRT_STATUS_CANCEL && xrt_unwind_begin(exec));
        result = scope_join_from(s,scope,XRT_SCOPE_PARENT_CANCEL,frame);
        CHECK(result.kind == XRT_TASK_ERROR && result.value == 456);
        CHECK(!xrt_native_scope_unwinds(scope) && !exec->unwinding && exec->status == XRT_STATUS_OK);
        CHECK(xrt_native_scope_finish_status(scope,result,1) == XRT_STATUS_OK);
        xrt_native_task_release(member,1);
        xrt_native_task_release(worker.input,1);
        CHECK(!xrt_sched_live(s) && !s->scopes);
    }
}

/* A task whose body awaits one member while a second one fails and a third
 * one takes time to stop. */
typedef struct ScopeBody {
    XrtTaskScope *scope;
    ScopeWorker awaited, failing, slow;
    XrtTaskHandle member;
    bool cancelled; /* the parent cancels the wait for the member itself */
    unsigned joins, drops;
} ScopeBody;

static void scope_body_drop(void *memory) { ++((ScopeBody *)memory)->drops; }

static XrtTaskStep scope_late_error(void *memory, XrtTaskResult input) {
    (void)memory;
    return (XrtTaskStep){.result=input.kind == XRT_TASK_CANCELLED ? input :
        (XrtTaskResult){.kind=XRT_TASK_ERROR,.value=456,.source_id=1}};
}
static XrtTaskStep scope_wait_to_fail(void *memory, uint32_t id, const int64_t *args, uint32_t count) {
    ScopeWorker *worker = memory;
    (void)id;
    (void)args;
    CHECK(!count);
    return (XrtTaskStep){.wait_for=worker->input,.frame=worker,.drop_frame=scope_frame_drop,.resume=scope_late_error};
}

static XrtTaskStep scope_body_joined(void *memory, XrtTaskResult result) {
    ScopeBody *body = memory;
    XrtExec *exec = xrt_exec_current();
    ++body->joins;
    CHECK(exec->unwinding && exec->status == XRT_STATUS_OK && xrt_native_task_cancel_masked());
    if (body->cancelled) {
        CHECK(xrt_native_scope_unwinds(body->scope));
        xrt_unwind_end(exec);
    } else {
        CHECK(!xrt_native_scope_unwinds(body->scope) && !exec->unwinding);
        CHECK(result.kind == XRT_TASK_ERROR && result.value == 456);
        CHECK(!xrt_native_scope_finish_status(body->scope,result,1) && !xrt_native_task_cancel_masked());
        /* The parent's request arrived during the masked wait. */
        CHECK(xrt_native_task_checkpoint_status(1) == XRT_STATUS_CANCEL);
    }
    return (XrtTaskStep){.failed=true};
}
static XrtTaskStep scope_body_unwind(void *memory, XrtTaskResult dependency) {
    ScopeBody *body = memory;
    CHECK(dependency.kind == XRT_TASK_CANCELLED);
    CHECK(xrt_native_task_result_status(dependency,1) == XRT_STATUS_CANCEL && xrt_unwind_begin(xrt_exec_current()));
    void *frame = NULL;
    XrtTaskResult result = {0};
    XrtTaskHandle join = xrt_native_scope_poll(body->scope,XRT_SCOPE_PARENT_CANCEL,&frame,&result,1);
    CHECK(join && frame);
    xrt_native_task_frame_free(frame);
    return (XrtTaskStep){.wait_for=join,.frame=body,.drop_frame=scope_body_drop,.resume=scope_body_joined,
        .cancel_masked=true};
}
static XrtTaskStep scope_body_start(void *memory, uint32_t id, const int64_t *args, uint32_t count) {
    ScopeBody *body = memory;
    XrtScheduler *s = xrt_execution_tasks();
    XrtTaskHandle other = 0;
    (void)id;
    (void)args;
    CHECK(!count);
    body->scope = xrt_native_scope_open_reserved(sizeof(int64_t),1);
    CHECK(xrt_sched_spawn_at(s,scope_wait_to_raise,&body->awaited,0,NULL,0,0,NULL,0,body->scope,&body->member) ==
        XRT_MANAGED_OK);
    CHECK(xrt_sched_spawn_at(s,scope_wait_to_fail,&body->failing,0,NULL,0,0,NULL,0,body->scope,&other) == XRT_MANAGED_OK);
    xrt_native_task_release(other,1);
    xrt_native_task_release(scope_worker_spawn(s,body->scope,&body->slow),1);
    return (XrtTaskStep){.wait_for=body->member,.frame=body,.drop_frame=scope_body_drop,.resume=scope_body_unwind};
}

static void scope_unwinding_task(void *parent) {
    XrtScheduler *s = xrt_execution_tasks();
    ScopeBody body = {.cancelled=parent != NULL};
    XrtTaskHandle *inputs[] = {&body.awaited.input,&body.failing.input,&body.slow.input,&body.slow.cleanup};
    for (unsigned i = 0; i < 4; ++i) CHECK(xrt_sched_promise(s,inputs[i]) == XRT_MANAGED_OK);
    XrtTaskHandle task = 0;
    CHECK(xrt_sched_spawn(s,scope_body_start,&body,0,NULL,0,&task) == XRT_MANAGED_OK);
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK && body.slow.starts == 1 && !body.slow.resumes);
    if (!body.cancelled) {
        CHECK(xrt_sched_resolve(s,body.failing.input,(XrtTaskResult){.value=1}) == XRT_MANAGED_OK);
        CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK);
    }
    CHECK(xrt_sched_cancel(s,task,1) == XRT_MANAGED_OK && xrt_sched_drain(s) == XRT_MANAGED_OK);
    CHECK(body.slow.resumes == 1 && !body.joins);
    CHECK(xrt_sched_resolve(s,body.slow.cleanup,(XrtTaskResult){.value=19}) == XRT_MANAGED_OK);
    XrtTaskResult result = {0};
    CHECK(xrt_sched_await(s,task,&result) == XRT_MANAGED_OK && result.kind == XRT_TASK_CANCELLED);
    CHECK(result.source_id == 1 && body.joins == 1 && body.drops == 1);
    xrt_native_task_release(task,1);
    xrt_native_task_release(body.member,1);
    for (unsigned i = 0; i < 4; ++i) xrt_native_task_release(*inputs[i],1);
    CHECK(!xrt_sched_live(s) && !s->scopes);
}

static void scope_kernel(void *context) {
    XrtScheduler *s = xrt_execution_tasks();
    scope_owned_body_failure(s,false);
    XrtTaskScope *scope = xrt_native_scope_open_reserved(0,1);
    ScopeWorker worker = {.panic=context != NULL};
    CHECK(xrt_sched_promise(s,&worker.input) == XRT_MANAGED_OK);
    CHECK(xrt_sched_promise(s,&worker.cleanup) == XRT_MANAGED_OK);
    XrtTaskHandle member = scope_worker_spawn(s,scope,&worker);
    xrt_native_task_release(member,1);
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK && worker.starts == 1 && !worker.resumes);

    /* An earlier business error cancels active siblings immediately. Even a
     * new member acquired before the body leaves inherits the same request. */
    XrtTaskHandle business = xrt_native_scope_submit(scope,error,NULL,NULL,0,1,NULL,0);
    XrtTaskResult result = {0};
    CHECK(xrt_sched_await(s,business,&result) == XRT_MANAGED_OK && result.kind == XRT_TASK_ERROR);
    xrt_native_task_release(business,1);
    ScopeWorker late = {0};
    member = scope_worker_spawn(s,scope,&late);
    xrt_native_task_release(member,1);
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK && worker.cancellation.kind == XRT_TASK_CANCELLED);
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
    CHECK(xrt_sched_retain(s,join) == XRT_MANAGED_OK);
    xrt_native_scope_drop(scope);
    CHECK(xrt_sched_await(s,join,&result) == XRT_MANAGED_OK && result.kind == XRT_TASK_ERROR && result.value == 456);
    xrt_native_task_release(join,1);
    xrt_native_task_release(worker.input,1);
    xrt_native_task_release(worker.cleanup,1);
    CHECK(!xrt_sched_live(s) && !s->scopes);

    /* A pure cancellation of a member does not fail the group. The mask
     * preserves its original waiter and leaves the request for a checkpoint. */
    scope = xrt_native_scope_open_reserved(0,1);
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

    /* The first business error wins over a later return, body error or
     * cancellation. */
    for (unsigned n = 0; n < 3; ++n) {
        scope = xrt_native_scope_open_reserved(0,1);
        member = xrt_native_scope_submit(scope,error,NULL,NULL,0,1,NULL,0);
        xrt_native_task_release(member,1);
        CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK);
        XrtScopeExit exit_reason = n == 0 ? XRT_SCOPE_TRANSFER : n == 1 ? XRT_SCOPE_NORMAL : XRT_SCOPE_PARENT_CANCEL;
        XrtTaskResult body = n == 1 ? (XrtTaskResult){.kind=XRT_TASK_ERROR,.value=51} : (XrtTaskResult){.value=22};
        join = xrt_native_scope_leave(scope,exit_reason,body,1);
        CHECK(xrt_sched_await(s,join,&result) == XRT_MANAGED_OK);
        CHECK(result.kind == XRT_TASK_ERROR && result.value == 456);
        xrt_native_scope_drop(scope);
        CHECK(!xrt_sched_live(s) && !s->scopes);
    }

    /* Dropping an unfinished scope from a frame still releases captured
     * owners. A GO outside that lexical scope runs independently. */
    scope = xrt_native_scope_open_reserved(0,1);
    OwnedArgument adopted = {0}, independent = {0};
    member = 0;
    CHECK(xrt_sched_spawn_owned(s,start_argument,&adopted,drop_argument,0,1,NULL,0,scope,&member) == XRT_MANAGED_OK);
    xrt_native_task_release(member,1);
    XrtTaskHandle outside = spawn_owned(start_argument,&independent,drop_argument);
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
    else {
        XrtTaskScope *scope = xrt_native_scope_open_reserved(0,1);
        XrtTaskHandle member = xrt_native_scope_submit(scope,fail,NULL,NULL,0,1,NULL,0);
        xrt_native_task_release(member,1);
        (void)xrt_sched_drain(s);
    }
    CHECK(false);
}

static void scope_deaths(const XrtLocationOwner *locations) {
    XrtExecutionFailure failure = {0};
    for (unsigned trial=0; trial<10; ++trial) {
        if (trial == 8) continue;
        const char *expected = trial < 5 ? VM_VALUE_FAILURE(3,"task.xr:4:2") :
            trial < 7 ? "[Fatal Cleanup] E0421: modulo by zero\n[Prior Cancellation]\n" :
            trial == 7 ? VM_VALUE_FAILURE(5,"unknown source") : VM_DIV_ZERO;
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
    xrt_locations_release(where);
}
