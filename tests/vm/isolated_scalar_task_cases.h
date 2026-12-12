/*
 * Runtime-reentrant executions share sealed code, but each owner and each
 * submitted worker must retain its own activation until settlement.
 */
#include "runtime/native/xnative_task.h"
#include "runtime/native/xnative_execution.h"
#include "os/os_thread.h"

typedef struct ScalarSourceRun {
    XrtLocationOwner *locations;
    XrRbcExecution *execution;
} ScalarSourceRun;

static XrtTaskResult scalar_outer_sentinel(const int64_t *args,uint32_t count) {
    CHECK(count==1);
    return (XrtTaskResult){.value=args[0]};
}
static void scalar_reenter_vm(void *context) {
    ScalarSourceRun *run=context;
    XrtScheduler *outer=xrt_execution_tasks();
    int64_t argument=73;
    XrtTaskHandle sentinel=xrt_native_task_spawn_status(scalar_outer_sentinel,&argument,1,0,NULL,0);
    XrRbcOutcome *outcome=xr_rbc_execution_run(run->execution);
    CHECK(outcome && xr_rbc_outcome_status(outcome)==XR_RBC_OK);
    CHECK(xrt_execution_tasks()==outer && xrt_native_task_await(sentinel,0).value==73);
    xrt_native_task_release(sentinel,0);
    xr_rbc_outcome_free(&outcome);
    CHECK(xr_rbc_execution_free(&run->execution)==XR_OS_IO_OK);
}
static void *scalar_source_host_thread(void *context) {
    ScalarSourceRun *run=context;
    XrtExecutionFailure failure={0};
    CHECK(xrt_run_embedded(run->locations,&failure,scalar_reenter_vm,run)==XRT_EXECUTION_COMPLETED);
    return NULL;
}
static void scalar_lease_rollback(XrRbcProgram *program) {
    XrRbcExecution *execution=NULL;
    CHECK(xr_rbc_program_prepare(program,NULL,0,&execution)==XR_RBC_OK);
    /* The already-admitted program is immutable. Saturate only its atomic
     * reference count to make the first worker's new code lease fail. */
    XrRbcCodeOwner *code=xr_rbc_program_view(program)->code_lease.owner;
    uint32_t original=atomic_exchange(&code->references,UINT32_MAX);
    XrRbcOutcome *outcome=xr_rbc_execution_run(execution);
    uint32_t remaining=atomic_load(&code->references);
    CHECK(UINT32_MAX-remaining < original);
    atomic_store(&code->references,original-(UINT32_MAX-remaining));
    XrXirValueStatus status=XR_XIR_VALUE_OK;
    uint32_t source=0;
    const XrtLocationOwner *locations=NULL;
    CHECK(outcome && xr_rbc_outcome_value_failure(outcome,&status,&source,&locations));
    const XrtSourceLocation *where=xrt_locations_get(locations,source);
    CHECK(status==XR_XIR_VALUE_REFCOUNT_LIMIT && where && where->line==3);
    xr_rbc_outcome_free(&outcome);
    CHECK(xr_rbc_execution_free(&execution)==XR_OS_IO_OK);
}
static void scalar_execution_lifetime(void) {
    const char *source=
        "fn plain(x: i64) -> i64 { return x + 3 }\n"
        "fn group(seed: i64) -> i64 {\n"
        "    var discard = go plain(22)\n"
        "    discard.cancel()\n"
        "    const a = go plain(seed)\n"
        "    const b = go plain(seed + 3)\n"
        "    return (await b) + (await a) + (await b)\n"
        "}\n"
        "assert(group(10) == 45)\n";
    XrRbcProgram *program=callable_lowered(lower(source,false));
    scalar_lease_rollback(program);
    ScalarSourceRun runs[2]={0};
    XrtLocationOwner *locations=NULL;
    CHECK(xrt_locations_create(NULL,0,&locations)==XRT_LOCATION_OK);
    for (uint32_t i=0;i<2;++i) {
        CHECK(xr_rbc_program_prepare(program,NULL,0,&runs[i].execution)==XR_RBC_OK);
        runs[i].locations=locations;
    }
    /* All source, LIR and the caller's program handle have now gone away. */
    xr_rbc_program_destroy(program);
    xr_thread_t threads[2];
    for (uint32_t i=0;i<2;++i) CHECK(xr_thread_create(&threads[i],scalar_source_host_thread,&runs[i]));
    for (uint32_t i=0;i<2;++i) CHECK(xr_thread_join(threads[i],NULL)==0);
    xrt_locations_release(locations);
}
