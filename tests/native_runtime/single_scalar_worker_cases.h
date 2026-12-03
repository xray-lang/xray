/* Additional scalar worker handoff, cancellation and release prior to settlement.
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
        CHECK(xr_time_monotonic_ns()-start<UINT64_C(3000000000));
        xr_thread_yield();
    }
    return (XrtTaskResult){.value=30+(int64_t)index};
}
static XrtTaskResult scalar_constant(const int64_t *args,uint32_t count) {
    CHECK(count==1);
    return (XrtTaskResult){.value=args[0]};
}
static void scalar_handoff(void *unused) {
    (void)unused;
    XrtSingleScheduler *s=xrt_execution_tasks();
    s->extra_scalar_worker=true;
    int64_t zero=0,one=1;
    for (unsigned round=0;round<8;++round) {
        atomic_store(&scalar_arrivals,0);
        XrtTaskId a=xrt_native_task_spawn_scalar(scalar_meet,&zero,1,1);
        XrtTaskId b=xrt_native_task_spawn_scalar(scalar_meet,&one,1,1);
        if (round&1) CHECK(xrt_single_release(s,a)==XRT_MANAGED_OK);
        XrtTaskResult result={0};
        CHECK(xrt_single_await(s,b,&result)==XRT_MANAGED_OK && result.value==31);
        if (!(round&1)) {
            CHECK(xrt_single_await(s,a,&result)==XRT_MANAGED_OK && result.value==30);
            CHECK(xrt_single_release(s,a)==XRT_MANAGED_OK);
        }
        CHECK(xrt_single_release(s,b)==XRT_MANAGED_OK);
        CHECK(xrt_single_drain(s)==XRT_MANAGED_OK && !xrt_single_has_runnable(s));
        CHECK(scalar_thread_markers[0]!=scalar_thread_markers[1]);
    }
    XrtTaskId a=xrt_native_task_spawn_scalar(scalar_constant,&zero,1,1);
    XrtTaskId b=xrt_native_task_spawn_scalar(scalar_constant,&one,1,1);
    CHECK(xrt_single_cancel(s,a,1)==XRT_MANAGED_OK);
    XrtTaskResult result={0};
    CHECK(xrt_single_await(s,a,&result)==XRT_MANAGED_OK && result.kind==XRT_TASK_CANCELLED);
    CHECK(xrt_single_await(s,b,&result)==XRT_MANAGED_OK && result.value==1);
    CHECK(xrt_single_release(s,a)==XRT_MANAGED_OK && xrt_single_release(s,b)==XRT_MANAGED_OK);
}

static atomic_bool scalar_started, scalar_continue, scalar_returned;
static XrtTaskResult scalar_hold(const int64_t *args,uint32_t count) {
    CHECK(count==1);
    atomic_store(&scalar_started,true);
    uint64_t start=xr_time_monotonic_ns();
    while (!atomic_load(&scalar_continue)) {
        CHECK(xr_time_monotonic_ns()-start<UINT64_C(3000000000));
        xr_thread_yield();
    }
    atomic_store(&scalar_returned,true);
    return (XrtTaskResult){.value=args[0]};
}
static XrtTaskResult scalar_observe_start(const int64_t *args,uint32_t count) {
    CHECK(count==1);
    uint64_t start=xr_time_monotonic_ns();
    while (!atomic_load(&scalar_started)) {
        CHECK(xr_time_monotonic_ns()-start<UINT64_C(3000000000));
        xr_thread_yield();
    }
    return (XrtTaskResult){.value=args[0]};
}
static void scalar_cancel_inflight(void *detach) {
    XrtSingleScheduler *s=xrt_execution_tasks();
    s->extra_scalar_worker=true;
    int64_t argument=17;
    atomic_store(&scalar_started,false);
    atomic_store(&scalar_continue,false);
    atomic_store(&scalar_returned,false);
    XrtTaskId held=xrt_native_task_spawn_scalar(scalar_hold,&argument,1,1);
    XrtTaskId fast=xrt_native_task_spawn(scalar_observe_start,&argument,1,1);
    XrtTaskResult result={0};
    CHECK(xrt_single_await(s,fast,&result)==XRT_MANAGED_OK && result.value==17);
    bool ready=true;
    CHECK(xrt_single_poll(s,held,&ready,&result)==XRT_MANAGED_OK && !ready);
    CHECK(xrt_single_cancel(s,held,1)==XRT_MANAGED_OK);
    CHECK(xrt_single_release(s,fast)==XRT_MANAGED_OK);
    atomic_store(&scalar_continue,true);
    /* Already entered scalar work has no cooperative cancellation point. Its
     * copied argument survives the last user handle until the root drains it. */
    if (!detach) CHECK(xrt_single_await(s,held,&result)==XRT_MANAGED_OK && result.kind==XRT_TASK_VALUE && result.value==17);
    CHECK(xrt_single_release(s,held)==XRT_MANAGED_OK);
}
static void scalar_allocation_failure(void *unused) {
    (void)unused;
    XrtSingleScheduler *s=xrt_execution_tasks();
    s->extra_scalar_worker=true;
    int64_t arg=1;
    (void)xrt_native_task_spawn_scalar(scalar_constant,&arg,1,1);
    (void)xrt_native_task_spawn_scalar(scalar_constant,&arg,1,1);
    XrtSingleTask *first=s->first,*last=s->last;
    xrt_billing_owner_fail_after(s->billing,0);
    CHECK(xrt_single_drain(s)==XRT_MANAGED_OOM);
    CHECK(!s->scalar_worker && s->first==first && s->last==last);
    /* Leave the sticky fault and both original submissions for root teardown. */
}
