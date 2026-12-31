/* Isolated scalar tasks on several workers: overlap, cancellation and release prior to settlement.
 * The two party handshake distinguishes actual overlapping execution from
 * sequential completion on a single thread. */
#include "os/os_time.h"
#include "os/os_thread.h"
#include <stdatomic.h>

static atomic_uint scalar_arrivals;
static XR_THREAD_LOCAL unsigned scalar_thread_marker;
static const void *scalar_thread_markers[2];

static XrtTaskResult scalar_meet(const int64_t *args,uint32_t count) {
    CHECK(count==1 && args[0]>=0 && args[0]<2);
    unsigned index=(unsigned)args[0];
    scalar_thread_markers[index]=&scalar_thread_marker;
    atomic_fetch_or(&scalar_arrivals,1u<<index);
    uint64_t start=xr_time_monotonic_ns();
    while (atomic_load(&scalar_arrivals)!=3u) {
        CHECK(xr_time_monotonic_ns()-start<UINT64_C(60000000000));
        xr_thread_yield();
    }
    return (XrtTaskResult){.value=30+(int64_t)index};
}
/* 1 while it holds its runner, 2 once released. */
static atomic_uint scalar_hold_state;
static XrtTaskResult scalar_hold_runner(const int64_t *args,uint32_t count) {
    (void)args;
    CHECK(count==1);
    atomic_store(&scalar_hold_state,1u);
    uint64_t start=xr_time_monotonic_ns();
    while (atomic_load(&scalar_hold_state)!=2u) CHECK(xr_time_monotonic_ns()-start<UINT64_C(60000000000));
    return (XrtTaskResult){.value=2};
}
static XrtTaskResult scalar_constant(const int64_t *args,uint32_t count) {
    CHECK(count==1);
    return (XrtTaskResult){.value=args[0]};
}
static void scalar_handoff(void *unused) {
    (void)unused;
    XrtScheduler *s=xrt_execution_tasks();
    s->requested_workers=2;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    int64_t zero=0,one=1;
    for (unsigned round=0;round<8;++round) {
        atomic_store(&scalar_arrivals,0);
        XrtTaskHandle a=xrt_native_task_spawn_scalar_status(scalar_meet,&zero,1,1,NULL,0);
        XrtTaskHandle b=xrt_native_task_spawn_scalar_status(scalar_meet,&one,1,1,NULL,0);
        if (round&1) CHECK(xrt_sched_release(s,a)==XRT_MANAGED_OK);
        XrtTaskResult result={0};
        CHECK(xrt_sched_await(s,b,&result)==XRT_MANAGED_OK && result.value==31);
        if (!(round&1)) {
            CHECK(xrt_sched_await(s,a,&result)==XRT_MANAGED_OK && result.value==30);
            CHECK(xrt_sched_release(s,a)==XRT_MANAGED_OK);
        }
        CHECK(xrt_sched_release(s,b)==XRT_MANAGED_OK);
        CHECK(xrt_sched_drain(s)==XRT_MANAGED_OK && sched_settles(s));
        CHECK(scalar_thread_markers[0]!=scalar_thread_markers[1]);
    }
    /* No runner claims a between its spawn and its cancellation: the other
     * runner is held, and this thread runs no task meanwhile. */
    atomic_store(&scalar_hold_state,0u);
    XrtTaskHandle hold=xrt_native_task_spawn_scalar_status(scalar_hold_runner,&zero,1,1,NULL,0);
    while (atomic_load(&scalar_hold_state)!=1u) xr_thread_yield();
    xrt_sched_lock(s);
    XrtTaskHandle a=xrt_native_task_spawn_scalar_status(scalar_constant,&zero,1,1,NULL,0);
    CHECK(xrt_sched_cancel(s,a,1)==XRT_MANAGED_OK);
    xrt_sched_unlock(s);
    atomic_store(&scalar_hold_state,2u);
    XrtTaskHandle b=xrt_native_task_spawn_scalar_status(scalar_constant,&one,1,1,NULL,0);
    XrtTaskResult result={0};
    CHECK(xrt_sched_await(s,a,&result)==XRT_MANAGED_OK && result.kind==XRT_TASK_CANCELLED);
    CHECK(xrt_sched_await(s,b,&result)==XRT_MANAGED_OK && result.value==1);
    CHECK(xrt_sched_await(s,hold,&result)==XRT_MANAGED_OK && result.value==2);
    CHECK(xrt_sched_release(s,a)==XRT_MANAGED_OK && xrt_sched_release(s,b)==XRT_MANAGED_OK);
    CHECK(xrt_sched_release(s,hold)==XRT_MANAGED_OK);
}

static void scalar_scope_handoff(void *unused) {
    (void)unused;
    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = 2;
    CHECK(xrt_sched_init(scheduler) == XRT_MANAGED_OK);
    XrtTaskScope *scope = xrt_native_scope_open_reserved(sizeof(int64_t), 1);
    int64_t zero = 0, one = 1, cancelled_index = 0;
    atomic_store(&scalar_arrivals, 0);
    XrtTaskHandle a = xrt_native_scope_submit_scalar(scope, scalar_meet, &zero, 1, 1,NULL,0);
    XrtTaskHandle b = xrt_native_scope_submit_scalar(scope, scalar_meet, &one, 1, 1,NULL,0);
    /* No runner claims the third member before its cancellation. */
    xrt_sched_lock(scheduler);
    XrtTaskHandle cancelled = xrt_native_scope_submit_scalar(scope, scalar_meet, &cancelled_index, 1, 1,NULL,0);
    CHECK(a && b && cancelled);
    CHECK(xrt_sched_cancel(scheduler, cancelled, 1) == XRT_MANAGED_OK);
    xrt_sched_unlock(scheduler);

    void *frame = NULL;
    XrtTaskResult result = {0};
    XrtTaskHandle join = xrt_native_scope_poll(scope, XRT_SCOPE_NORMAL, &frame, &result, 1);
    /* Once both members run they meet at once, possibly before this poll. */
    CHECK(!join == !frame);
    if (join) CHECK(xrt_sched_await(scheduler, join, &result) == XRT_MANAGED_OK);
    CHECK(xrt_native_scope_finish_status(scope, result, 1) == XRT_STATUS_OK);
    xrt_native_task_frame_free(frame);

    CHECK(xrt_sched_await(scheduler, a, &result) == XRT_MANAGED_OK && result.value == 30);
    CHECK(xrt_sched_await(scheduler, b, &result) == XRT_MANAGED_OK && result.value == 31);
    CHECK(xrt_sched_await(scheduler, cancelled, &result) == XRT_MANAGED_OK && result.kind == XRT_TASK_CANCELLED);
    CHECK(scalar_thread_markers[0] != scalar_thread_markers[1]);
    CHECK(xrt_sched_release(scheduler, a) == XRT_MANAGED_OK);
    CHECK(xrt_sched_release(scheduler, b) == XRT_MANAGED_OK);
    CHECK(xrt_sched_release(scheduler, cancelled) == XRT_MANAGED_OK);
    /* The last member's runner resolves the join before its own run ends. */
    CHECK(xrt_sched_drain(scheduler) == XRT_MANAGED_OK);
    CHECK(!xrt_sched_live(scheduler) && !xrt_sched_frames_held(scheduler) && !scheduler->scopes);
}

static atomic_bool scalar_started, scalar_continue, scalar_returned;
static XrtTaskResult scalar_hold(const int64_t *args,uint32_t count) {
    CHECK(count==1);
    atomic_store(&scalar_started,true);
    uint64_t start=xr_time_monotonic_ns();
    while (!atomic_load(&scalar_continue)) {
        CHECK(xr_time_monotonic_ns()-start<UINT64_C(60000000000));
        xr_thread_yield();
    }
    atomic_store(&scalar_returned,true);
    return (XrtTaskResult){.value=args[0]};
}
static XrtTaskResult scalar_observe_start(const int64_t *args,uint32_t count) {
    CHECK(count==1);
    uint64_t start=xr_time_monotonic_ns();
    while (!atomic_load(&scalar_started)) {
        CHECK(xr_time_monotonic_ns()-start<UINT64_C(60000000000));
        xr_thread_yield();
    }
    return (XrtTaskResult){.value=args[0]};
}
static void scalar_cancel_inflight(void *detach) {
    XrtScheduler *s=xrt_execution_tasks();
    s->requested_workers=2;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    int64_t argument=17;
    atomic_store(&scalar_started,false);
    atomic_store(&scalar_continue,false);
    atomic_store(&scalar_returned,false);
    XrtTaskHandle held=xrt_native_task_spawn_scalar_status(scalar_hold,&argument,1,1,NULL,0);
    XrtTaskHandle fast=xrt_native_task_spawn_status(scalar_observe_start,&argument,1,1,NULL,0);
    XrtTaskResult result={0};
    CHECK(xrt_sched_await(s,fast,&result)==XRT_MANAGED_OK && result.value==17);
    bool ready=true;
    CHECK(xrt_sched_poll(s,held,&ready,&result)==XRT_MANAGED_OK && !ready);
    CHECK(xrt_sched_cancel(s,held,1)==XRT_MANAGED_OK);
    CHECK(xrt_sched_release(s,fast)==XRT_MANAGED_OK);
    atomic_store(&scalar_continue,true);
    /* Already entered scalar work has no cooperative cancellation point. Its
     * copied argument survives the last user handle until the root drains it. */
    if (!detach) CHECK(xrt_sched_await(s,held,&result)==XRT_MANAGED_OK && result.kind==XRT_TASK_VALUE && result.value==17);
    CHECK(xrt_sched_release(s,held)==XRT_MANAGED_OK);
}
static atomic_uint scalar_lane_bits;
static const void *scalar_lane_markers[8];
static XrtTaskResult scalar_meet_group(const int64_t *args,uint32_t count) {
    CHECK(count==2 && args[0]>=0 && args[0]<args[1] && args[1]<=8);
    unsigned index=(unsigned)args[0], lanes=(unsigned)args[1];
    unsigned before=atomic_fetch_or(&scalar_lane_bits,1u<<index);
    CHECK(!(before & (1u<<index)));
    scalar_lane_markers[index]=&scalar_thread_marker;
    uint64_t start=xr_time_monotonic_ns();
    while (atomic_load(&scalar_lane_bits)!=(1u<<lanes)-1u) {
        CHECK(xr_time_monotonic_ns()-start<UINT64_C(60000000000));
        xr_thread_yield();
    }
    return (XrtTaskResult){.value=(int64_t)index+300};
}
static void scalar_handoff_group(void *context) {
    unsigned lanes=*(unsigned *)context;
    XrtScheduler *s=xrt_execution_tasks();
    s->requested_workers=(uint8_t)lanes;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    XrtTaskHandle ids[8];
    for (unsigned round=0;round<5;++round) {
        atomic_store(&scalar_lane_bits,0);
        for (unsigned i=0;i<lanes;++i) {
            int64_t args[2]={(int64_t)i,(int64_t)lanes};
            ids[i]=xrt_native_task_spawn_scalar_status(scalar_meet_group,args,2,1,NULL,0);
        }
        for (unsigned i=0;i<lanes;++i) {
            XrtTaskResult result={0};
            CHECK(xrt_sched_await(s,ids[i],&result)==XRT_MANAGED_OK && result.value==(int64_t)i+300);
            CHECK(xrt_sched_release(s,ids[i])==XRT_MANAGED_OK);
        }
        for (unsigned i=0;i<lanes;++i)
            for (unsigned j=0;j<i;++j) CHECK(scalar_lane_markers[i]!=scalar_lane_markers[j]);
    }
}

static atomic_uint scalar_unclaimed_runs;
static XrtTaskResult scalar_must_be_revoked(const int64_t *args,uint32_t count) {
    atomic_fetch_add(&scalar_unclaimed_runs,1);
    return scalar_constant(args,count);
}
static void scalar_cancel_published(void *unused) {
    (void)unused;
    XrtScheduler *s=xrt_execution_tasks();
    s->requested_workers=2;
    CHECK(xrt_sched_init(s)==XRT_MANAGED_OK && s->core);
    int64_t number=13;
    atomic_store(&scalar_unclaimed_runs,0);
    /* Holding the scheduler lock keeps every runner from claiming the task
     * between its publication and its cancellation. */
    xrt_sched_lock(s);
    XrtTaskHandle pending=xrt_native_task_spawn_scalar_status(scalar_must_be_revoked,&number,1,1,NULL,0);
    CHECK(xrt_sched_cancel(s,pending,1)==XRT_MANAGED_OK);
    xrt_sched_unlock(s);
    XrtTaskResult result={0};
    CHECK(xrt_sched_await(s,pending,&result)==XRT_MANAGED_OK && result.kind==XRT_TASK_CANCELLED && result.source_id==1);
    CHECK(!atomic_load(&scalar_unclaimed_runs));
    CHECK(xrt_sched_release(s,pending)==XRT_MANAGED_OK);
}

/* Each owned start is dropped by whichever worker ran its task, so the
 * count the fixtures share is atomic. */
typedef struct ScalarOwnedFixture {
    _Atomic(unsigned) *drops;
    int64_t value;
} ScalarOwnedFixture;
static XrtTaskStep scalar_owned_test_start(void *context) {
    ScalarOwnedFixture *f=context;
    return (XrtTaskStep){.result.value=f->value};
}
static void scalar_owned_test_drop(void *context) {
    ScalarOwnedFixture *f=context;
    atomic_fetch_add_explicit(f->drops,1,memory_order_relaxed);
    xrt_native_task_frame_free(f);
}
static ScalarOwnedFixture *scalar_owned_prepare(XrtScheduler *s,_Atomic(unsigned) *retired_activations,int64_t value) {
    void *frame=NULL;
    CHECK(xrt_sched_frame_allocate(s,sizeof(ScalarOwnedFixture),&frame)==XRT_MANAGED_OK);
    ScalarOwnedFixture *f=frame;
    *f=(ScalarOwnedFixture){retired_activations,value};
    return f;
}
static void scalar_owned_rollback(void *unused) {
    (void)unused;
    XrtScheduler *s=xrt_execution_tasks();
    s->requested_workers=2;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    _Atomic(unsigned) retired_activations=0;
    ScalarOwnedFixture *f=scalar_owned_prepare(s,&retired_activations,17);
    XrtTaskHandle task=0;
    xrt_billing_owner_fail_after(s->billing,0);
    CHECK(xrt_sched_spawn_scalar_owned(s,scalar_owned_test_start,f,scalar_owned_test_drop,1,NULL,0,NULL,&task)==XRT_MANAGED_OOM);
    CHECK(!task && !xrt_sched_frames_held(s) && !xrt_sched_live(s) && !s->first && atomic_load(&retired_activations)==1);
    xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
    XrtTaskHandle pending=0;
    /* No runner claims the pending task before its cancellation. */
    xrt_sched_lock(s);
    CHECK(xrt_sched_spawn_scalar_owned(s,scalar_owned_test_start,scalar_owned_prepare(s,&retired_activations,11),
        scalar_owned_test_drop,1,NULL,0,NULL,&pending)==XRT_MANAGED_OK);
    CHECK(xrt_sched_cancel(s,pending,1)==XRT_MANAGED_OK);
    xrt_sched_unlock(s);
    CHECK(xrt_sched_spawn_scalar_owned(s,scalar_owned_test_start,scalar_owned_prepare(s,&retired_activations,17),
        scalar_owned_test_drop,1,NULL,0,NULL,&task)==XRT_MANAGED_OK);
    XrtTaskResult r={0};
    CHECK(xrt_sched_await(s,task,&r)==XRT_MANAGED_OK && r.value==17);
    CHECK(xrt_sched_await(s,pending,&r)==XRT_MANAGED_OK && r.kind==XRT_TASK_CANCELLED);
    CHECK(xrt_sched_release(s,pending)==XRT_MANAGED_OK && xrt_sched_release(s,task)==XRT_MANAGED_OK);
    /* A worker resolves its waiter before its own run ends. */
    CHECK(xrt_sched_drain(s)==XRT_MANAGED_OK);
    CHECK(!xrt_sched_frames_held(s) && !xrt_sched_live(s) && atomic_load(&retired_activations)==3);
}
